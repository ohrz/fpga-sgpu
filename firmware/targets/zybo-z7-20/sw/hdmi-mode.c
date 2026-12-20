/* -----------------------------------------------------------------------------
 * File       : hdmi-mode.c
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * -----------------------------------------------------------------------------
 * Description: hdmi-mode [start [60|30]|stop|status]: the HDMI mode of the Zybo (run as root on the board).
 *
 * 1080p60 with the CEA timing needs a pixel clock of 148.5 MHz and a serial clock of 742.5 MHz. This is above the
 * limit of the clock buffer of the -1 device (600 MHz), thus the picture can have dropouts. The timing with reduced
 * blanking needs 133.32 MHz and had none. Each line is 1.3 % longer, the frame rate is 60.00 Hz.
 *
 * start 30 sets 1080p30 (CEA timing, 74.25 MHz). A line then has about twice the time of 1080p60 (4,444 and 2,250
 * core clocks).
 *
 * start: sets the mode and stays in the background. The mode is active only while the program runs. start with the
 * other rate changes the mode.
 * -------------------------------------------------------------------------- */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <drm/drm.h>

#define PID_FILE "/run/sgpu-hdmi-mode.pid"

static const struct drm_mode_modeinfo modes[2] = {
    { .clock = 133320, .hdisplay = 1920, .hsync_start = 1928, .hsync_end = 1960, .htotal = 2000,
      .vdisplay = 1080, .vsync_start = 1097, .vsync_end = 1105, .vtotal = 1111, .vrefresh = 60,
      .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_NVSYNC, .type = DRM_MODE_TYPE_DRIVER, .name = "1080p60-rb" },
    { .clock = 74250, .hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
      .vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125, .vrefresh = 30,
      .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC, .type = DRM_MODE_TYPE_DRIVER, .name = "1080p30" },
};

/* sets the mode with a black frame buffer on the first connector. The file stays open: it holds the mode */
static int set_mode(const struct drm_mode_modeinfo *mode)
{
    uint32_t crtc[8], conn[8];
    struct drm_mode_card_res res = { .crtc_id_ptr = (uintptr_t)crtc, .connector_id_ptr = (uintptr_t)conn,
                                     .count_crtcs = 8, .count_connectors = 8 };
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res))
        return -1;
    if (!res.count_crtcs || !res.count_connectors) {
        errno = ENODEV;
        return -1;
    }
    struct drm_mode_create_dumb dumb = { .width = mode->hdisplay, .height = mode->vdisplay, .bpp = 32 };
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb))
        return -1;
    struct drm_mode_fb_cmd fb = { .width = dumb.width, .height = dumb.height, .pitch = dumb.pitch, .bpp = 32,
                                  .depth = 24, .handle = dumb.handle };
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb))
        return -1;
    struct drm_mode_crtc set = { .set_connectors_ptr = (uintptr_t)conn, .count_connectors = 1, .crtc_id = crtc[0],
                                 .fb_id = fb.fb_id, .mode_valid = 1, .mode = *mode };
    return ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &set);
}

/* the process that holds the mode (0: none) and its rate */
static int running(int *rate)
{
    int pid = 0;
    char path[32], name[32] = "";
    FILE *f = fopen(PID_FILE, "r");
    if (!f)
        return 0;
    if (fscanf(f, "%d %d", &pid, rate) != 2)
        pid = 0;
    fclose(f);
    snprintf(path, sizeof path, "/proc/%d/comm", pid);
    if (!pid || !(f = fopen(path, "r")))
        return 0;
    if (!fgets(name, sizeof name, f) || strncmp(name, "hdmi-mode", 9))
        pid = 0;
    fclose(f);
    return pid;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "start";
    int active = 0, pid = running(&active), rate = argc > 2 ? atoi(argv[2]) : 60;

    if (!strcmp(cmd, "status")) {
        if (pid)
            printf("active, %d Hz\n", active);
        else
            puts("not active");
        return !pid;
    }
    if (!strcmp(cmd, "stop"))
        return pid ? kill(pid, SIGTERM) != 0 : 0;
    if (strcmp(cmd, "start") || (rate != 60 && rate != 30)) {
        fputs("usage: hdmi-mode [start [60|30]|stop|status]\n", stderr);
        return 2;
    }
    if (pid && active == rate)
        return 0;
    if (pid) {
        kill(pid, SIGTERM);
        while (!kill(pid, 0))
            usleep(50000);
    }

    int p[2];
    if (pipe(p) || (pid = fork()) < 0) {
        perror("hdmi-mode");
        return 1;
    }
    if (pid) {   /* waits for the result of the process in the background */
        int err = EIO;
        close(p[1]);
        if (read(p[0], &err, sizeof err) != sizeof err)
            err = EIO;
        if (err)
            fprintf(stderr, "hdmi-mode: %s\n", strerror(err));
        return err != 0;
    }
    setsid();
    int err = set_mode(&modes[rate == 30]) ? errno : 0;
    FILE *f = err ? NULL : fopen(PID_FILE, "w");
    if (f) {
        fprintf(f, "%d %d\n", (int)getpid(), rate);
        fclose(f);
    }
    int null = open("/dev/null", O_RDWR);
    for (int k = 0; k < 3; k++)
        dup2(null, k);
    if (write(p[1], &err, sizeof err) != sizeof err || err)
        return 1;
    close(p[1]);
    for (;;)
        pause();
}
