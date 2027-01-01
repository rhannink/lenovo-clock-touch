/* SPDX-License-Identifier: MIT
 * LTR578 configuration diagnostic and temporary integration-time test for Lenovo Smart Clock Gen 1.
 * The default mode and integration test do not touch measurement registers.
 * --sample explicitly reads status/data, which can consume pending readings.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <stdint.h>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BUS "/dev/i2c-0"
#define ADDR 0x53
#define RATE_REG 0x04
#define STOCK_RATE 0x22
#define TEST_RATE 0x03
#define TEST_SECONDS 90
#define SAMPLE_SECONDS 90

static volatile sig_atomic_t interrupted;
static void stop_test(int sig) { (void)sig; interrupted = 1; }

static int read_regs(int fd, uint8_t reg, uint8_t *value, uint16_t len) {
    struct i2c_msg msgs[2] = {
        { .addr = ADDR, .flags = 0, .len = 1, .buf = &reg },
        { .addr = ADDR, .flags = I2C_M_RD, .len = len, .buf = value }
    };
    struct i2c_rdwr_ioctl_data request = { .msgs = msgs, .nmsgs = 2 };
    int rc = ioctl(fd, I2C_RDWR, &request);
    if (rc != 2) {
        if (rc >= 0) errno = EIO;
        fprintf(stderr, "I2C register 0x%02x: %s\n", reg, strerror(errno));
        return -1;
    }
    return 0;
}

static int read_reg(int fd, uint8_t reg, uint8_t *value) {
    return read_regs(fd, reg, value, 1);
}

/* Read both channels as one contiguous transfer; low bytes first.
 * Only bits 19:0 hold ADC data. No configuration registers are written. */
static uint32_t adc20(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           (((uint32_t)p[2] & 0x0f) << 16);
}

static int sample(int fd) {
    static const int gain_values[] = {1, 3, 6, 9, 18, 0, 0, 0};
    static const int integration[] = {400, 200, 100, 50, 25, 0, 0, 0};
    static const int resolution[] = {20, 19, 18, 17, 16, 0, 0, 0};
    static const int interval[] = {25, 50, 100, 500, 0, 1000, 2000, 2000};
    fputs("Raw read-only measurement mode for 90 seconds. Status/data reads "
          "can consume the driver's pending sample. Ctrl+C to stop.\n", stderr);
    puts("seconds,ctrl,rate,gain,status,new_als,clear_raw,als_raw,gain_x,bits,integration_ms,interval_ms");
    fflush(stdout);
    struct sigaction action = {0};
    action.sa_handler = stop_test;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        sigaction(SIGHUP, &action, NULL)) {
        perror("sigaction"); return 1;
    }
    for (int i = 0; i < SAMPLE_SECONDS && !interrupted; i++) {
        uint8_t ctrl, rate, gain, status, data[6];
        if (read_reg(fd, 0x00, &ctrl) || read_reg(fd, 0x04, &rate) ||
            read_reg(fd, 0x05, &gain)) return 1;
        if (!(ctrl & 2) || (ctrl & 1)) {
            fputs("ALS disabled or proximity enabled during measurement; stopping.\n", stderr);
            return 1;
        }
        if (read_reg(fd, 0x07, &status) ||
            read_regs(fd, 0x0a, data, sizeof(data))) return 1;
        unsigned int res = (rate >> 4) & 7;
        printf("%d,0x%02x,0x%02x,0x%02x,0x%02x,%d,%u,%u,%d,%d,%d,%d\n",
               i, ctrl, rate, gain, status, !!(status & 0x08),
               (unsigned)adc20(data), (unsigned)adc20(data + 3),
               gain_values[gain & 7], resolution[res], integration[res],
               interval[rate & 7]);
        if (fflush(stdout) != 0) return 1;
        if (i + 1 == SAMPLE_SECONDS) break;
        struct timespec delay = { .tv_sec = 1, .tv_nsec = 0 };
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR && !interrupted) {}
    }
    return 0;
}

/* This diagnostic can write only the ALS measurement-rate register,
 * and only the two explicitly supported values. No arbitrary register writes. */
static int write_rate(int fd, uint8_t rate) {
    if (rate != STOCK_RATE && rate != TEST_RATE) return -1;
    uint8_t bytes[2] = { RATE_REG, rate };
    struct i2c_msg msg = { .addr = ADDR, .flags = 0, .len = 2, .buf = bytes };
    struct i2c_rdwr_ioctl_data request = { .msgs = &msg, .nmsgs = 1 };
    int rc = ioctl(fd, I2C_RDWR, &request);
    if (rc != 1) {
        if (rc >= 0) errno = EIO;
        perror("Writing ALS_MEAS_RATE");
        return -1;
    }
    return 0;
}

