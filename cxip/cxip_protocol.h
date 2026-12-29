#ifndef __CXIP_PROTOCOL_H
#define __CXIP_PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#define CXIP_PORT 2880

enum cxip_msg_type {
    CXIP_MSG_ACK = 0x00,
    CXIP_MSG_OPEN = 0x01,
    CXIP_MSG_CLOSE = 0x02,
    CXIP_MSG_START = 0x03,
    CXIP_MSG_STATUS = 0x04,
    CXIP_MSG_DATA = 0x05,
    CXIP_MSG_COUNT = 0x06,
    CXIP_MSG_ERROR = 0xff
};

ssize_t cxip_decode_msg(void *buf, size_t buf_len, uint8_t **msg, uint8_t *msg_type, uint16_t *dev_num);

bool cxip_send_ack(int sock, uint16_t dev_num);
bool cxip_decode_ack(uint8_t *msg, size_t msg_len, uint16_t *dev_num);

bool cxip_send_open(int sock, uint16_t dev_num);
bool cxip_decode_open(uint8_t *msg, size_t msg_len, uint16_t *dev_num);

bool cxip_send_close(int sock, uint16_t dev_num);
bool cxip_decode_close(uint8_t *msg, size_t msg_len, uint16_t *dev_num);

bool cxip_send_start(int sock, uint16_t dev_num, uint8_t cmd, uint8_t flags, void *data, uint16_t count);
bool cxip_decode_start(uint8_t *msg, size_t msg_len, uint16_t *dev_num, uint8_t *cmd, uint8_t *flags, void **data, uint16_t *count);

bool cxip_send_status(int sock, uint16_t dev_num, uint8_t status, bool solicited);
bool cxip_decode_status(uint8_t *msg, size_t msg_len, uint16_t *dev_num, uint8_t *status, bool *solicited);

bool cxip_send_data(int sock, uint16_t dev_num, void *data, uint16_t count);
bool cxip_decode_data(uint8_t *msg, size_t msg_len, uint16_t *dev_num, void **data, uint16_t *count);

bool cxip_send_count(int sock, uint16_t dev_num, uint16_t count);
bool cxip_decode_count(uint8_t *msg, size_t msg_len, uint16_t *dev_num, uint16_t *count);

bool cxip_send_error(int sock, uint16_t dev_num, uint8_t num, char *text);
bool cxip_decode_error(uint8_t *msg, size_t msg_len, uint16_t *dev_num, uint8_t *num, char *text, size_t text_size);

#endif
