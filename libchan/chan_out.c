#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <libgen.h>
#include <glob.h>
#include <assert.h>

#include <udmabuf.h>

#include "chan.h"

#define REGS_SIZE 8192

#define REG_CHANNEL(R) (R)
#define REG_DEVICE(D, R) (0x400 | ((D) << 2) | (R))

#define CHAN_OUT_IS_SEND_CMD(C) ((C) & 0x01)
#define CHAN_OUT_IS_RECV_CMD(C) (!((C) & 0x01))

static bool interrupt_config(struct chan_out *out, bool enable);
static bool find_component_dev(char *name, char *dev_pattern, char *dev_name);

int chan_out_open(struct chan_out *out, bool ignore_state)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    // This is the devicetree node that contains the UIO and u-dma-buf nodes.
    char *name = "chan_out";

    char uio_name[50];
    char uio_path[100];
    char udmabuf_name[50];

    if (!find_component_dev(name, "*.control/uio/*", uio_name)) {
        return CHAN_ERR_UIO;
    }

    snprintf(uio_path, 100, "/dev/%s", uio_name);

    if (!find_component_dev(name, "*:dma/u-dma-buf/*", udmabuf_name)) {
        return CHAN_ERR_UDMABUF;
    }

    if ((out->uio_fd = open(uio_path, O_RDWR)) < 0) {
        return CHAN_ERR_UIO;
    }

    if ((out->base = mmap(NULL, REGS_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, out->uio_fd, 0)) == MAP_FAILED) {
        close(out->uio_fd);

        return CHAN_ERR_UIO;
    }

    out->regs = out->base;
    out->interrupt_count = 0;

    if (udmabuf_open(&out->udmabuf, udmabuf_name) < 0) {
        munmap(out->base, REGS_SIZE);
        close(out->uio_fd);

        return CHAN_ERR_UDMABUF;
    }

    for (int addr = 0; addr <= 0xff; addr++) {
        out->devs[addr].completion_pending = false;
    }

    if (chan_out_is_enabled(out) && !ignore_state) {
        udmabuf_close(&out->udmabuf);
        munmap(out->base, REGS_SIZE);
        close(out->uio_fd);

        return CHAN_ERR_CHANNEL_STATE;
    }

    if (!ignore_state) {
        for (int addr = 0; addr <= 0xff; addr++) {
            out->regs[REG_DEVICE(addr, 0)] = 0x00000000;
        }
    }

    return 0;
}

int chan_out_close(struct chan_out *out, bool reset)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    int result = 0;

    if (reset) {
        out->regs[REG_CHANNEL(0)] = 0x00000000;
        out->regs[REG_CHANNEL(2)] = 0x00000000;

        for (int addr = 0; addr <= 0xff; addr++) {
            out->regs[REG_DEVICE(addr, 0)] = 0x00000000;
        }

        if (!interrupt_config(out, false)) {
            result = CHAN_ERR_UIO;
        }
    }

    if (udmabuf_close(&out->udmabuf) < 0) {
        result = CHAN_ERR_UDMABUF;
    }

    if (munmap(out->base, REGS_SIZE) < 0) {
        result = CHAN_ERR_UIO;
    }

    if (close(out->uio_fd) < 0) {
        result = CHAN_ERR_UIO;
    }

    out->uio_fd = -1;
    out->base = NULL;
    out->regs = NULL;

    return result;
}

bool chan_out_is_enabled(struct chan_out *out)
{
    if (out == NULL) {
        return false;
    }

    return (out->regs[REG_CHANNEL(0)] & 0x00000001);
}

int chan_out_config(struct chan_out *out, bool enable, bool frontend_enable)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    if (!interrupt_config(out, enable)) {
        return CHAN_ERR_UIO;
    }

    out->regs[REG_CHANNEL(0)] = enable;
    out->regs[REG_CHANNEL(2)] = frontend_enable;

    return 0;
}

int chan_out_dev_config(struct chan_out *out, uint8_t addr, bool enable)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    out->regs[REG_DEVICE(addr, 0)] = enable;

    return 0;
}

int chan_out_interrupt_wait(struct chan_out *out, uint8_t *addr)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    uint32_t interrupt_count;

    if (read(out->uio_fd, &interrupt_count, sizeof(uint32_t)) != 4) {
        return CHAN_ERR_UIO;
    }

    if (out->interrupt_count != 0 && interrupt_count != out->interrupt_count + 1) {
        printf("WARN: Missed interrupts\n");
    }

    out->interrupt_count = interrupt_count;

    uint32_t reg = out->regs[REG_CHANNEL(0)];

    // NOTE: Currently ALL interrupts are associated with a device, in the
    // future it is possible there will be channel level interrupts.
    if (reg & 0x00800000) {
        if (addr != NULL) {
            *addr = (reg & 0xff000000) >> 24;
        }

        return 1;
    }

    printf("WARN: Expected device interrupt\n");

    return 0;
}

