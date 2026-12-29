#define _GNU_SOURCE // for accept4

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/signalfd.h>
#include <sys/epoll.h>
#include <sys/param.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <assert.h>

#include <real.h>
#include <chan.h>
#include <mock_cu.h>

#include <cxip_protocol.h>

#define CLIENTS_MAX 2

#define EVENT_SOURCE_SIGNAL 1
#define EVENT_SOURCE_SERVER 2
#define EVENT_SOURCE_CLIENT 3
#define EVENT_SOURCE_CHANNEL 4

#define EVENT_DATA(S, I) (((I) << 8) | (S))
#define EVENT_SOURCE(D) ((D) & 0x000000ff)
#define EVENT_ID(D) (((D) & 0xffffff00) >> 8)

struct chan {
    struct chan_out out;
    struct dev *devs[256];
};

struct dev {
    uint16_t num;
    struct chan *chan;
    uint8_t addr;
    struct client *client;
    bool solicited;
};

#define MSG_BUF_SIZE(D) (MAX((D) + 32, 1024))

struct client {
    int id;
    char name[50]; // Client IP address and port, for now
    int sock;
    uint8_t *msg_buf;
    size_t msg_buf_size;
    size_t msg_buf_len;
};

struct state {
    struct chan *chan;
    struct client clients[CLIENTS_MAX];
};

static void usage(char *cmd);
static bool serve(int listen_sock, struct chan *chan);

static bool handle_connect(int sock, struct client **client, struct state *state);
static bool handle_client_data(struct client *client, struct state *state);
static void discard_msg(struct client *client, size_t msg_len);
static bool handle_msg(struct client *client, uint8_t *msg, size_t msg_len, struct state *state);
static bool handle_start_msg(struct client *client, uint8_t *msg, size_t msg_len, struct state *state);
static bool handle_dev_status(struct dev *dev, uint8_t status);
static bool handle_dev_completion(struct dev *dev);

static void clear_dev_state(struct dev *dev);
static struct dev *find_dev_by_num(struct state *state, uint16_t num);
static struct client *find_client(struct state *state, int id);
static bool close_client(struct client *client, struct state *state);

static bool parse_dev_num(char *str, uint16_t *num);
static bool parse_dev_config(char *config, uint16_t *num, uint8_t *addr, int *count);

int main(int argc, char **argv)
{
    int port = CXIP_PORT;
    bool frontend_enable = true;
    bool mock_enable = false;

    int opt;

    while ((opt = getopt(argc, argv, "lm")) != -1) {
        switch (opt) {
            case 'l':
                frontend_enable = false;
                break;

            case 'm':
                mock_enable = true;
                break;

            default:
                usage(argv[0]);
                return EXIT_FAILURE;
        }
    }

    if (optind >= argc) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    char *dev_config;

    if ((dev_config = strdup(argv[optind])) == NULL) {
        perror("strdup");
        return EXIT_FAILURE;
    }

    uint16_t dev_num;
    uint8_t dev_addr;
    int dev_count;

    if (!parse_dev_config(dev_config, &dev_num, &dev_addr, &dev_count)) {
        printf("Invalid device config: %s\n", argv[optind]);
        return EXIT_FAILURE;
    }

    free(dev_config);

    int mem_fd;

    if ((mem_fd = mem_open()) < 0) {
        perror("mem_open");
        return EXIT_FAILURE;
    }

    int listen_sock;

    if ((listen_sock = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0)) < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    struct sockaddr_in addr;

    memset(&addr, 0, sizeof(addr));

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(listen_sock, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
        perror("bind");
        return EXIT_FAILURE;
    }

    if (listen(listen_sock, 10) < 0) {
        perror("listen");
        return EXIT_FAILURE;
    }

    if (frontend_enable && mock_enable) {
        printf("WARN: Mock CU and physical interface enabled\n");
    } else if (!frontend_enable && !mock_enable) {
        printf("WARN: Loopback with no mock CU, no devices will be operational\n");
    } else if (!frontend_enable) {
        printf("WARN: Physical interface not enabled, acting as loopback\n");
    }

    struct chan chan;

    for (int index = 0; index < 256; index++) {
        chan.devs[index] = NULL;
    }

    int result = chan_out_open(&chan.out, false);

    if (result == -1) {
        perror("chan_open");
        return EXIT_FAILURE;
    } else if (result < -1) {
        printf("chan_out_open error: %d\n", result);
        return EXIT_FAILURE;
    }

    for (int offset = 0; offset < dev_count; offset++) {
        struct dev *dev;

        if ((dev = malloc(sizeof(struct dev))) == NULL) {
            perror("malloc");
            return EXIT_FAILURE;
        }

        dev->num = dev_num + offset;
        dev->chan = &chan;
        dev->addr = dev_addr + offset;

        clear_dev_state(dev);

        chan.devs[dev->addr] = dev;

        printf("Device number %.4X configured for address %.2X\n", dev->num, dev->addr);
    }

    chan_out_config(&chan.out, true, frontend_enable);

    struct mock_cu mock_cu;

    if (mock_enable) {
        result = mock_cu_open(&mock_cu, mem_fd);

        if (result == -1) {
            perror("mock_cu_open");
            return EXIT_FAILURE;
        } else if (result < -1) {
            printf("mock_cu_open error: %d\n", result);
            return EXIT_FAILURE;
        }

        mock_cu_arrange(&mock_cu, false, false, false, 16);
    }

    bool success = serve(listen_sock, &chan);

    if (mock_enable) {
        mock_cu_close(&mock_cu);
    }

    chan_out_close(&chan.out, true);

    for (int index = 0; index < 256; index++) {
        if (chan.devs[index] != NULL) {
            free(chan.devs[index]);

            chan.devs[index] = NULL;
        }
    }

    close(listen_sock);
    close(mem_fd);

    return (success ? EXIT_SUCCESS : EXIT_FAILURE);
}

