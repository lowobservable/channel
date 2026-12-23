#ifndef __UDMABUF_H
#define __UDMABUF_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct udmabuf_region {
    size_t offset;
    size_t size;
    bool free;
    struct udmabuf_region *next;
};

struct udmabuf {
    int fd;
    void *buf;
    uintptr_t addr;
    size_t size;
    struct udmabuf_region *small_pool;
    struct udmabuf_region *large_pool;
};

int udmabuf_open(struct udmabuf *udmabuf, char *name);

int udmabuf_close(struct udmabuf *udmabuf);

void *udmabuf_alloc(struct udmabuf *udmabuf, size_t size, uintptr_t *addr);

void udmabuf_free(struct udmabuf *udmabuf, void *buf);

#endif