int chan_out_test(struct chan_out *out, uint8_t addr, uint8_t *status)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    uint32_t reg = out->regs[REG_DEVICE(addr, 1)];

    bool pending = (reg & 0x00008000);

    // Clear pending status, this must only be done if the read above resulted
    // in pending status to avoid missing pending status.
    if (pending) {
        if (status != NULL) {
            *status = (reg & 0x00ff0000) >> 16;
        }

        out->regs[REG_DEVICE(addr, 1)] = 0x00008000;
    }

    // Reenable the interrupt, irrespective of whether status was pending, as
    // it will be disabled automatically by the UIO driver. We also do this
    // irrespective of whether the interrupt was used for blocking or not.
    if (!interrupt_config(out, true)) {
        return CHAN_ERR_UIO;
    }

    return pending;
}

int chan_out_start(struct chan_out *out, uint8_t addr, uint8_t cmd, uint8_t flags, void *buf, size_t count)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    struct chan_out_dev *dev = &out->devs[addr];

    if (dev->completion_pending) {
        return CHAN_ERR_COMPLETION_PENDING;
    }

    // TODO: This would not apply if a skip flag is implemented.
    if (CHAN_OUT_IS_SEND_CMD(cmd) && count > 0 && buf == NULL) {
        return CHAN_ERR_ARGS;
    }

    if (count > UINT16_MAX) {
        return CHAN_ERR_ARGS;
    }

    if (!chan_out_is_enabled(out)) {
        return CHAN_ERR_CHANNEL_STATE;
    }

    if (!(out->regs[REG_DEVICE(addr, 0)] & 0x00000001)) {
        return CHAN_ERR_DEVICE_STATE;
    }

    uint32_t reg = out->regs[REG_DEVICE(addr, 1)];

    if (reg & 0x00000001) {
        return CHAN_ERR_START_PENDING;
    }

    if (reg & 0x00008000) {
        return CHAN_ERR_STATUS_PENDING;
    }

    dev->dma_buf = NULL;
    dev->dma_buf_addr = out->udmabuf.addr; // TODO: it would probably be safer to send this to some reserved address?

    if (count > 0) {
        if ((dev->dma_buf = udmabuf_alloc(&out->udmabuf, count, &dev->dma_buf_addr)) == NULL) {
            return CHAN_ERR_DMA_SIZE;
        }

        if (CHAN_OUT_IS_SEND_CMD(cmd) && buf != NULL) {
            memcpy(dev->dma_buf, buf, count);
        }
    }

    out->regs[REG_DEVICE(addr, 2)] = (((uint16_t) count) << 16) | (flags << 8) | cmd;
    out->regs[REG_DEVICE(addr, 3)] = dev->dma_buf_addr;

    // Takeoff...
    out->regs[REG_DEVICE(addr, 1)] = 0x00000001;

    while (out->regs[REG_DEVICE(addr, 1)] & 0x00000001) {
        usleep(1000); // 1 ms
    }

    uint8_t condition_code = (out->regs[REG_DEVICE(addr, 1)] & 0x000000f0) >> 4;

    if (condition_code != 0) {
        udmabuf_free(&out->udmabuf, dev->dma_buf);

        switch (condition_code) {
            case 0x01: // XXX - Device Disabled
                return CHAN_ERR_DEVICE_STATE;

            case 0x02: // XXX - Device Not Operational
                return CHAN_ERR_DEVICE_NOTOP;

            case 0x03: // XXX - Status Pending
                return CHAN_ERR_STATUS_PENDING;

            case 0x04: // XXX - Device Busy
                return CHAN_ERR_DEVICE_BUSY;

            case 0x05: // XXX - Reserved Command
                return CHAN_ERR_CMD_RESERVED;

            default:
                return -1;
        }
    }

    dev->cmd = cmd;
    dev->count = count;

    dev->completion_pending = true;

    return 0;
}

