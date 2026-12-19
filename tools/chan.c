#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include <real.h>

#define __DANGEROUSLY_INCLUDE_EXEC
#include <chan.h>

static void usage(char *cmd);
static bool regs(struct chan_out *out, bool selected_devs[static 256]);
static bool sense_id(struct chan_out *out, uint8_t addr);
static bool wrap_test(struct chan_out *out);
static void fmt_wrap_wire(char *buf, char *name, int pin);

int main(int argc, char **argv)
{
    bool ignore_state = false;
    bool reset_on_close = true;

    bool selected_devs[256];
    uint8_t dev_addr;

    if (argc == 1 || strcmp(argv[1], "regs") == 0) {
        ignore_state = true;
        reset_on_close = false;

        // Select all devices by default.
        for (int index = 0; index < 256; index++) {
            selected_devs[index] = (argc < 3);
        }

        if (argc > 2) {
            for (int index = 2; index < argc; index++) {
                char *token;
                char *rest = strdup(argv[index]);

                if ((rest = strtok_r(rest, ",", &token)) == NULL) {
                    printf("Invalid device address: %s\n", argv[index]);
                    return EXIT_FAILURE;
                }

                int count = 1;

                if (strlen(token) != 0) {
                    // TODO: Replace atoi() with more robust parser.
                    count = atoi(token);
                }

                if (!chan_parse_dev_addr(rest, &dev_addr)) {
                    printf("Invalid device address: %s\n", argv[index]);
                    return EXIT_FAILURE;
                }

                if (dev_addr + count - 1 > 0xff) {
                    printf("Invalid device address: %s\n", argv[index]);
                    return EXIT_FAILURE;
                }

                for (int offset = 0; offset < count; offset++) {
                    selected_devs[dev_addr + offset] = true;
                }
            }
        }
    } else if (argc > 1 && strcmp(argv[1], "dev") == 0) {
        if (argc < 4) {
            usage(argv[0]);
            return EXIT_FAILURE;
        }

        if (!chan_parse_dev_addr(argv[2], &dev_addr)) {
            printf("Invalid device address: %s\n", argv[2]);
            return EXIT_FAILURE;
        }
    }

    int mem_fd;

    if ((mem_fd = mem_open()) < 0) {
        perror("mem_open");
        return EXIT_FAILURE;
    }

    struct chan_out out;

    int result = chan_out_open(&out, ignore_state);

    if (result == -1) {
        perror("chan_open");
        return EXIT_FAILURE;
    } else if (result < -1) {
        printf("chan_out_open error: %d\n", result);
        return EXIT_FAILURE;
    }

    bool success = false;

    if (argc == 1 || strcmp(argv[1], "regs") == 0) {
        success = regs(&out, selected_devs);
    } else if (argc == 4 && strcmp(argv[1], "dev") == 0 && strcmp(argv[3], "id") == 0) {
        success = sense_id(&out, dev_addr);
    } else if (strcmp(argv[1], "wrap") == 0) {
        success = wrap_test(&out);
    } else {
        usage(argv[0]);
    }

    chan_out_close(&out, reset_on_close);

    close(mem_fd);

    return (success ? EXIT_SUCCESS : EXIT_FAILURE);
}

static void usage(char *cmd)
{
    printf("Usage:\n");
    printf("  %s [regs [aa[,c] ...]]\n", cmd);
    printf("  %s dev aa id\n", cmd);
    printf("  %s wrap\n", cmd);
}

static bool regs(struct chan_out *out, bool selected_devs[static 256])
{
    chan_out_debug(out);

    for (int index = 0; index < 256; index++) {
        if (selected_devs[index]) {
            printf("\n");

            chan_out_dev_debug(out, index);
        }
    }

    return true;
}

