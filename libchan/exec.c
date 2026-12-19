#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#define __DANGEROUSLY_INCLUDE_EXEC
#include "chan.h"

ssize_t chan_exec(struct chan_out *out, uint8_t addr, uint8_t cmd, uint8_t flags, void *buf, size_t count, uint8_t *status)
{
    if (out == NULL) {
        return CHAN_ERR_ARGS;
    }

    int result = chan_out_start(out, addr, cmd, flags, buf, count);

    if (result < 0) {
        return result;
    }

    uint8_t cumulative_status = 0;
    bool done = false;

    do {
        uint8_t interrupt_addr;

        // NOTE: We could switch to polling the specific device here, but this
        // helper is only supposed to be used for specific cases where only one
        // device is enabled.
        result = chan_out_interrupt_wait(out, &interrupt_addr);

        if (result < 0) {
            return result;
        }

        if (interrupt_addr != addr) {
            printf("WARN: Interrupt received for device: %.2X\n", interrupt_addr);
        }

        uint8_t pending_status;

        result = chan_out_test(out, interrupt_addr, &pending_status);

        if (result < 0) {
            return result;
        }

        if (result == 0) {
            printf("WARN: Spurious interrupt, no status pending\n");
            continue;
        }

        if (interrupt_addr != addr) {
            continue;
        }

        cumulative_status |= pending_status;

        // I think a solitary CE is the only penultimate status, all other
        // combinations should indicate the command was not accepted or has been
        // completed.
        done = (pending_status != CHAN_STATUS_CE);
    } while (!done);

    if (status != NULL) {
        *status = cumulative_status;
    }

    if (cumulative_status != (CHAN_STATUS_CE | CHAN_STATUS_DE)) {
        return CHAN_ERR_EXEC_STATUS;
    }

    return chan_out_complete(out, addr, cmd, buf, count);
}

ssize_t chan_exec_basic_sense(struct chan_out *out, uint8_t addr, void *buf, size_t count, uint8_t *status)
{
    if (buf == NULL) {
        return CHAN_ERR_ARGS;
    }

    if (count < 1 || count > 32) {
        return CHAN_ERR_ARGS;
    }

    ssize_t result = chan_exec(out, addr, CHAN_CMD_BASIC_SENSE, 0, buf, count, status);

    if (result < 0) {
        return result;
    }

    if (result < 1) {
        return CHAN_ERR_EXEC_COUNT;
    }

    return result;
}

ssize_t chan_exec_sense_id(struct chan_out *out, uint8_t addr, void *buf, size_t count, uint8_t *status)
{
    if (buf == NULL) {
        return CHAN_ERR_ARGS;
    }

    if (count < 4 || count > 7) {
        return CHAN_ERR_ARGS;
    }

    ssize_t result = chan_exec(out, addr, CHAN_CMD_SENSE_ID, 0, buf, count, status);

    if (result < 0) {
        return result;
    }

    if (result < 4) {
        return CHAN_ERR_EXEC_COUNT;
    }

    uint8_t *p = buf;

    if (p[0] != 0xff) {
        return CHAN_ERR_EXEC_DATA;
    }

    return result;
}

int chan_exec_nop(struct chan_out *out, uint8_t addr, uint8_t *status)
{
    ssize_t result = chan_exec(out, addr, CHAN_CMD_NOP, 0, NULL, 0, status);

    if (result < 0) {
        return result;
    }

    if (result != 0) {
        return CHAN_ERR_EXEC_COUNT;
    }

    return 0;
}
