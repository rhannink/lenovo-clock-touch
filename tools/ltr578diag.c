/* SPDX-License-Identifier: MIT
 * Read-only LTR578 configuration diagnostic for Lenovo Smart Clock Gen 1.
 * Does not touch status/data registers (which may consume pending readings).
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BUS "/dev/i2c-0"
#define ADDR 0x53

static int read_reg(int fd, uint8_t reg, uint8_t *value) {
    struct i2c_msg msgs[2] = {
        { .addr = ADDR, .flags = 0, .len = 1, .buf = &reg },
        { .addr = ADDR, .flags = I2C_M_RD, .len = 1, .buf = value }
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

int main(int argc, char **argv) {
    (void)argv;
    if (argc != 1) {
        fputs("Usage: ltr578diag (read-only; no arguments)\n", stderr);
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
    close(fd);
    printf("MAIN_CTRL    0x00 = 0x%02x (ALS %s; proximity %s)\n",
           ctrl, (ctrl & 2) ? "on" : "off", (ctrl & 1) ? "on" : "off");
    printf("ALS_MEAS_RATE 0x04 = 0x%02x\n", rate);
    printf("ALS_GAIN      0x05 = 0x%02x\n", gain);
    return 0;
}