static bool sense_id(struct chan_out *out, uint8_t addr)
{
    if (chan_out_config(out, true, true) < 0) {
        return false;
    }

    if (chan_out_dev_config(out, addr, true) < 0) {
        return false;
    }

    uint8_t id[7];
    uint8_t status;

    ssize_t result = chan_exec_sense_id(out, addr, id, sizeof(id), &status);

    if (result < 0) {
        if (result == CHAN_ERR_DEVICE_NOTOP) {
            printf("Device not operational\n");
        } else if (result == CHAN_ERR_EXEC_STATUS) {
            char fmt_status_buf[CHAN_FMT_STATUS_BUF_SIZE];

            printf("Unexpected status: %s\n", chan_fmt_status(status, fmt_status_buf, sizeof(fmt_status_buf)));
        } else {
            printf("Error: %zd\n", result);
        }

        return false;
    }

    for (size_t index = 0; index < result; index++) {
        if (index > 0) {
            printf(" ");
        }

        printf("%.2X", id[index]);
    }

    printf("\n");

    return true;
}

struct wrap_test_case {
    uint32_t driver;
    char *driver_name;
    char *receiver_name;
    int driver_pin;
    int receiver_pin;
};

// Note this is NOT the IBM standard wrap wiring.
struct wrap_test_case wrap_test_cases[] = {
    { 0x00001, "Operational Out", "-", 51, -1 },
    { 0x00002, "Service Out", "Data In", 73, 15 },
    { 0x00004, "Hold Out", "Select In", 71, 57 },
    { 0x00008, "Suppress Out", "Disconnect In", 75, 53 },
    { 0x00010, "Command Out", "Request In", 37, 13 },
    { 0x00020, "Data Out", "Service In", 33, 55 },
    { 0x00040, "Address Out", "Metering In", 17, 11 },
    { 0x00080, "Select Out", "Address In", 19, 39 },
    { 0x00100, "Metering Out", "Status In", 31, 77 },
    { 0x00200, "Clock Out", "Operational In", 70, 59 },
    { 0x00400, "Mark 0 Out", "Mark 0 In", 29, 61 },
    { 0x40000, "Data 0 Out", "Data 0 In", 69, 5 },
    { 0x20000, "Data 1 Out", "Data 1 In", 7, 67 },
    { 0x10000, "Data 2 Out", "Data 2 In", 49, 25 },
    { 0x08000, "Data 3 Out", "Data 3 In", 27, 45 },
    { 0x04000, "Data 4 Out", "Data 4 In", 21, 23 },
    { 0x02000, "Data 5 Out", "Data 5 In", 63, 3 },
    { 0x01000, "Data 6 Out", "Data 6 In", 43, 65 },
    { 0x00800, "Data 7 Out", "Data 7 In", 1, 41 },
    { 0x80000, "Bus Out Parity", "Bus In Parity", 9, 47 },
    { 0xfffff, "ALL", "ALL", -1, -1 },
    { 0x00000, "NONE", "NONE", -1, -1 }
};

static bool wrap_test(struct chan_out *out)
{
    if (chan_out_config(out, false, true) < 0) {
        return false;
    }

    printf("Driver               | Receiver             | Result\n");
    printf("-------------------- | -------------------- | ------\n");

    bool success = true;

    size_t len = sizeof(wrap_test_cases) / sizeof(struct wrap_test_case);

    for (size_t index = 0; index < len; index++) {
        struct wrap_test_case *test_case = &wrap_test_cases[index];

        int result = chan_out_wrap_test(out, test_case->driver, NULL);

        if (result < 0) {
            printf("Wrap test error, channel may be enabled.\n");
            return false;
        }

        char driver[50];
        char receiver[50];

        fmt_wrap_wire(driver, test_case->driver_name, test_case->driver_pin);
        fmt_wrap_wire(receiver, test_case->receiver_name, test_case->receiver_pin);

        if (result == 0) {
            printf("%-15s | %-15s | pass\n", driver, receiver);
        } else {
            printf("%-15s | %-15s | FAIL\n", driver, receiver);

            success = false;
        }
    }

    return success;
}

static void fmt_wrap_wire(char *buf, char *name, int pin)
{
    sprintf(buf, "%-15s", name);

    if (pin != -1) {
        sprintf(buf + strlen(buf), " - %2d", pin);
    } else {
        strcat(buf + strlen(buf), "     ");
    }
}
