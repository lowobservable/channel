#include <stdlib.h>

#include "hercules.h"
#include "parser.h"
#include "cxip_protocol.h"

#define CXIP_HOST "127.0.0.1"
#define CXIP_PORT 3174

#define MSG_BUF_SIZE 16000

#define CXIP_LOG(...) logmsg(">>> CXIP <<< " __VA_ARGS__)

#if 0
#define CXIP_LOG_TRACE(...) logmsg(">>> CXIP <<< " __VA_ARGS__)
#else
#define CXIP_LOG_TRACE(...)
#endif

struct cxip_dev {
    struct cxip_server *server;
    uint16_t dev_num;
    bool error_sense_pending;

    COND msg_cond;
};

struct cxip_server {
    char name[50]; // Server IP address and port, for now
    struct sockaddr_in addr;

    int sock;
    TID tid;
    HLOCK send_lock;

    HLOCK msg_lock;
    uint8_t msg_buf[MSG_BUF_SIZE];
    size_t msg_buf_len;
    uint16_t msg_dev_num; // CXIP device number
    bool msg_waiting;
    COND msg_cond;
};

static bool cxip_parse_args(DEVBLK *dev, int argc, char **argv, struct sockaddr_in *addr, uint16_t *dev_num);
static struct cxip_server *cxip_connect(struct sockaddr_in *addr, DEVBLK *dev);
static void cxip_disconnect(struct cxip_server *server);
static void *cxip_worker(void *arg);
static void handle_cxip_msg(DEVBLK *dev, uint8_t *msg, size_t msg_len);
static void handle_unsolicited_status(DEVBLK *dev, uint8_t status);
static ssize_t get_cxip_msg(struct cxip_dev *cxip, void *msg, size_t msg_size);

static bool find_dev(struct cxip_server *server, uint16_t dev_num, DEVBLK **dev, struct cxip_dev **cxip);
static struct cxip_dev *try_cast_cxip(DEVBLK *dev);
static bool cxip_parse_dev_num(char *str, uint16_t *num);

static int cxip_close_device(DEVBLK *dev);

static int cxip_init_handler(DEVBLK *dev, int argc, char **argv)
{
    // Close existing device if re-initializing.
    if (dev->dev_data != NULL) {
        (dev->hnd->close)(dev);
    }

    struct sockaddr_in addr;
    uint16_t dev_num;

    memset(&addr, 0, sizeof(struct sockaddr_in));

    addr.sin_family = AF_INET;

    if (inet_pton(AF_INET, CXIP_HOST, &addr.sin_addr) != 1) {
        CXIP_LOG("%.4X ERROR: Unable to convert IP address: %s\n", dev->devnum, CXIP_HOST);
        return -1;
    }

    addr.sin_port = htons(CXIP_PORT);

    dev_num = dev->devnum;

    if (!cxip_parse_args(dev, argc, argv, &addr, &dev_num)) {
        return -1;
    }

    struct cxip_dev *cxip;

    if ((cxip = malloc(sizeof(struct cxip_dev))) == NULL) {
        return -1;
    }

    cxip->server = NULL;
    cxip->dev_num = dev_num;
    cxip->error_sense_pending = false;

    hthread_cond_init(&cxip->msg_cond);

    dev->dev_data = cxip;
    dev->fd = 100; // Dummy value to ensure close handler is called

    if ((cxip->server = cxip_connect(&addr, dev)) == NULL) {
        goto error;
    }

    hthread_mutex_lock(&cxip->server->send_lock);
    bool result = cxip_send_open(cxip->server->sock, cxip->dev_num);
    hthread_mutex_unlock(&cxip->server->send_lock);

    if (!result) {
        CXIP_LOG("%.4X ERROR: Unable to send open message\n", dev->devnum);
        goto error;
    }

    uint8_t msg[MSG_BUF_SIZE];

    ssize_t msg_len = get_cxip_msg(cxip, msg, sizeof(msg));

    if (!cxip_decode_ack(msg, msg_len, NULL)) {
        CXIP_LOG("%.4X ERROR: Something went wrong opening device\n", dev->devnum);
        goto error;
    }

    CXIP_LOG("%.4X CXIP device %.4X on %s opened\n", dev->devnum, cxip->dev_num, cxip->server->name);

    return 0;

error:
    if (cxip->server != NULL) {
        cxip_close_device(dev);
    } else {
        hthread_cond_destroy(&cxip->msg_cond);

        dev->dev_data = NULL;

        free(cxip);
    }

    return -1;
}

