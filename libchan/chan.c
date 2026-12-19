#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>

#include "chan.h"

bool chan_parse_dev_addr(char *str, uint8_t *addr)
{
    if (str == NULL) {
        return false;
    }

    size_t digits = 0;

    for (size_t index = 0; index < strlen(str); index++) {
        if (isblank((unsigned char) str[index])) {
            continue;
        }

        if (!isxdigit((unsigned char) str[index])) {
            return false;
        }

        if (++digits > 2) {
            return false;
        }
    }

    char *end;

    errno = 0;

    unsigned long value = strtol(str, &end, 16);

    if (errno != 0 || *end != '\0') {
        return false;
    }

    *addr = (uint8_t) value;

    return true;
}

char *chan_fmt_status(uint8_t status, char *buf, size_t size)
{
    if (size < CHAN_FMT_STATUS_BUF_SIZE) {
        return NULL;
    }

    if (status == CHAN_STATUS_CE) {
        return "<08:CE>";
    }

    if (status == CHAN_STATUS_DE) {
        return "<04:DE>";
    }

    if (status == (CHAN_STATUS_CE | CHAN_STATUS_DE)) {
        return "<0C:CE DE>";
    }

    char *p = buf;

    p += sprintf(p, "<%.2X", status);

    if (status > 0) {
        p += sprintf(p, ":");

        if (status & CHAN_STATUS_ATTN) {
            p += sprintf(p, "A ");
        }

        if (status & CHAN_STATUS_SM) {
            p += sprintf(p, "SM ");
        }

        if (status & CHAN_STATUS_CUE) {
            p += sprintf(p, "CUE ");
        }

        if (status & CHAN_STATUS_BUSY) {
            p += sprintf(p, "B ");
        }

        if (status & CHAN_STATUS_CE) {
            p += sprintf(p, "CE ");
        }

        if (status & CHAN_STATUS_DE) {
            p += sprintf(p, "DE ");
        }

        if (status & CHAN_STATUS_UC) {
            p += sprintf(p, "UC ");
        }

        if (status & CHAN_STATUS_UX) {
            p += sprintf(p, "UX ");
        }

        // Remove the trailing space.
        *(--p) = '\0';
    }

    sprintf(p, ">");

    return buf;
}

char *chan_fmt_cmd(uint8_t cmd, char *buf, size_t size)
{
    if (size < CHAN_FMT_CMD_BUF_SIZE) {
        return NULL;
    }

    if (cmd == CHAN_CMD_NOP) {
        return "<03:NOP>";
    }

    if (cmd == CHAN_CMD_BASIC_SENSE) {
        return "<04:SENSE>";
    }

    if (cmd == CHAN_CMD_SENSE_ID) {
        return "<E4:SENSE ID>";
    }

    char *p = buf;

    p += sprintf(p, "<%.2X", cmd);

    uint8_t modifier_mask = 0;

    if ((cmd & 0x0f) == 0x04) {
        p += sprintf(p, ":SENSE");

        modifier_mask = 0xf0;
    } else if ((cmd & 0x0f) == 0x0c) {
        p += sprintf(p, ":DAER");

        modifier_mask = 0xf0;
    } else if ((cmd & 0x03) == 0x01) {
        p += sprintf(p, ":WRITE");

        modifier_mask = 0xfc;
    } else if ((cmd & 0x03) == 0x02) {
        p += sprintf(p, ":READ");

        modifier_mask = 0xfc;
    } else if ((cmd & 0x03) == 0x03) {
        p += sprintf(p, ":CONTROL");

        modifier_mask = 0xfc;
    }

    if (cmd & modifier_mask) {
        p += sprintf(p, "*");
    }

    sprintf(p, ">");

    return buf;
}
