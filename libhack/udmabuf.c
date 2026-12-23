#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <assert.h>

#include "udmabuf.h"

//#define UDMABUF_TEST
//#define UDMABUF_DEBUG

#define ALIGN_SIZE(S) (((S) + 7) & ~7)

// Overkill for sure...
#define SMALL_REGION_SIZE ALIGN_SIZE(32)
#define SMALL_REGION_COUNT 256

#define MIN_UDMABUF_SIZE ((SMALL_REGION_SIZE * SMALL_REGION_COUNT) + 1024)

static intptr_t udmabuf_addr(char *name);
static ssize_t udmabuf_size(char *name);
static bool init_pools(struct udmabuf *udmabuf, size_t region_size, int region_count);

int udmabuf_open(struct udmabuf *udmabuf, char *name)
{
#ifndef UDMABUF_TEST
    intptr_t addr;

    if ((addr = udmabuf_addr(name)) < 0) {
        return -1;
    }

    ssize_t size;

    if ((size = udmabuf_size(name)) < 0) {
        return -1;
    }

    if (size < MIN_UDMABUF_SIZE) {
        return -999; // TODO
    }

    udmabuf->addr = addr;
    udmabuf->size = size;

    char path[100];

    snprintf(path, 100, "/dev/%s", name);

    if ((udmabuf->fd = open(path, O_RDWR | O_SYNC)) < 0) {
        return -1;
    }

    if ((udmabuf->buf = mmap(NULL, udmabuf->size, PROT_READ | PROT_WRITE, MAP_SHARED, udmabuf->fd, 0)) == MAP_FAILED) {
        close(udmabuf->fd);
        return -1;
    }
#else
    udmabuf->addr = 0;
    udmabuf->size = 0x100000;
    udmabuf->buf = malloc(0);
#endif

    if (!init_pools(udmabuf, SMALL_REGION_SIZE, SMALL_REGION_COUNT)) {
        close(udmabuf->fd);
        return -1;
    }

    return 0;
}

int udmabuf_close(struct udmabuf *udmabuf)
{
    if (udmabuf == NULL) {
        return 0;
    }

#ifndef UDMABUF_TEST
    if (munmap(udmabuf->buf, udmabuf->size) < 0) {
        return -1;
    }

    udmabuf->buf = NULL;
    udmabuf->addr = 0;
    udmabuf->size = 0;

    if (close(udmabuf->fd) < 0) {
        return -1;
    }

    udmabuf->fd = -1;
#endif

    // TODO: regions are leaked here...

    return 0;
}

void *udmabuf_alloc(struct udmabuf *udmabuf, size_t size, uintptr_t *addr)
{
    if (size == 0) {
        return NULL;
    }

#ifdef UDMABUF_DEBUG
        printf("udmabuf_alloc(size = %zu / %zu)\n", size, ALIGN_SIZE(size));
#endif

    // NOTE: We can probably defer the size alignment but this makes it easier
    // to reason about.
    size = ALIGN_SIZE(size);

    struct udmabuf_region *region;

    if (size <= SMALL_REGION_SIZE) {
        region = udmabuf->small_pool;

        while (region != NULL) {
            if (region->free) {
                break;
            }

            region = region->next;
        }

        if (region != NULL) {
#ifdef UDMABUF_DEBUG
            printf("\tSmall region @ %08zx\n", region->offset);
#endif

            goto allocate;
        }
    }

    region = udmabuf->large_pool;

    while (region != NULL) {
        if (size <= region->size && region->free) {
            break;
        }

        region = region->next;
    }

    if (region == NULL) {
        return NULL;
    }

    if (region->size == size) {
#ifdef UDMABUF_DEBUG
        printf("\tExact fit large region @ %08zx\n", region->offset);
#endif

        goto allocate;
    }

    struct udmabuf_region *new_region;

    if ((new_region = malloc(sizeof(struct udmabuf_region))) == NULL) {
        // TODO
        return NULL;
    }

    new_region->offset = region->offset + size;
    new_region->size = region->size - size;
    new_region->free = true;
    new_region->next = region->next;

    region->size = size;
    region->next = new_region;

#ifdef UDMABUF_DEBUG
    printf("\tLarge region @ %08zx, created new free region @ %08zx (size = %zu)\n", region->offset, new_region->offset, new_region->size);
#endif

allocate:
    assert(region != NULL);
    assert(size <= region->size);
    assert(region->free);

    region->free = false;

    if (addr != NULL) {
        *addr = udmabuf->addr + region->offset;
    }

    return (uint8_t *) udmabuf->buf + region->offset;
}