static int cxip_close_device(DEVBLK *dev)
{
    if (dev->dev_data == NULL) {
        return 0;
    }

    struct cxip_dev *cxip = (struct cxip_dev *) dev->dev_data;
    struct cxip_server *server = cxip->server;

    hthread_mutex_lock(&server->send_lock);
    bool result = cxip_send_close(server->sock, cxip->dev_num);
    hthread_mutex_unlock(&server->send_lock);

    if (result) {
        uint8_t msg[MSG_BUF_SIZE];

        ssize_t msg_len = get_cxip_msg(cxip, msg, sizeof(msg));

        if (cxip_decode_ack(msg, msg_len, NULL)) {
            CXIP_LOG("%.4X CXIP device %.4X on %s closed\n", dev->devnum, cxip->dev_num, server->name);
        } else {
            CXIP_LOG("%.4X ERROR: Something went wrong closing device\n", dev->devnum);
        }
    } else {
        CXIP_LOG("%.4X ERROR: Unable to send close message\n", dev->devnum);
    }

    hthread_cond_destroy(&cxip->msg_cond);

    dev->dev_data = NULL;

    free(cxip);

    bool is_last_server_dev = true;

    // NOTE: I would have thought some locking of the device list would be
    // required before traversing but this does not appear to be necessary
    // looking at the Hercules source.
    for (DEVBLK *other_dev = sysblk.firstdev; other_dev != NULL; other_dev = other_dev->nextdev) {
        if (other_dev == dev) {
            continue;
        }

        if ((cxip = try_cast_cxip(other_dev)) == NULL) {
            continue;
        }

        if (cxip->server == server) {
            is_last_server_dev = false;
            break;
        }
    }

    if (is_last_server_dev) {
        cxip_disconnect(server);
    }

    return 0;
}

static void cxip_query_device(DEVBLK *dev, char **devclass, int buflen, char *buffer)
{
    char filename[PATH_MAX + 1];

    BEGIN_DEVICE_CLASS_QUERY("CXIP", dev, devclass, buflen, buffer);

    struct cxip_dev *cxip = (struct cxip_dev *) dev->dev_data;

    if (cxip == NULL) {
        return;
    }

    snprintf(buffer, buflen, "%s %.4X", cxip->server->name, cxip->dev_num);
}