ssize_t chan_out_complete(struct chan_out *out, uint8_t addr, void *buf, size_t buf_size)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    struct chan_out_dev *dev = &out->devs[addr];

    if (!dev->completion_pending) {
        return CHAN_ERR_COMPLETION_PENDING;
    }

    // TODO: This would not apply if a skip flag is implemented.
    if (CHAN_OUT_IS_RECV_CMD(dev->cmd)) {
        if (buf_size != dev->count) {
            return CHAN_ERR_ARGS;
        }

        if (buf_size > 0 && buf == NULL) {
            return CHAN_ERR_ARGS;
        }
    }

    size_t residual_count = (out->regs[REG_DEVICE(addr, 2)] & 0xffff0000) >> 16;
    size_t transfer_count = dev->count - residual_count;

    if (CHAN_OUT_IS_RECV_CMD(dev->cmd) && transfer_count > 0) {
        memcpy(buf, dev->dma_buf, transfer_count);
    }

    if (dev->dma_buf != NULL) {
        udmabuf_free(&out->udmabuf, dev->dma_buf);
    }

    dev->completion_pending = false;

    return transfer_count;
}

int chan_out_wrap_test(struct chan_out *out, uint32_t driver, uint32_t *receiver)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    // Channel must not be enabled during wrap test.
    if (chan_out_is_enabled(out)) {
        return CHAN_ERR_CHANNEL_STATE;
    }

    out->regs[REG_CHANNEL(2)] = ((driver & 0x000fffff) << 12) | 0x00000100 | (out->regs[REG_CHANNEL(2)] & 0x000000ff);

    usleep(50000); // 50 ms

    uint32_t value = (out->regs[REG_CHANNEL(3)] >> 12) & 0x000fffff;

    out->regs[REG_CHANNEL(2)] &= ~0x00000100;

    if (receiver != NULL) {
        *receiver = value;
    }

    return (value ^ driver);
}

void chan_out_debug(struct chan_out *out)
{
    if (out == NULL) {
        return;
    }

    for (int index = 0; index < 4; index++) {
        uint32_t reg = out->regs[REG_CHANNEL(index)];

        printf("%.4x -- %d: %.8x", REG_CHANNEL(index) * 4, index, reg);

        if (index == 0) {
            if (reg & 0x00000001) {
                printf(" [ChEn]");
            }
        } else if (index == 2) {
            if (reg & 0x00000001) {
                printf(" [FeEn]");
            }

            if (reg & 0x00000100) {
                printf(" [WrapEn]");
            }
        }

        printf("\n");
    }
}

void chan_out_dev_debug(struct chan_out *out, uint8_t addr)
{
    if (out == NULL) {
        return;
    }

    for (int index = 0; index < 4; index++) {
        uint32_t reg = out->regs[REG_DEVICE(addr, index)];

        printf("%.4x %.2x %d: %.8x", REG_DEVICE(addr, index) * 4, addr, index, reg);

        if (index == 0) {
            if (reg & 0x00000001) {
                printf(" [DevEn]");
            }

            printf(" [Addr = %.2x]", (reg & 0xff000000) >> 24);
        } else if (index == 1) {
            if (reg & 0x00008000) {
                printf(" [StP]");

                printf(" [Stat = %.2x]", (reg & 0x00ff0000) >> 16);
            }

            if (reg & 0x00004000) {
                printf(" [StS]");
            }

            if (reg & 0x00000200) {
                printf(" [ChA]");
            }

            if (reg & 0x00000100) {
                printf(" [DevA]");
            }

            if (reg & 0x00000001) {
                printf(" [StartP]");
            } else {
                printf(" [Cond = %d]", (int) ((reg & 0x000000f0) >> 4));
            }
        } else if (index == 2) {
            printf(" [Cmd = %.2x]", reg & 0x000000ff);
            printf(" [Count = %d]", (int) ((reg & 0xffff0000) >> 16));

            if (reg & 0x00000200) {
                printf(" [Chained]");
            }

            if (reg & 0x00000100) {
                printf(" [Chaining...]");
            }
        }

        printf("\n");
    }
}

static bool interrupt_config(struct chan_out *out, bool enable)
{
    uint32_t value = (enable ? 1 : 0);

    if (write(out->uio_fd, &value, sizeof(uint32_t)) != 4) {
        return false;
    }

    return true;
}

static bool find_component_dev(char *name, char *dev_pattern, char *dev_name)
{
    dev_name[0] = '\0';

    char pattern[200];

    snprintf(pattern, 200, "/sys/devices/platform/%s/%s", name, dev_pattern);

    glob_t results;

    if (glob(pattern, 0, NULL, &results) != 0) {
        return false;
    }

    if (results.gl_pathc != 1) {
        globfree(&results);
        return false;
    }

    strncpy(dev_name, basename(results.gl_pathv[0]), 50);

    globfree(&results);

    return true;
}
