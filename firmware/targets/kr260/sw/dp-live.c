/* -----------------------------------------------------------------------------
 * File       : dp-live.c
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * -----------------------------------------------------------------------------
 * Description: dp-live [start|stop|status]: the DisplayPort of the KR260 shows the picture of the PL (run as root on
 * the board).
 *
 * The display controller of the PS has two video sources: a frame buffer in memory and the live input from the PL.
 * Linux (zynqmp-dpsub) trains the link with a frame buffer of 1920x1080 at 60 Hz. start then changes the source to the
 * live input, with the pixel clock and the timing of the PL:
 *   - the driver trains the link again (blank and unblank of fb0), because a restart of the display can drop the link
 *   - the graphics layer is above the video layer, thus it goes off and its global alpha is 0
 *   - the main stream of the transmitter goes off and on. Without this step, the picture is displaced
 *
 * start: does nothing if the live input is on already. Do it again after a change of the display. The result is 1 if no
 * display is connected or if its mode is not 1920x1080 at 60 Hz of CEA-861.
 * stop: the console of Linux comes back.
 * -------------------------------------------------------------------------- */
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define FB_BLANK  "/sys/class/graphics/fb0/blank"
#define CONNECTOR "/sys/class/drm/card*-DP-1/"
#define POWER     "/sys/bus/platform/drivers/zynqmp-dpsub/fd4a0000.display/power/runtime_status"

/* registers: zynqmp_disp_regs.h and zynqmp_dp.c of Linux. Other addresses can stop the bus */
enum { DP = 0xfd4a0000, BLEND = 0xfd4aa000, AVBUF = 0xfd4ab000 };
enum {
    MAIN_STREAM_ENABLE = 0x084,    /* DP */
    GLOBAL_ALPHA = 0x00c,          /* BLEND: bit 0 enable, bits 8:1 alpha */
    LAYER_CONTROL0 = 0x018,        /* video layer, bit 1 RGB */
    IN1CSC_COEFF = 0x044,          /* 9 words */
    IN1CSC_OFFSET = 0x068,         /* 3 words */
    OUTPUT = 0x070,                /* AVBUF: [1:0] video 0 live, 3 none. [3:2] graphics 1 memory, 3 none */
    CLK_SRC = 0x120,               /* bit 0 video clock, bit 1 audio clock, bit 2 video timing: 1 = from the PS */
    SRST = 0x124,                  /* bit 1 reset of the video path */
    VID_COMP_SF = 0x20c,           /* 3 words */
    LIVE_VID_CONFIG = 0x224,       /* [2:0] 1 = 8 bits, [5:4] 0 = RGB */
};

/* main stream attributes of the mode, DP registers 0x180 to 0x1a0 */
static const struct { uint16_t reg, value; const char *name; } mode[] = {
    { 0x180, 2200, "htotal" }, { 0x184, 1125, "vtotal" }, { 0x188, 3, "polarity" }, { 0x18c, 44, "hsync" },
    { 0x190, 5, "vsync" }, { 0x194, 1920, "width" }, { 0x198, 1080, "height" }, { 0x19c, 192, "hstart" },
    { 0x1a0, 41, "vstart" },
};

static volatile uint32_t *dp, *blend, *avbuf;

static volatile uint32_t *map(int fd, off_t base)
{
    void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
    return p == MAP_FAILED ? NULL : p;
}

static uint32_t rd(volatile uint32_t *base, int reg) { return base[reg / 4]; }
static void wr(volatile uint32_t *base, int reg, uint32_t value) { base[reg / 4] = value; }

/* file operations: path can be a pattern */
static int put(const char *path, const char *text)
{
    glob_t g;
    int ok = 0;
    if (!glob(path, 0, NULL, &g)) {
        FILE *f = fopen(g.gl_pathv[0], "w");
        ok = f && fputs(text, f) >= 0;
        if (f && fclose(f))
            ok = 0;
        globfree(&g);
    }
    return ok;
}