static void usage(char *cmd)
{
    printf("Usage: %s [-lm] nnnn[:aa][,c]\n", cmd);
}

static bool serve(int listen_sock, struct chan *chan)
{
    struct state state;

    state.chan = chan;

    for (size_t index = 0; index < CLIENTS_MAX; index++) {
        struct client *client = &state.clients[index];

        client->id = index;
        client->sock = -1;

        client->msg_buf_size = MSG_BUF_SIZE(chan->out.udmabuf.size);

        if ((client->msg_buf = malloc(client->msg_buf_size)) == NULL) {
            perror("malloc");
            return false;
        }

        client->msg_buf_len = 0;
    }

    int epfd;

    if ((epfd = epoll_create(1)) < 0) {
        perror("epoll_create");
        return false;
    }

    struct epoll_event ev;

    // Add the signal descriptor for shutdown.
    sigset_t signal_mask;

    sigemptyset(&signal_mask);
    sigaddset(&signal_mask, SIGINT);
    sigaddset(&signal_mask, SIGTERM);

    if (sigprocmask(SIG_BLOCK, &signal_mask, NULL) != 0) {
        perror("sigprocmask");
        return false;
    }

    int signal_fd;

    if ((signal_fd = signalfd(-1, &signal_mask, 0)) < 0) {
        perror("signalfd");
        return false;
    }

    ev.events = EPOLLIN;
    ev.data.u32 = EVENT_DATA(EVENT_SOURCE_SIGNAL, 0);

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, signal_fd, &ev) < 0) {
        perror("epoll_ctl");
        return false;
    }

    // Add the server socket.
    ev.events = EPOLLIN;
    ev.data.u32 = EVENT_DATA(EVENT_SOURCE_SERVER, 0);

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, listen_sock, &ev) < 0) {
        perror("epoll_ctl");
        return false;
    }

    // Add the channel UIO.
    ev.events = EPOLLIN;
    ev.data.u32 = EVENT_DATA(EVENT_SOURCE_CHANNEL, 0);

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, chan->out.uio_fd, &ev) < 0) {
        perror("epoll_ctl");
        return false;
    }

    printf("Listening...\n");

    while (true) {
        struct epoll_event event;

        int count = epoll_wait(epfd, &event, 1, 60000); // 1 min

        if (count < 0) {
            perror("epoll_wait");
            return false;
        }

        if (count == 0) {
            // NOTE: Timeout left as a placeholder.
            continue;
        }

        if (EVENT_SOURCE(event.data.u32) == EVENT_SOURCE_SIGNAL) {
            break;
        } else if (EVENT_SOURCE(event.data.u32) == EVENT_SOURCE_SERVER) {
            int sock;

            sock = accept4(listen_sock, NULL, NULL, SOCK_NONBLOCK);

            if (sock == -1 && errno == ECONNABORTED) {
                continue;
            }

            if (sock < 0) {
                perror("accept4");
                return false;
            }

            struct client *client;

            if (!handle_connect(sock, &client, &state)) {
                return false;
            }

            if (client == NULL) {
                printf("Connection rejected, client connection limit reached: %d\n", CLIENTS_MAX);

                close(sock);
                continue;
            }

            ev.events = EPOLLIN | EPOLLRDHUP | EPOLLHUP;
            ev.data.u32 = EVENT_DATA(EVENT_SOURCE_CLIENT, client->id);

            if (epoll_ctl(epfd, EPOLL_CTL_ADD, client->sock, &ev) < 0) {
                perror("epoll_ctl");
                return false;
            }

            printf("Client %s connected\n", client->name);
        } else if (EVENT_SOURCE(event.data.u32) == EVENT_SOURCE_CLIENT) {
            struct client *client = find_client(&state, EVENT_ID(event.data.u32));

            assert(client != NULL);

            if (event.events & EPOLLIN) {
                if (!handle_client_data(client, &state)) {
                    if (!close_client(client, &state)) {
                        return false;
                    }
                }
            }

            if (event.events & (EPOLLRDHUP | EPOLLHUP)) {
                printf("Client %s disconnected\n", client->name);

                if (!close_client(client, &state)) {
                    return false;
                }
            }
        } else if (EVENT_SOURCE(event.data.u32) == EVENT_SOURCE_CHANNEL) {
            uint8_t addr;

            // This should not block as we are only here if we've been
            // interrupted.
            int wait_result = chan_out_interrupt_wait(&chan->out, &addr);

            if (wait_result < 0) {
                printf("chan_out_interrupt_wait error: %d\n", wait_result);
                return false;
            }

            // Only device interrupts are expected.
            if (wait_result != 1) {
                continue;
            }

            uint8_t status;

            int test_result = chan_out_test(&chan->out, addr, &status);

            if (test_result < 0) {
                printf("chan_out_test error: %d\n", test_result);
                return false;
            }

            if (test_result == 0) {
                printf("WARN: Spurious interrupt, no status pending for device: %.2X\n", addr);
                continue;
            }

            struct dev *dev = chan->devs[addr];

            if (dev == NULL) {
                printf("WARN: Pending status from unconfigured device: %.2X\n", addr);
                continue;
            }

            if (!handle_dev_status(dev, status)) {
                return false;
            }
        }
    }

    printf("\nStopped!\n");

    close(signal_fd);
    close(epfd);

    return true;
}