static void cxip_execute_ccw(DEVBLK *dev, BYTE code, BYTE flags, BYTE chained, U32 count, BYTE prevcode, int ccwseq, BYTE *iobuf, BYTE *more, BYTE *unitstat, U32 *residual)
{
    UNREFERENCED(prevcode);
    UNREFERENCED(ccwseq);

    struct cxip_dev *cxip = (struct cxip_dev *) dev->dev_data;

    CXIP_LOG("%.4X Starting cmd %.2X, count %u\n", dev->devnum, code, count);

    *residual = count;
    *more = 0;

    uint16_t transfer_count = 0;

    if (cxip->error_sense_pending && code == 0x04) {
        CXIP_LOG("%.4X Returning pending error sense data\n", dev->devnum);

        transfer_count = MIN(dev->numsense, count);

        *residual -= transfer_count;

        if (transfer_count < count) {
            *more = 1;
        }

        memcpy(iobuf, dev->sense, transfer_count);

        memset(dev->sense, 0, dev->numsense);

        cxip->error_sense_pending = false;
        return;
    }

    bool is_send_cmd = code & 0x01;

    uint8_t cxip_flags = 0;

    if (flags & CCW_FLAGS_CC) {
        cxip_flags |= 0x01;
    }

    if (chained) {
        cxip_flags |= 0x02;
    }

    hthread_mutex_lock(&cxip->server->send_lock);
    bool result = cxip_send_start(cxip->server->sock, cxip->dev_num, code, cxip_flags, is_send_cmd ? iobuf : NULL, count);
    hthread_mutex_unlock(&cxip->server->send_lock);

    if (!result) {
        CXIP_LOG("%.4X ERROR: Unable to send start message\n", dev->devnum);
        goto error;
    }

    uint8_t msg[MSG_BUF_SIZE];

    ssize_t msg_len = get_cxip_msg(cxip, msg, sizeof(msg));

    if (msg_len < 0) {
        // TODO: This would be a message size greater than buffer size...
        CXIP_LOG("%.4X ERROR: Unable to get message\n", dev->devnum);
        goto error;
    }

    if (!cxip_decode_ack(msg, msg_len, NULL)) {
        uint8_t error_num;
        char error_text[101];

        if (cxip_decode_error(msg, msg_len, NULL, &error_num, error_text, sizeof(error_text))) {
            // TODO: Some of these need to be handled differently...
            if (error_num == 6) {
                CXIP_LOG("%.4X Start rejected, device busy\n", dev->devnum);

                *unitstat = CSW_BUSY;
                return;
            }

            bool has_text = strlen(error_text) > 0;

            if (error_num == 0) {
                CXIP_LOG("%.4X ERROR: %s\n", dev->devnum, has_text ? error_text : "Unknown error");
            } else if (has_text) {
                CXIP_LOG("%.4X ERROR: %s (%d)\n", dev->devnum, error_text, error_num);
            } else {
                CXIP_LOG("%.4X ERROR: %d\n", dev->devnum, error_num);
            }
        } else {
            CXIP_LOG("%.4X ERROR: Invalid or unexpected message\n", dev->devnum);
        }

        goto error;
    }

    uint8_t cumulative_status = 0;
    bool done = false;

    do {
        msg_len = get_cxip_msg(cxip, msg, sizeof(msg));

        if (msg_len < 0) {
            // TODO: This would be an "error" getting a message.
            CXIP_LOG("%.4X ERROR: Unable to get message\n", dev->devnum);
            goto error;
        }

        uint16_t dev_num;
        void *data;
        uint8_t status;
        bool solicited;

        if (is_send_cmd && cxip_decode_count(msg, msg_len, &dev_num, &transfer_count)) {
            ASSERT(dev_num == cxip->dev_num);
        } else if (!is_send_cmd && cxip_decode_data(msg, msg_len, &dev_num, &data, &transfer_count)) {
            ASSERT(dev_num == cxip->dev_num);

            memcpy(iobuf, data, transfer_count);
        } else if (cxip_decode_status(msg, msg_len, &dev_num, &status, &solicited)) {
            ASSERT(dev_num == cxip->dev_num);
            ASSERT(solicited);

            cumulative_status |= status;

            // NOTE: See libchan chan_exec for assumption.
            done = (status != CSW_CE);
        } else {
            CXIP_LOG("%.4X ERROR: Invalid or unexpected message\n", dev->devnum);
            goto error;
        }
    } while (!done);

    *unitstat = cumulative_status;
    *residual -= transfer_count;

    CXIP_LOG("%.4X Completed cmd %.2X, status %.2X, transfered %u, residual %u\n", dev->devnum, code, *unitstat, transfer_count, *residual);
    return;

error:
    // TODO: This may not be applicable to all devices, certainly not all
    // errors.
    CXIP_LOG("%.4X Simulating unit check with intervention required sense\n", dev->devnum);

    dev->sense[0] = SENSE_IR;
    dev->numsense = 1;

    *unitstat = CSW_UC;

    cxip->error_sense_pending = true;
}

static BYTE  xxx_loc3270_immed [256] =

 /* 0 1 2 3 4 5 6 7 8 9 A B C D E F */
  { 0,0,0,1,0,0,0,0,0,0,0,1,0,0,0,1,  /* 00 */      // 03, 0B, 0F
    0,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,  /* 10 */      //     1B
    0,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,  /* 20 */      //     2B
    0,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,  /* 30 */      //     3B
    0,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,  /* 40 */      //     4B
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* 50 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* 60 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* 70 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* 80 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* 90 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* A0 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* B0 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* C0 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* D0 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  /* E0 */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0}; /* F0 */