static int has(const char *path, const char *text)
{
    glob_t g;
    char line[32] = "";
    if (!glob(path, 0, NULL, &g)) {
        FILE *f = fopen(g.gl_pathv[0], "r");
        if (f) {
            if (!fgets(line, sizeof line, f))
                line[0] = 0;
            fclose(f);
        }
        globfree(&g);
    }
    line[strcspn(line, "\n")] = 0;
    return !strcmp(line, text);
}

/* the registers have a clock only while Linux uses the display */
static int display_on(void)
{
    return has(CONNECTOR "status", "connected") && has(POWER, "active") && !access(FB_BLANK, W_OK);
}

static int mode_ok(void)
{
    int ok = 1;
    for (unsigned i = 0; i < sizeof mode / sizeof *mode; i++) {
        uint32_t v = rd(dp, mode[i].reg);
        if (v != mode[i].value) {
            fprintf(stderr, "dp-live: %s is %u, not %u\n", mode[i].name, v, mode[i].value);
            ok = 0;
        }
    }
    if (!ok)
        fputs("dp-live: the mode of the display is not 1920x1080 at 60 Hz\n", stderr);
    return ok;
}

static int live(void)
{
    return (rd(avbuf, OUTPUT) & 15) == 12 && !(rd(avbuf, CLK_SRC) & 5) && (rd(dp, MAIN_STREAM_ENABLE) & 1);
}

static void restart_stream(void)
{
    wr(avbuf, SRST, 2);
    wr(avbuf, SRST, 0);
    wr(dp, MAIN_STREAM_ENABLE, 0);
    usleep(50000);
    wr(dp, MAIN_STREAM_ENABLE, 1);
}

static int start(void)
{
    if (!put(FB_BLANK, "1"))
        return 0;
    usleep(500000);
    if (!put(FB_BLANK, "0"))
        return 0;
    usleep(500000);
    if (!display_on())
        return 0;
    wr(avbuf, LIVE_VID_CONFIG, 1);
    for (int i = 0; i < 3; i++) {
        wr(avbuf, VID_COMP_SF + 4 * i, 0x10101);
        wr(blend, IN1CSC_OFFSET + 4 * i, 0);
    }
    for (int i = 0; i < 9; i++)
        wr(blend, IN1CSC_COEFF + 4 * i, i % 4 ? 0 : 0x1000);
    wr(blend, LAYER_CONTROL0, 2);
    wr(blend, GLOBAL_ALPHA, 1);
    wr(avbuf, CLK_SRC, rd(avbuf, CLK_SRC) & 2);
    wr(avbuf, OUTPUT, (rd(avbuf, OUTPUT) & ~15u) | 12);
    restart_stream();
    return live();
}

static void stop(void)
{
    wr(avbuf, OUTPUT, (rd(avbuf, OUTPUT) & ~15u) | 7);
    wr(blend, GLOBAL_ALPHA, 0x1ff);
    wr(avbuf, CLK_SRC, rd(avbuf, CLK_SRC) | 5);
    restart_stream();
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "start";
    int is_start = !strcmp(cmd, "start"), fd;

    if (!is_start && strcmp(cmd, "stop") && strcmp(cmd, "status")) {
        fputs("usage: dp-live [start|stop|status]\n", stderr);
        return 2;
    }
    if (!display_on()) {
        put(CONNECTOR "status", "detect");    /* Linux can miss a display that comes later */
        sleep(1);
        if (!display_on()) {
            fputs("dp-live: no display\n", stderr);
            return 1;
        }
    }
    if ((fd = open("/dev/mem", O_RDWR | O_SYNC)) < 0 || !(dp = map(fd, DP)) || !(blend = map(fd, BLEND)) ||
        !(avbuf = map(fd, AVBUF))) {
        perror("dp-live: /dev/mem");
        return 1;
    }
    if (!strcmp(cmd, "status")) {
        puts(live() ? "live input of the PL" : "frame buffer of Linux");
        return !live();
    }
    if (!is_start) {
        if (live())
            stop();
        return 0;
    }
    if (live() && mode_ok())
        return 0;
    if (!mode_ok())
        return 1;
    if (!start()) {
        fputs("dp-live: the live input does not start\n", stderr);
        return 1;
    }
    return 0;
}
