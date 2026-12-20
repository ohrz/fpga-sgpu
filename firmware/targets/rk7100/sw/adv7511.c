/* -----------------------------------------------------------------------------
 * File       : adv7511.c
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * -----------------------------------------------------------------------------
 * Description: adv7511 [start|stop|status]: the HDMI transmitter of the RK7100 (run as root on the board).
 *
 * The FPGA sends 1920x1080p60 as 24-bit RGB with separate syncs. This program sets the ADV7511 on the I2C0 of the
 * processor, with the values of the Linux driver (drivers/gpu/drm/bridge/adv7511).
 *
 * start: does nothing if the output is on already. The result is 1 if no display is connected. With a CTA-861 block for
 * HDMI in the EDID, the output is HDMI, else DVI. After the start, the chip ignores the hot plug pin, thus a new cable
 * or display needs no new start.
 * stop: power down.
 * -------------------------------------------------------------------------- */
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { CHIP = 0x39, EDID = 0x3f };    /* I2C addresses */

static int bus;

static void transfer(struct i2c_msg *msgs, int n)
{
    struct i2c_rdwr_ioctl_data data = { .msgs = msgs, .nmsgs = n };
    if (ioctl(bus, I2C_RDWR, &data) < 0) {
        fprintf(stderr, "adv7511: I2C: %s\n", strerror(errno));
        exit(1);
    }
}

/* one transfer with a repeated start: after a stop, the chip reads from register 0 */
static void read_block(int addr, uint8_t reg, uint8_t *buf, int n)
{
    struct i2c_msg msgs[2] = { { .addr = addr, .len = 1, .buf = &reg },
                               { .addr = addr, .flags = I2C_M_RD, .len = n, .buf = buf } };
    transfer(msgs, 2);
}

static uint8_t rd(uint8_t reg)
{
    uint8_t v;
    read_block(CHIP, reg, &v, 1);
    return v;
}

static void wr(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = { reg, value };
    struct i2c_msg msg = { .addr = CHIP, .len = 2, .buf = buf };
    transfer(&msg, 1);
}

static void update(uint8_t reg, uint8_t mask, uint8_t value)
{
    wr(reg, (rd(reg) & ~mask) | value);
}

/* power on, PLL locked, and the values of this program (0xd6 has a different value after a reset) */
static int running(void)
{
    return !(rd(0x41) & 0x40) && (rd(0x9e) & 0x10) && (rd(0xd6) & 0xc0) == 0xc0 && rd(0x16) == 0x30;
}

/* the hot plug state comes some time after the power on */
static int connected(void)
{
    for (int i = 0; i < 30; i++) {
        if (rd(0x42) & 0x40)
            return 1;
        usleep(100000);
    }
    return 0;
}

/* the chip reads the EDID. 1: the display has HDMI, 0: DVI or no EDID */
static int is_hdmi(void)
{
    static const uint8_t header[8] = { 0, 255, 255, 255, 255, 255, 255, 0 };
    uint8_t d[256];
    int i;

    wr(0x43, EDID << 1);
    wr(0x96, 0x04);                       /* clear the flag "EDID ready" */
    wr(0xc9, 0x03);
    wr(0xc9, 0x13);                       /* a new read of the EDID, 3 tries */
    for (i = 0; i < 20; i++) {
        usleep(50000);
        if (rd(0x96) & 0x04)
            break;
    }
    if (i == 20)
        return 0;
    for (i = 0; i < 256; i += 16)
        read_block(EDID, i, d + i, 16);
    if (memcmp(d, header, 8) || !d[126] || d[128] != 2)
        return 0;
    for (i = 132; i < 128 + d[130] && i < 252; i += (d[i] & 0x1f) + 1)
        if (d[i] >> 5 == 3 && d[i + 1] == 0x03 && d[i + 2] == 0x0c && d[i + 3] == 0x00)
            return 1;                     /* the vendor block of HDMI */
    return 0;
}

/* AVI InfoFrame: RGB, 16:9, VIC 16 (1920x1080p60) */
static void avi(void)
{
    static const uint8_t p[13] = { 0x00, 0x28, 0x00, 16 };
    uint8_t sum = 0x82 + 2 + 13;
    for (int i = 0; i < 13; i++)
        sum += p[i];
    wr(0x4a, 0xc0);                       /* packet update: the chip keeps the old packet */
    wr(0x52, 2);
    wr(0x53, 13);
    wr(0x54, -sum);
    for (int i = 0; i < 13; i++)
        wr(0x55 + i, p[i]);
    wr(0x4a, 0x80);
    update(0x44, 0x10, 0x10);             /* send the AVI InfoFrame */
}

static int start(void)
{
    static const uint8_t values[][2] = {
        { 0x98, 0x03 }, { 0x9a, 0xe0 }, { 0x9c, 0x30 }, { 0x9d, 0x61 }, { 0xa2, 0xa4 }, { 0xa3, 0xa4 }, { 0xe0, 0xd0 },
        { 0xf9, 0x00 },                   /* fixed values of the data sheet */
        { 0x15, 0x00 },                   /* input: 24-bit RGB 4:4:4, separate syncs */
        { 0x16, 0x30 },                   /* output: RGB 4:4:4, 8 bits */
        { 0x48, 0x00 }, { 0xd0, 0x00 },
        { 0xba, 0x60 },                   /* no clock delay: the FPGA sends the clock in the middle of the data */
        { 0x17, 0x02 },                   /* syncs not changed (positive), 16:9 */
        { 0x18, 0x46 },                   /* no color space conversion */
    };
    int hdmi;

    if (running())
        return 1;
    wr(0x41, 0x10);                       /* power on */
    wr(0xd6, 0xc0);                       /* ignore the hot plug pin, else it resets the registers */
    if (!connected()) {
        update(0x41, 0x40, 0x40);
        fputs("adv7511: no display\n", stderr);
        return 0;
    }
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++)
        wr(values[i][0], values[i][1]);
    update(0xfb, 0x06, 0x00);
    wr(0xa1, 0x00);                       /* the three data channels and the clock on */
    hdmi = is_hdmi();
    wr(0xaf, hdmi ? 0x16 : 0x14);         /* HDMI or DVI, no HDCP */
    if (hdmi)
        avi();
    else
        update(0x44, 0x10, 0x00);
    usleep(200000);
    return running();
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "start";
    int on;

    if (strcmp(cmd, "start") && strcmp(cmd, "stop") && strcmp(cmd, "status")) {
        fputs("usage: adv7511 [start|stop|status]\n", stderr);
        return 2;
    }
    if ((bus = open("/dev/i2c-0", O_RDWR)) < 0) {
        perror("adv7511: /dev/i2c-0");
        return 1;
    }
    if (!strcmp(cmd, "stop")) {
        update(0x41, 0x40, 0x40);
        return 0;
    }
    if (!strcmp(cmd, "start"))
        return !start();
    on = running();
    printf("output %s, display %s\n", !on ? "off" : rd(0xaf) & 2 ? "HDMI" : "DVI",
           rd(0x42) & 0x40 ? "connected" : "not connected");
    return !on;
}