static DEVHND cxip_device_hndinfo = {
    &cxip_init_handler,     // Device initialization
    &cxip_execute_ccw,      // Device CCW execute
    &cxip_close_device,     // Device close
    &cxip_query_device,     // Device query
    NULL,                   // Device extended query
    NULL,                   // Device start channel program
    NULL,                   // Device end channel program
    NULL,                   // Device resume channel program
    NULL,                   // Device suspend channel program
    NULL,                   // Device halt channel program
    NULL,                   // Device read
    NULL,                   // Device write
    NULL,                   // Device query used
    NULL,                   // Device reserve
    NULL,                   // Device release
    NULL,                   // Device attention
    xxx_loc3270_immed,      // Immediate CCW codes
    NULL,                   // Signal adapter input
    NULL,                   // Signal adapter output
    NULL,                   // Signal adapter sync
    NULL,                   // Signal adapter output multiple
    NULL,                   // QDIO subsystem desc
    NULL,                   // QDIO set subchan ind
    NULL,                   // Hercules suspend
    NULL,                   // Hercules resume
};

HDL_DEPENDENCY_SECTION;
{
    HDL_DEPENDENCY(HERCULES);
    HDL_DEPENDENCY(DEVBLK);
    HDL_DEPENDENCY(SYSBLK);
}
END_DEPENDENCY_SECTION;

HDL_DEVICE_SECTION;
{
    HDL_DEVICE(CXIP, cxip_device_hndinfo);
}
END_DEVICE_SECTION;

static PARSER cxip_args[] = {
    { "host", "%s" },
    { "port", "%d" },
    { "dev",  "%s" },
    { NULL,   NULL }
};

static bool cxip_parse_args(DEVBLK *dev, int argc, char **argv, struct sockaddr_in *addr, uint16_t *dev_num)
{
    for (int index = 0; index < argc; index++) {
        char *arg = strdup(argv[index]);

        union {
            int number;
            char string[MAX_PARSER_STRLEN + 1];
        } parsed;

        int result = parser(cxip_args, arg, &parsed);

        if (result == 0) {
            CXIP_LOG("%.4X ERROR: Unrecognized argument: %s\n", dev->devnum, argv[index]);
            return false;
        }

        if (result < 0) {
            CXIP_LOG("%.4X ERROR: Error parsing %s: %s\n", dev->devnum, cxip_args[abs(result) - 1].key, argv[index]);
            return false;
        }

        switch (result) {
            case 1:
                if (inet_pton(AF_INET, parsed.string, &addr->sin_addr) != 1) {
                    CXIP_LOG("%.4X ERROR: Invalid host: %s\n", dev->devnum, parsed.string);
                    return false;
                }
                break;

            case 2:
                int port = parsed.number;

                if (port < 1 || port > 65535) {
                    CXIP_LOG("%.4X ERROR: Invalid port: %d\n", dev->devnum, port);
                    return false;
                }

                addr->sin_port = htons(port);
                break;

            case 3:
                uint16_t num;

                if (!cxip_parse_dev_num(parsed.string, &num)) {
                    CXIP_LOG("%.4X ERROR: Invalid dev: %s\n", dev->devnum, parsed.string);
                    return false;
                }

                // Account for multiple devices being defined.
                int offset = dev->numconfdev - 1;

                if (num + offset > 0xffff) {
                    CXIP_LOG("%.4X ERROR: CXIP device number out of range: %.4X + %d\n", dev->devnum, num, offset);
                    return false;
                }

                *dev_num = num + offset;
                break;
        }

        free(arg);
    }

    return true;
}

static struct cxip_server *cxip_connect(struct sockaddr_in *addr, DEVBLK *dev)
{
    // NOTE: I would have thought some locking of the device list would be
    // required before traversing but this does not appear to be necessary
    // looking at the Hercules source.
    for (DEVBLK *other_dev = sysblk.firstdev; other_dev != NULL; other_dev = other_dev->nextdev) {
        if (other_dev == dev) {
            continue;
        }

        struct cxip_dev *cxip;

        if ((cxip = try_cast_cxip(other_dev)) == NULL) {
            continue;
        }

        if (memcmp(&cxip->server->addr, addr, sizeof(struct sockaddr_in)) == 0) {
            CXIP_LOG("%.4X Using existing CXIP server connection\n", dev->devnum);
            return cxip->server;
        }
    }

    CXIP_LOG("%.4X Starting new CXIP server connection...\n", dev->devnum);

    struct cxip_server *server;

    if ((server = malloc(sizeof(struct cxip_server))) == NULL) {
        return NULL;
    }

    char server_ip_address[INET_ADDRSTRLEN];

    if (inet_ntop(AF_INET, &addr->sin_addr, server_ip_address, sizeof(server_ip_address)) == NULL) {
        free(server);
        return NULL;
    }