static int verify_rate(int fd, uint8_t expected) {
    uint8_t actual;
    if (read_reg(fd, RATE_REG, &actual)) return -1;
    if (actual != expected) {
        fprintf(stderr, "Expected rate 0x%02x, got 0x%02x.\n", expected, actual);
        return -1;
    }
    printf("Confirmed ALS_MEAS_RATE = 0x%02x\n", actual);
    return 0;
}

static int restore_rate(int fd) {
    uint8_t actual;
    if (read_reg(fd, RATE_REG, &actual)) return -1;
    if (actual == STOCK_RATE) {
        puts("Stock ALS_MEAS_RATE already active (0x22).");
        return 0;
    }
    if (actual != TEST_RATE) {
        fprintf(stderr, "Unexpected rate 0x%02x; not overwriting.\n", actual);
        return -1;
    }
    if (write_rate(fd, STOCK_RATE) || verify_rate(fd, STOCK_RATE)) return -1;
    puts("Restored stock ALS_MEAS_RATE (0x22).");
    return 0;
}

static int run_test(int fd) {
    struct sigaction action = {0};
    action.sa_handler = stop_test;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        sigaction(SIGHUP, &action, NULL)) {
        perror("sigaction"); return 1;
    }
    /* A disconnected output pipe must not prevent restoration. */
    signal(SIGPIPE, SIG_IGN);
    if (interrupted) return 1;
    int failed = write_rate(fd, TEST_RATE) || verify_rate(fd, TEST_RATE);
    if (!failed) {
        printf("20-bit / 400 ms integration / 500 ms interval; test for %d seconds.\n", TEST_SECONDS);
        puts("Read Android sensor events in another terminal. Ctrl+C ends the test.");
        fflush(stdout);
        for (int i = 0; i < TEST_SECONDS && !interrupted; i++) {
            struct timespec delay = { .tv_sec = 1, .tv_nsec = 0 };
            while (nanosleep(&delay, &delay) < 0 && errno == EINTR && !interrupted) {}
            /* Read only configuration, not the status or measurement data. */
            if ((i + 1) % 10 == 0 && !interrupted && verify_rate(fd, TEST_RATE)) {
                failed = 1;
                break;
            }
        }
    }
    if (restore_rate(fd)) {
        fputs("Could not confirm restoration: run --restore or reboot the clock.\n", stderr);
        return 1;
    }
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    int test = argc == 2 && !strcmp(argv[1], "--test-long");
    int restore = argc == 2 && !strcmp(argv[1], "--restore");
    int sampling = argc == 2 && !strcmp(argv[1], "--sample");
    if (argc != 1 && !test && !restore && !sampling) {
        fputs("Usage: ltr578diag [--test-long | --restore | --sample]\n", stderr);
        return 2;
    }
    int fd = open(BUS, O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror(BUS); return 1; }
    /* No I2C_SLAVE_FORCE: refuse a kernel-owned address. */
    if (ioctl(fd, I2C_SLAVE, ADDR) < 0) {
        perror("I2C_SLAVE 0x53"); close(fd); return 1;
    }
    uint8_t chip, ctrl, rate, gain;
    if (read_reg(fd, 0x06, &chip) != 0) { close(fd); return 1; }
    printf("PART_ID      0x06 = 0x%02x\n", chip);
    if (chip != 0xb1) {
        fputs("Unexpected chip ID; stopping.\n", stderr);
        close(fd); return 1;
    }
    if (read_reg(fd, 0x00, &ctrl) || read_reg(fd, 0x04, &rate) ||
        read_reg(fd, 0x05, &gain)) {
        close(fd); return 1;
    }
    printf("MAIN_CTRL    0x00 = 0x%02x (ALS %s; proximity %s)\n",
           ctrl, (ctrl & 2) ? "on" : "off", (ctrl & 1) ? "on" : "off");
    printf("ALS_MEAS_RATE 0x04 = 0x%02x\n", rate);
    printf("ALS_GAIN      0x05 = 0x%02x\n", gain);
    int result = 0;
    if (sampling) {
        if (!(ctrl & 2) || (ctrl & 1)) {
            fputs("Sampling requires ALS on and proximity off. No change made.\n", stderr);
            result = 1;
        } else {
            result = sample(fd);
        }
    } else if (test) {
        if (ctrl != 0x02 || rate != STOCK_RATE || gain != 0x04) {
            fputs("Test requires ALS on, proximity off, rate 0x22 and gain 0x04. No change made.\n", stderr);
            result = 1;
        } else {
            result = run_test(fd);
        }
    } else if (restore) {
        result = restore_rate(fd) ? 1 : 0;
    }
    close(fd);
    return result;
}