static bool handle_connect(int sock, struct client **client, struct state *state)
{
    *client = NULL;

    // Try and locate a free slot...
    struct client *free_client = find_client(state, -1);

    if (free_client == NULL) {
        return true;
    }

    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(struct sockaddr_in);

    if (getpeername(sock, (struct sockaddr *) &addr, &addr_len) < 0) {
        perror("getpeername");
        return false;
    }

    char client_ip_address[INET_ADDRSTRLEN];

    if (inet_ntop(AF_INET, &addr.sin_addr, client_ip_address, sizeof(client_ip_address)) == NULL) {
        perror("inet_ntop");
        return false;
    }

    snprintf(free_client->name, 50, "%s:%d", client_ip_address, ntohs(addr.sin_port));

    free_client->sock = sock;
    free_client->msg_buf_len = 0;

    *client = free_client;

    return true;
}

static bool handle_client_data(struct client *client, struct state *state)
{
    size_t remaining = client->msg_buf_size - client->msg_buf_len;

    while (remaining > 0) {
        uint8_t *buf = client->msg_buf + client->msg_buf_len;

        ssize_t result = read(client->sock, buf, remaining);

        if (result == 0 || (result == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
            break;
        }

        if (result < 0) {
            return close_client(client, state);
        }

        client->msg_buf_len += result;
        remaining -= result;
    }

    while (true) {
        uint8_t *msg;

        ssize_t msg_len = cxip_decode_msg(client->msg_buf, client->msg_buf_len, &msg, NULL, NULL);

        if (msg_len < 0) {
            printf("WARN: Client %s sent invalid message, closing connection\n", client->name);

            return close_client(client, state);
        }

        if (msg_len == 0) {
            break;
        }

        if (!handle_msg(client, msg, msg_len, state)) {
            return false;
        }

        discard_msg(client, msg_len);
    }

    if (client->msg_buf_size == client->msg_buf_len) {
        printf("WARN: Client %s filled message buffer with incomplete message, closing connection\n", client->name);

        return close_client(client, state);
    }

    return true;
}

static void discard_msg(struct client *client, size_t msg_len)
{
    client->msg_buf_len -= 3 + msg_len;

    if (client->msg_buf_len > 0) {
        memmove(client->msg_buf, client->msg_buf + 3 + msg_len, client->msg_buf_len);
    }
}

static bool handle_msg(struct client *client, uint8_t *msg, size_t msg_len, struct state *state)
{
    uint16_t dev_num;

    if (cxip_decode_start(msg, msg_len, NULL, NULL, NULL, NULL, NULL)) {
        return handle_start_msg(client, msg, msg_len, state);
    } else if (cxip_decode_open(msg, msg_len, &dev_num)) {
        struct dev *dev = find_dev_by_num(state, dev_num);

        if (dev == NULL) {
            printf("WARN: Device %.4X is not defined\n", dev_num);
            return cxip_send_error(client->sock, dev_num, 0, "Device not defined");
        }

        if (dev->client != NULL) {
            printf("WARN: Device %.4X already open\n", dev_num);
            return cxip_send_error(client->sock, dev_num, 0, "Device already open");
        }

        chan_out_dev_config(&dev->chan->out, dev->addr, true);

        printf("%.4X | %.2X | Open   |\n", dev->num, dev->addr);

        clear_dev_state(dev);

        dev->client = client;

        return cxip_send_ack(client->sock, dev->num);
    } else if (cxip_decode_close(msg, msg_len, &dev_num)) {
        struct dev *dev = find_dev_by_num(state, dev_num);

        if (dev == NULL) {
            printf("WARN: Device %.4X is not defined\n", dev_num);
            return cxip_send_error(client->sock, dev_num, 0, "Device not defined");
        }

        if (dev->client != client) {
            printf("WARN: Device %.4X not open\n", dev_num);
            return cxip_send_error(client->sock, dev_num, 0, "Device not open");
        }

        chan_out_dev_config(&dev->chan->out, dev->addr, false);

        printf("%.4X | %.2X | Close  |\n", dev->num, dev->addr);

        clear_dev_state(dev);

        return cxip_send_ack(client->sock, dev->num);
    } else {
        printf("ERROR: Invalid message\n");
        return close_client(client, state);
    }

    return true;
}

static bool handle_start_msg(struct client *client, uint8_t *msg, size_t msg_len, struct state *state)
{
    uint16_t dev_num;
    uint8_t cmd;
    uint8_t flags;
    void *data;
    uint16_t count;

    if (!cxip_decode_start(msg, msg_len, &dev_num, &cmd, &flags, &data, &count)) {
        return false;
    }

    struct dev *dev = find_dev_by_num(state, dev_num);

    if (dev == NULL) {
        printf("WARN: Device %.4X is not defined\n", dev_num);
        return cxip_send_error(client->sock, dev_num, 0, "Device not defined");
    }

    if (dev->client != client) {
        printf("WARN: Device %.4X not open\n", dev_num);
        return cxip_send_error(client->sock, dev_num, 0, "Device not open");
    }

    // Determine if the command will result in data being received from the
    // device, if receiving we don't need the pointer to the client data.
    bool is_recv_cmd = !(cmd & 0x01);

    if (is_recv_cmd) {
        data = NULL;
    }

    char fmt_cmd_buf[CHAN_FMT_CMD_BUF_SIZE];

    printf("%.4X | %.2X | Start  | %s [Count = %u]", dev->num, dev->addr, chan_fmt_cmd(cmd, fmt_cmd_buf, sizeof(fmt_cmd_buf)), count);

    if (flags & CHAN_START_CHAINED) {
        printf(" [Chained]");
    }

    if (flags & CHAN_START_CHAINING) {
        printf(" [Chaining...]");
    }

    int start_result = chan_out_start(&dev->chan->out, dev->addr, cmd, flags, data, count);

    if (start_result == -1) {
        printf("\nchan_out_start error: %d\n", start_result);
        return false;
    } else if (start_result < -1) {
        printf(" [Error %d]\n", start_result);
        return cxip_send_error(client->sock, dev->num, start_result * (-1), "Start error");
    }

    printf("\n");

    if (!cxip_send_ack(client->sock, dev->num)) {
        return false;
    }

    dev->solicited = true;

    return true;
}

static bool handle_dev_status(struct dev *dev, uint8_t status)
{
    if (dev->client == NULL) {
        printf("WARN: Status not expected for inactive device: %.4X\n", dev->num);
        return true;
    }

    bool solicited = dev->solicited;

    struct chan_out_dev *chan_dev = &dev->chan->out.devs[dev->addr];

    if (solicited) {
        if (chan_dev->completion_pending) {
            if (!handle_dev_completion(dev)) {
                return false;
            }
        }

        // I think a solitary CE is the only penultimate status, all other
        // combinations should indicate the command was not accepted or has been
        // completed meaning anything that follows is unsolicited.
        if (status != CHAN_STATUS_CE) {
            dev->solicited = false;
        }
    } else if (chan_dev->completion_pending) {
        printf("ERROR: Completion pending not expected with unsolicited status\n");
        return false;
    }

    char fmt_status_buf[CHAN_FMT_STATUS_BUF_SIZE];

    printf("%.4X | %.2X | Status | %s %s\n", dev->num, dev->addr, chan_fmt_status(status, fmt_status_buf, sizeof(fmt_status_buf)), !solicited ? "[Unsolicited]" : "");

    return cxip_send_status(dev->client->sock, dev->num, status, solicited);
}

static bool handle_dev_completion(struct dev *dev)
{
    struct chan_out_dev *chan_dev = &dev->chan->out.devs[dev->addr];

    bool is_recv_cmd = !(chan_dev->cmd & 0x01);

    size_t buf_size = 0;
    void *buf = NULL;

    if (is_recv_cmd && chan_dev->count > 0) {
        buf_size = chan_dev->count;

        if ((buf = malloc(buf_size)) == NULL) {
            perror("malloc");
            return false;
        }
    }

    ssize_t result = chan_out_complete(&dev->chan->out, dev->addr, buf, buf_size);

    if (result < 0) {
        printf("chan_out_complete error: %zd\n", result);
        return false;
    }

    size_t transfer_count = result;
    size_t residual_count = chan_dev->count - transfer_count;

    printf("%.4X | %.2X | Data   | [Transfer = %zu] [Count = %zu] [Residual = %zu]\n", dev->num, dev->addr, transfer_count, chan_dev->count, residual_count);

    if (is_recv_cmd) {
        cxip_send_data(dev->client->sock, dev->num, buf, transfer_count);

        free(buf);
    } else {
        cxip_send_count(dev->client->sock, dev->num, transfer_count);
    }

    return true;
}

static void clear_dev_state(struct dev *dev)
{
    assert(dev != NULL);

    dev->client = NULL;
    dev->solicited = false;
}

static struct dev *find_dev_by_num(struct state *state, uint16_t num)
{
    for (int index = 0; index < 256; index++) {
        struct dev *dev = state->chan->devs[index];

        if (dev != NULL && dev->num == num) {
            return dev;
        }
    }

    return NULL;
}

static struct client *find_client(struct state *state, int id)
{
    // Find the first free slot.
    if (id == -1) {
        for (size_t index = 0; index < CLIENTS_MAX; index++) {
            struct client *client = &state->clients[index];

            if (client->sock == -1) {
                return client;
            }
        }

        return NULL;
    }

    assert(id >= 0 && id < CLIENTS_MAX);

    return &state->clients[id];
}

static bool close_client(struct client *client, struct state *state)
{
    for (int index = 0; index < 256; index++) {
        struct dev *dev = state->chan->devs[index];

        if (dev == NULL || dev->client != client) {
            continue;
        }

        chan_out_dev_config(&dev->chan->out, dev->addr, false);

        dev->client = NULL;
    }

    if (client->sock != -1) {
        close(client->sock);

        client->sock = -1;
    }

    return true;
}

static bool parse_dev_num(char *str, uint16_t *num)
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

static bool parse_dev_config(char *config, uint16_t *num, uint8_t *addr, int *count)
{
    if (config == NULL) {
        return false;
    }

    char *token;
    char *rest = config;

    // Extract the count first, in this case the "token" is the portion after
    // the delimiter.
    if ((rest = strtok_r(rest, ",", &token)) == NULL) {
        return false;
    }

    if (strlen(token) != 0) {
        // TODO: Replace atoi() with more robust parser.
        *count = atoi(token);
    } else {
        *count = 1;
    }

    if ((token = strtok_r(rest, ":", &rest)) == NULL) {
        return false;
    }

    if (!parse_dev_num(token, num)) {
        return false;
    }

    if (strlen(rest) != 0) {
        if (!chan_parse_dev_addr(rest, addr)) {
            return false;
        }
    } else {
        *addr = (uint8_t) (*num & 0xff);
    }

    if (*count < 1) {
        return false;
    }

    if (*addr + *count - 1 > 0xff) {
        return false;
    }

    if (*num + *count - 1 > 0xffff) {
        return false;
    }

    return true;
}