    snprintf(server->name, 50, "%s:%d", server_ip_address, ntohs(addr->sin_port));

    memcpy(&server->addr, addr, sizeof(struct sockaddr_in));

    if ((server->sock = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
        free(server);
        return NULL;
    }

    int result;

    if ((result = connect(server->sock, (struct sockaddr *) addr, sizeof(struct sockaddr_in))) < 0) {
        CXIP_LOG("ERROR: Unable to connect: %d\n", result);

        close(server->sock);

        free(server);
        return NULL;
    }

    CXIP_LOG_TRACE("Connected\n");

    hthread_mutex_init(&server->send_lock, NULL);
    hthread_mutex_init(&server->msg_lock, NULL);

    server->msg_buf_len = 0;
    server->msg_waiting = false;

    hthread_cond_init(&server->msg_cond);

    if ((result = create_thread(&server->tid, JOINABLE, cxip_worker, server, "cxip_worker")) != 0) {
        CXIP_LOG("ERROR: Unable to create worker thread: %d\n", result);

        close(server->sock);

        hthread_mutex_destroy(&server->send_lock);
        hthread_mutex_destroy(&server->msg_lock);

        hthread_cond_destroy(&server->msg_cond);

        free(server);
        return NULL;
    }

    return server;
}

static void cxip_disconnect(struct cxip_server *server)
{
    CXIP_LOG_TRACE("Disconnecting...\n");

    shutdown(server->sock, SHUT_RDWR);

    CXIP_LOG_TRACE("Waiting for worker thread to finish...\n");

    join_thread(server->tid, NULL);

    CXIP_LOG_TRACE("Worker thread finished\n");

    close(server->sock);

    hthread_mutex_destroy(&server->send_lock);
    hthread_mutex_destroy(&server->msg_lock);

    hthread_cond_destroy(&server->msg_cond);

    free(server);

    CXIP_LOG_TRACE("Disconnected\n");
}

static void *cxip_worker(void *arg)
{
    struct cxip_server *server = (struct cxip_server *) arg;

    CXIP_LOG("[Worker] Thread started\n");

    bool stop = false;

    while (!stop) {
        uint8_t buf[1024];
        ssize_t result;

        // TODO: we shouldn't attempt to read more than the remaining buffer...

        if ((result = read(server->sock, buf, sizeof(buf))) <= 0) {
            CXIP_LOG("[Worker] Read result = %zd, errno = %d\n", result, errno);
            break;
        }

        hthread_mutex_lock(&server->msg_lock);

        CXIP_LOG_TRACE("[Worker] Read %zd bytes\n", result);

        // Append the new bytes.
        memcpy(server->msg_buf + server->msg_buf_len, buf, result);

        server->msg_buf_len += result;

        CXIP_LOG_TRACE("[Worker] Have %zu bytes\n", server->msg_buf_len);

        // Process messages.
        while (true) {
            uint8_t *msg;
            uint8_t msg_type;
            uint16_t dev_num;

            ssize_t msg_len = cxip_decode_msg(server->msg_buf, server->msg_buf_len, &msg, &msg_type, &dev_num);

            if (msg_len < 0) {
                // TODO: How to communicate this error and disable the device?
                CXIP_LOG("[Worker] Invalid message, shutting down...\n");

                stop = true;
                break;
            }

            // Incomplete message, we'll need to continue reading.
            if (msg_len == 0) {
                break;
            }

            DEVBLK *dev;

            if (!find_dev(server, dev_num, &dev, NULL)) {
                CXIP_LOG("[Worker] Unable to locate Hercules device for CXIP device %.4X\n", dev_num);
                continue;
            }

            CXIP_LOG_TRACE("[Worker] Complete %.2x message for device %.4X (%zu bytes)\n", msg_type, dev->devnum, msg_len);

            handle_cxip_msg(dev, msg, msg_len);

            // Move to the next message.
            CXIP_LOG_TRACE("[Worker] Message read, moving to the next message\n");

            server->msg_buf_len -= (3 + msg_len);

            memmove(server->msg_buf, server->msg_buf + 3 + msg_len, server->msg_buf_len);

            CXIP_LOG_TRACE("[Worker] Have %zu bytes\n", server->msg_buf_len);
        }

        hthread_mutex_unlock(&server->msg_lock);
    }

    // TODO: Notify any get_cxip_msg waiters that we have shutdown.

    CXIP_LOG("[Worker] Thread finished\n");

    return NULL;
}

static void handle_cxip_msg(DEVBLK *dev, uint8_t *msg, size_t msg_len)
{
    uint8_t status;
    bool solicited;

    if (cxip_decode_status(msg, msg_len, NULL, &status, &solicited) && !solicited) {
        handle_unsolicited_status(dev, status);
        return;
    }

    struct cxip_dev *cxip = (struct cxip_dev *) dev->dev_data;
    struct cxip_server *server = cxip->server;

    server->msg_dev_num = cxip->dev_num;
    server->msg_waiting = true;

    hthread_cond_signal(&cxip->msg_cond);
    hthread_mutex_unlock(&server->msg_lock);

    hthread_mutex_lock(&server->msg_lock);

    while (server->msg_waiting) {
        CXIP_LOG_TRACE("%.4X Waiting for message to be read...\n", dev->devnum);

        hthread_cond_wait(&server->msg_cond, &server->msg_lock);
    }
}

static void handle_unsolicited_status(DEVBLK *dev, uint8_t status)
{
    CXIP_LOG("%.4X Unsolicited status %.2x\n", dev->devnum, status);

    int result;
    int attempt = 1;

    while (true) {
        result = device_attention(dev, status);

        if (result != 1 || attempt >= 5) {
            break;
        }

        CXIP_LOG("%.4X WARN: Hercules device is busy or pending, will retry\n", dev->devnum);

        USLEEP(attempt * 1000);

        attempt++;
    }

    if (result == 1) {
        CXIP_LOG("%.4X ERROR: Hercules device is still busy or pending after %d attempts\n", dev->devnum, attempt);
    } else if (result == 3) {
        CXIP_LOG("%.4X ERROR: Hercules subchannel not valid or not enabled\n", dev->devnum);
    }
}

static ssize_t get_cxip_msg(struct cxip_dev *cxip, void *msg, size_t msg_size)
{
    struct cxip_server *server = cxip->server;

    hthread_mutex_lock(&server->msg_lock);

    while (!server->msg_waiting || server->msg_dev_num != cxip->dev_num) {
        hthread_cond_wait(&cxip->msg_cond, &server->msg_lock);
    }

    size_t len = (server->msg_buf[1] << 8) | server->msg_buf[2];

    CXIP_LOG_TRACE("Got %zu byte message\n", len);

    ssize_t result;

    if (len <= msg_size) {
        memcpy(msg, server->msg_buf + 3, len);

        result = len;
    } else {
        result = -1;
    }

    server->msg_waiting = false;

    hthread_cond_signal(&server->msg_cond);
    hthread_mutex_unlock(&server->msg_lock);

    return result;
}

static bool find_dev(struct cxip_server *server, uint16_t dev_num, DEVBLK **dev, struct cxip_dev **cxip)
{
    // Devices need to be located by their CXIP device number, not Hercules
    // devnum.
    //
    // TODO: Add a fast lookup by CXIP device number to avoid traversing the
    // device list each time.
    for (DEVBLK *x = sysblk.firstdev; x != NULL; x = x->nextdev) {
        struct cxip_dev *y;

        if ((y = try_cast_cxip(x)) == NULL) {
            continue;
        }

        if (y->server == server && y->dev_num == dev_num) {
            if (dev != NULL) {
                *dev = x;
            }

            if (cxip != NULL) {
                *cxip = y;
            }

            return true;
        }
    }

    return false;
}

static struct cxip_dev *try_cast_cxip(DEVBLK *dev)
{
    if (!dev->allocated) {
        return NULL;
    }

    if (strcmp(dev->typname, "CXIP") != 0) {
        return NULL;
    }

    if (dev->dev_data == NULL) {
        return NULL;
    }

    return (struct cxip_dev *) dev->dev_data;
}

static bool cxip_parse_dev_num(char *str, uint16_t *num)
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

        if (++digits > 4) {
            return false;
        }
    }

    char *end;

    errno = 0;

    unsigned long value = strtol(str, &end, 16);

    if (errno != 0 || *end != '\0') {
        return false;
    }

    *num = (uint16_t) value;

    return true;
}