void udmabuf_free(struct udmabuf *udmabuf, void *buf)
{
    if (buf == NULL) {
        return;
    }

    ssize_t offset = (uint8_t *) buf - (uint8_t *) udmabuf->buf;

    // TODO: warning out of range
    if (offset < 0 || offset >= udmabuf->size) {
        return;
    }

#ifdef UDMABUF_DEBUG
    printf("udmabuf_free(@ %08zx)\n", (size_t) offset);
#endif

    struct udmabuf_region *region;
    bool is_small_pool;

    if (offset < SMALL_REGION_SIZE * SMALL_REGION_COUNT) {
        region = udmabuf->small_pool;
        is_small_pool = true;
    } else {
        region = udmabuf->large_pool;
        is_small_pool = false;
    }

    struct udmabuf_region *prev_region = NULL;

    while (region != NULL) {
        if (region->offset == offset) {
            if (region->free) {
                // TODO: we probably got called twice
                return;
            }

            break;
        }

        prev_region = region;
        region = region->next;
    }

    if (region == NULL) {
        return;
    }

    region->free = true;

    if (is_small_pool) {
#ifdef UDMABUF_DEBUG
        printf("\tSmall region marked free\n");
#endif

        return;
    }

#ifdef UDMABUF_DEBUG
    printf("\tLarge region marked free\n");
#endif

    struct udmabuf_region *next_region = region->next;

    if (next_region != NULL && next_region->free) {
        region->size += next_region->size;
        region->next = next_region->next;

        free(next_region);

#ifdef UDMABUF_DEBUG
        printf("\tMerged with following free region\n");
#endif
    }

    if (prev_region != NULL && prev_region->free) {
        prev_region->size += region->size;
        prev_region->next = region->next;

        free(region);

#ifdef UDMABUF_DEBUG
        printf("\tMerged with previous free region\n");
#endif
    }
}

static intptr_t udmabuf_addr(char *name)
{
    char path[100];

    snprintf(path, 100, "/sys/class/u-dma-buf/%s/phys_addr", name);

    int fd;

    if ((fd = open(path, O_RDONLY)) < 0) {
        return -1;
    }

    char buf[1024];

    if (read(fd, buf, 1024) < 0) {
        close(fd);
        return -1;
    }

    close(fd);

    uintptr_t addr;

    if (sscanf(buf, "%" PRIxPTR, &addr) != 1) {
        return -1;
    }

    return addr;
}

static ssize_t udmabuf_size(char *name)
{
    char path[100];

    snprintf(path, 100, "/sys/class/u-dma-buf/%s/size", name);

    int fd;

    if ((fd = open(path, O_RDONLY)) < 0) {
        return -1;
    }

    char buf[1024];

    if (read(fd, buf, 1024) < 0) {
        close(fd);
        return -1;
    }

    close(fd);

    size_t size;

    if (sscanf(buf, "%zu", &size) != 1) {
        return -1;
    }

    return size;
}

static bool init_pools(struct udmabuf *udmabuf, size_t region_size, int region_count)
{
    region_size = ALIGN_SIZE(region_size);

    struct udmabuf_region *regions;

    if ((regions = calloc(region_count, sizeof(struct udmabuf_region))) == NULL) {
        return false;
    }

    struct udmabuf_region *region;

    udmabuf->small_pool = regions;

    for (int index = 0; index < region_count; index++) {
        region = &regions[index];

        region->offset = index * region_size;
        region->size = region_size;
        region->free = true;

        if (index < region_count - 1) {
            region->next = &regions[index + 1];
        } else {
            region->next = NULL;
        }
    }

    if ((region = malloc(sizeof(struct udmabuf_region))) == NULL) {
        return false;
    }

    region->offset = region_count * region_size;
    region->size = udmabuf->size - region->offset;
    region->free = true;
    region->next = NULL;

    udmabuf->large_pool = region;

    return true;
}
