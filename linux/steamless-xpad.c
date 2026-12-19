/* steamless-xpad: use a Steam Controller (2026) as an Xbox 360 controller on Linux,
 * without Steam.
 *
 * It detaches the controller's USB interface from the kernel driver, so Steam and games
 * stop seeing the original, and mirrors its input onto a virtual Xbox 360 pad made with
 * /dev/uinput. Stopping the program hands the controller back.
 *
 * Controller report layout and commands follow SteamlessController,
 * Copyright (c) 2026 Dylan Deverill, MIT License
 * (https://github.com/ddeverill/SteamlessController).
 *
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/uinput.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define VALVE 0x28de
#define PID_WIRED 0x1302
#define PID_PUCK 0x1304
#define PID_NEREID 0x1305 /* receiver built into the Steam Machine */

#define SYS_USB "/sys/bus/usb/devices"
#define MAX_LINKS 8
#define NUM_URBS 4
#define REPORT_MAX 64
#define MAX_FX 16
#define MAX_USB_ERRORS 50

#define SCAN_MS 1000
#define LIZARD_MS 2000 /* firmware returns to mouse/keyboard mode unless reminded */
#define RUMBLE_MS 40   /* rumble fades unless refreshed */

/* Bits of the 32-bit little-endian button field at report offset 2. */
enum {
    B_A = 1u << 0, B_B = 1u << 1, B_X = 1u << 2, B_Y = 1u << 3,
    B_RS = 1u << 5, B_MENU = 1u << 6, B_R4 = 1u << 7, B_R5 = 1u << 8,
    B_RB = 1u << 9, B_DOWN = 1u << 10, B_RIGHT = 1u << 11, B_LEFT = 1u << 12,
    B_UP = 1u << 13, B_VIEW = 1u << 14, B_LS = 1u << 15, B_STEAM = 1u << 16,
    B_L4 = 1u << 17, B_L5 = 1u << 18, B_LB = 1u << 19,
};

static const struct { uint16_t code; uint32_t mask, paddle; } KEYS[] = {
    {BTN_A, B_A, B_R5},      {BTN_B, B_B, B_R4},     {BTN_X, B_X, B_L5},
    {BTN_Y, B_Y, B_L4},      {BTN_TL, B_LB, 0},      {BTN_TR, B_RB, 0},
    {BTN_SELECT, B_VIEW, 0}, {BTN_START, B_MENU, 0}, {BTN_MODE, B_STEAM, 0},
    {BTN_THUMBL, B_LS, 0},   {BTN_THUMBR, B_RS, 0},
};
static const struct { uint16_t code; int min, max, fuzz, flat; } AXES[] = {
    {ABS_X, -32768, 32767, 16, 128},  {ABS_Y, -32768, 32767, 16, 128},
    {ABS_Z, 0, 255, 0, 0},            {ABS_RX, -32768, 32767, 16, 128},
    {ABS_RY, -32768, 32767, 16, 128}, {ABS_RZ, 0, 255, 0, 0},
    {ABS_HAT0X, -1, 1, 0, 0},         {ABS_HAT0Y, -1, 1, 0, 0},
};
#define N_KEYS (sizeof KEYS / sizeof *KEYS)
#define N_AXES (sizeof AXES / sizeof *AXES)

struct state { int key[N_KEYS], axis[N_AXES]; };

struct effect {
    uint16_t strong, weak;
    int length, delay, count; /* length and delay in ms; length 0 plays until stopped */
    bool playing;
    int64_t started;
};

struct link {
    char name[NAME_MAX + 1]; /* sysfs interface name, e.g. 3-2:1.0 */
    int fd, pad, ifnum;
    uint8_t ep_in, ep_out;
    bool connected, dead;
    struct usbdevfs_urb urb[NUM_URBS];
    uint8_t buf[NUM_URBS][REPORT_MAX];
    int usb_errors;
    unsigned long reports;
    int64_t lizard_at, rumble_at;
    struct state last;
    struct effect fx[MAX_FX];
    uint16_t strong, weak; /* last rumble sent */
};

static struct link *links[MAX_LINKS];
static bool paddles, verbose;
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig; stop = 1; }

static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- report conversion ---- */

static int le16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
static int trigger(int v) { return v <= 0 ? 0 : v * 255 / 32767; }
static int flip(int v) { return v == -32768 ? 32767 : -v; } /* evdev Y grows downwards */

static void convert(const uint8_t *r, struct state *s) {
    uint32_t b = r[2] | r[3] << 8 | r[4] << 16 | (uint32_t)r[5] << 24;
    for (size_t i = 0; i < N_KEYS; i++)
        s->key[i] = (b & (KEYS[i].mask | (paddles ? KEYS[i].paddle : 0))) != 0;
    s->axis[0] = le16(r + 10);
    s->axis[1] = flip(le16(r + 12));
    s->axis[2] = trigger(le16(r + 6));
    s->axis[3] = le16(r + 14);
    s->axis[4] = flip(le16(r + 16));
    s->axis[5] = trigger(le16(r + 8));
    s->axis[6] = !!(b & B_RIGHT) - !!(b & B_LEFT);
    s->axis[7] = !!(b & B_DOWN) - !!(b & B_UP);
}

/* ---- rumble mixing ---- */

static void mix(struct effect *fx, int64_t now, uint16_t *strong, uint16_t *weak) {
    unsigned s = 0, w = 0;
    for (int i = 0; i < MAX_FX; i++) {
        struct effect *e = &fx[i];
        if (!e->playing) continue;
        int64_t t = now - e->started;
        if (e->length) {
            int64_t cycle = e->delay + e->length;
            if (t >= cycle * e->count) { e->playing = false; continue; }
            t %= cycle;
        }
        if (t < e->delay) continue;
        s += e->strong;
        w += e->weak;
    }
    *strong = s > 0xffff ? 0xffff : s;
    *weak = w > 0xffff ? 0xffff : w;
}

/* ---- controller commands ---- */

static int control(struct link *l, uint8_t type, uint8_t req, uint16_t value, uint8_t *data, int len) {
    struct usbdevfs_ctrltransfer t = {.bRequestType = type, .bRequest = req, .wValue = value,
        .wIndex = l->ifnum, .wLength = len, .timeout = 500, .data = data};
    int r = -1;
    for (int i = 0; i < 5; i++) { /* the firmware occasionally stalls; retrying works */
        r = ioctl(l->fd, USBDEVFS_CONTROL, &t);
        if (r >= 0 || errno != EPIPE) break;
        usleep(10000);
    }
    return r;
}

static int set_feature(struct link *l, uint8_t *r) {
    return control(l, 0x21, 0x09, 0x0300 | r[0], r, REPORT_MAX);
}

static void lizard_off(struct link *l) {
    uint8_t clear[REPORT_MAX] = {0x01, 0x81, 0};
    /* left (8) and right (7) trackpad mode: none */
    uint8_t pads[REPORT_MAX] = {0x01, 0x87, 6, 0x08, 0, 0, 0x07, 0, 0};
    if ((set_feature(l, clear) < 0 || set_feature(l, pads) < 0) && errno != ENODEV && verbose)
        say("%s: turning off mouse mode failed: %s", l->name, strerror(errno));
}

/* Hand mouse/keyboard mode back, as SteamlessController does on exit. */
static void lizard_on(struct link *l) {
    uint8_t maps[REPORT_MAX] = {0x01, 0x85, 0}, defaults[REPORT_MAX] = {0x01, 0x8e, 0};
    set_feature(l, maps);
    set_feature(l, defaults);
}

static bool slot_has_controller(struct link *l) {
    uint8_t q[REPORT_MAX] = {0x02, 0xb4, 0}, a[REPORT_MAX] = {0x02};
    if (set_feature(l, q) < 0) return false;
    int n = control(l, 0xa1, 0x01, 0x0302, a, sizeof a);
    return n >= 4 && a[1] == 0xb4 && a[3] == 2;
}

static int send_rumble(struct link *l, uint16_t strong, uint16_t weak) {
    uint8_t r[10] = {0x80, 0, 0, 0, strong & 0xff, strong >> 8, 0, weak & 0xff, weak >> 8, 0};
    if (l->ep_out) {
        struct usbdevfs_bulktransfer t = {.ep = l->ep_out, .len = sizeof r, .timeout = 50, .data = r};
        if (ioctl(l->fd, USBDEVFS_BULK, &t) >= 0) return 0;
    }
    return control(l, 0x21, 0x09, 0x0280, r, sizeof r) < 0 ? -1 : 0;
}

static void service_rumble(struct link *l, int64_t now) {
    uint16_t s, w;
    mix(l->fx, now, &s, &w);
    if (!(s | w | l->strong | l->weak) || now < l->rumble_at) return;
    if (send_rumble(l, s, w) < 0 && verbose) say("%s: rumble failed: %s", l->name, strerror(errno));
    l->strong = s;
    l->weak = w;
    l->rumble_at = now + RUMBLE_MS;
}

/* ---- virtual Xbox 360 pad ---- */

static int pad_open(void) {
    int fd = open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) >= 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) >= 0 &&
              ioctl(fd, UI_SET_EVBIT, EV_FF) >= 0 && ioctl(fd, UI_SET_FFBIT, FF_RUMBLE) >= 0;
    for (size_t i = 0; ok && i < N_KEYS; i++) ok = ioctl(fd, UI_SET_KEYBIT, KEYS[i].code) >= 0;
    for (size_t i = 0; ok && i < N_AXES; i++) {
        struct uinput_abs_setup a = {.code = AXES[i].code, .absinfo = {.minimum = AXES[i].min,
            .maximum = AXES[i].max, .fuzz = AXES[i].fuzz, .flat = AXES[i].flat}};
        ok = ioctl(fd, UI_ABS_SETUP, &a) >= 0;
    }
    /* the identity the kernel gives a real wired Xbox 360 controller */
    struct uinput_setup u = {.id = {BUS_USB, 0x045e, 0x028e, 0x0114},
        .name = "Microsoft X-Box 360 pad", .ff_effects_max = MAX_FX};
    ok = ok && ioctl(fd, UI_DEV_SETUP, &u) >= 0 && ioctl(fd, UI_DEV_CREATE) >= 0;
    if (!ok) { int e = errno; close(fd); errno = e; return -1; }
    return fd;
}

static int diff(const struct state *old, const struct state *new, struct input_event *ev) {
    int n = 0;
    for (size_t i = 0; i < N_KEYS; i++)
        if (old->key[i] != new->key[i])
            ev[n++] = (struct input_event){.type = EV_KEY, .code = KEYS[i].code, .value = new->key[i]};
    for (size_t i = 0; i < N_AXES; i++)
        if (old->axis[i] != new->axis[i])
            ev[n++] = (struct input_event){.type = EV_ABS, .code = AXES[i].code, .value = new->axis[i]};
    if (n) ev[n++] = (struct input_event){.type = EV_SYN, .code = SYN_REPORT};
    return n;
}

static void pad_update(struct link *l, const struct state *s) {
    struct input_event ev[N_KEYS + N_AXES + 1];
    int n = diff(&l->last, s, ev);
    if (n && write(l->pad, ev, n * sizeof *ev) == (ssize_t)(n * sizeof *ev)) l->last = *s;
}

/* Rumble requests from games arrive as events on the uinput device. */
static void pad_events(struct link *l) {
    struct input_event ev;
    while (read(l->pad, &ev, sizeof ev) == sizeof ev) {
        if (ev.type == EV_UINPUT && ev.code == UI_FF_UPLOAD) {
            struct uinput_ff_upload u = {.request_id = ev.value};
            if (ioctl(l->pad, UI_BEGIN_FF_UPLOAD, &u) < 0) continue;
            int id = u.effect.id;
            if (u.effect.type == FF_RUMBLE && id >= 0 && id < MAX_FX) {
                struct effect *e = &l->fx[id];
                e->strong = u.effect.u.rumble.strong_magnitude;
                e->weak = u.effect.u.rumble.weak_magnitude;
                e->length = u.effect.replay.length;
                e->delay = u.effect.replay.delay;
                e->started = now_ms(); /* changing a running effect restarts it */
            } else {
                u.retval = -EINVAL;
            }
            ioctl(l->pad, UI_END_FF_UPLOAD, &u);
        } else if (ev.type == EV_UINPUT && ev.code == UI_FF_ERASE) {
            struct uinput_ff_erase e = {.request_id = ev.value};
            if (ioctl(l->pad, UI_BEGIN_FF_ERASE, &e) < 0) continue;
            if (e.effect_id < MAX_FX) l->fx[e.effect_id] = (struct effect){0};
            ioctl(l->pad, UI_END_FF_ERASE, &e);
        } else if (ev.type == EV_FF && ev.code < MAX_FX) {
            struct effect *e = &l->fx[ev.code];
            e->playing = ev.value > 0;
            e->count = ev.value;
            e->started = now_ms();
        }
    }
}

static void set_connected(struct link *l, bool on) {
    if (on == l->connected) return;
    if (on) {
        l->pad = pad_open();
        if (l->pad < 0) {
            say("%s: cannot create the virtual Xbox controller: %s", l->name, strerror(errno));
            l->dead = true;
            return;
        }
        memset(&l->last, 0, sizeof l->last);
        memset(l->fx, 0, sizeof l->fx);
        l->strong = l->weak = 0;
        l->lizard_at = 0;
        say("%s: Steam Controller is now an Xbox 360 controller", l->name);
    } else {
        if (l->strong | l->weak) send_rumble(l, 0, 0);
        close(l->pad); /* also releases any held buttons */
        l->pad = -1;
        say("%s: controller disconnected (%lu reports)", l->name, l->reports);
    }
    l->connected = on;
}

/* ---- USB ---- */

static unsigned sys_num(const char *dev, const char *file, int base) {
    char path[PATH_MAX], text[32] = "";
    snprintf(path, sizeof path, SYS_USB "/%s/%s", dev, file);
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    if (!fgets(text, sizeof text, f)) text[0] = 0;
    fclose(f);
    return strtoul(text, NULL, base);
}

static int open_node(const char *dev) {
    char path[64];
    snprintf(path, sizeof path, "/dev/bus/usb/%03u/%03u", sys_num(dev, "busnum", 10), sys_num(dev, "devnum", 10));
    return open(path, O_RDWR | O_CLOEXEC);
}

static void rebind_driver(int fd, int ifnum) {
    struct usbdevfs_ioctl c = {.ifno = ifnum, .ioctl_code = USBDEVFS_CONNECT};
    ioctl(fd, USBDEVFS_IOCTL, &c);
}

static void find_endpoints(const char *iface, uint8_t *in, uint8_t *out) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, SYS_USB "/%s", iface);
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "ep_", 3)) continue;
        uint8_t addr = strtoul(e->d_name + 3, NULL, 16);
        *(addr & 0x80 ? in : out) = addr;
    }
    closedir(d);
}

static void link_close(struct link *l) {
    set_connected(l, false);
    lizard_on(l);
    for (int i = 0; i < NUM_URBS; i++) ioctl(l->fd, USBDEVFS_DISCARDURB, &l->urb[i]);
    unsigned n = l->ifnum;
    ioctl(l->fd, USBDEVFS_RELEASEINTERFACE, &n);
    rebind_driver(l->fd, l->ifnum);
    close(l->fd); /* frees any URB still in flight */
    free(l);
}

static void link_open(const char *dev, const char *iface, bool wireless) {
    static char last_error[160];
    int slot = 0;
    while (slot < MAX_LINKS && links[slot]) slot++;
    if (slot == MAX_LINKS) return;
    struct link *l = calloc(1, sizeof *l);
    if (!l) return;
    snprintf(l->name, sizeof l->name, "%s", iface);
    l->pad = -1;
    l->ifnum = sys_num(iface, "bInterfaceNumber", 16);
    find_endpoints(iface, &l->ep_in, &l->ep_out);
    l->fd = open_node(dev);

    /* never take an interface from another program that has already claimed it */
    struct usbdevfs_disconnect_claim c = {.interface = l->ifnum,
        .flags = USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER, .driver = "usbfs"};
    if (!l->ep_in || l->fd < 0 || ioctl(l->fd, USBDEVFS_DISCONNECT_CLAIM, &c) < 0) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s: cannot take over the controller: %s", iface, strerror(errno));
        if (strcmp(msg, last_error)) say("%s", msg); /* retried every second, reported once */
        snprintf(last_error, sizeof last_error, "%s", msg);
        if (l->fd >= 0) close(l->fd);
        free(l);
        return;
    }
    last_error[0] = 0;
    links[slot] = l;
    for (int i = 0; i < NUM_URBS; i++) {
        l->urb[i] = (struct usbdevfs_urb){.type = USBDEVFS_URB_TYPE_INTERRUPT, .endpoint = l->ep_in,
            .buffer = l->buf[i], .buffer_length = REPORT_MAX};
        if (ioctl(l->fd, USBDEVFS_SUBMITURB, &l->urb[i]) < 0) { l->dead = true; return; }
    }
    if (!wireless || slot_has_controller(l)) set_connected(l, true);
}

/* Visit every controller interface: the only one on a cable, slots 2-5 on a receiver. */
static void each_interface(void (*visit)(const char *dev, const char *iface, bool wireless)) {
    DIR *d = opendir(SYS_USB);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char dev[NAME_MAX + 1];
        snprintf(dev, sizeof dev, "%s", e->d_name);
        char *colon = strchr(dev, ':');
        if (!colon) continue;
        *colon = 0;
        if (sys_num(dev, "idVendor", 16) != VALVE) continue;
        unsigned pid = sys_num(dev, "idProduct", 16), n = sys_num(e->d_name, "bInterfaceNumber", 16);
        bool receiver = pid == PID_PUCK || pid == PID_NEREID;
        if (sys_num(e->d_name, "bInterfaceClass", 16) != 3) continue;
        if (pid == PID_WIRED || (receiver && n >= 2 && n <= 5)) visit(dev, e->d_name, receiver);
    }
    closedir(d);
}

static void scan_visit(const char *dev, const char *iface, bool wireless) {
    for (int i = 0; i < MAX_LINKS; i++)
        if (links[i] && !strcmp(links[i]->name, iface)) return;
    link_open(dev, iface, wireless);
}

/* Give back interfaces left without a driver, e.g. after this program was killed. */
static void restore_visit(const char *dev, const char *iface, bool wireless) {
    (void)wireless;
    char path[PATH_MAX];
    snprintf(path, sizeof path, SYS_USB "/%s/driver", iface);
    if (access(path, F_OK) == 0) return;
    int fd = open_node(dev);
    if (fd < 0) return;
    rebind_driver(fd, sys_num(iface, "bInterfaceNumber", 16));
    close(fd);
    say("%s: handed back to the system", iface);
}

static void handle_report(struct link *l, const uint8_t *r, int n) {
    if (n < 2) return;
    if (r[0] == 0x42 || r[0] == 0x45 || r[0] == 0x47) { /* controller state */
        if (n < 18) return;
        set_connected(l, true);
        if (!l->connected) return;
        struct state s;
        convert(r, &s);
        pad_update(l, &s);
        if (verbose && l->reports == 0) say("%s: receiving input (report 0x%02x, %d bytes)", l->name, r[0], n);
        l->reports++;
    } else if (r[0] == 0x79 || r[0] == 0x46) { /* wireless connect / disconnect */
        if (r[1] == 2) set_connected(l, true);
        else if (r[1] == 1) set_connected(l, false);
    }
}

static void reap(struct link *l) {
    struct usbdevfs_urb *u;
    while (!l->dead && ioctl(l->fd, USBDEVFS_REAPURBNDELAY, &u) == 0) {
        if (u->status == 0) {
            l->usb_errors = 0;
            handle_report(l, u->buffer, u->actual_length);
        } else {
            if (u->status == -EPIPE) {
                unsigned ep = l->ep_in;
                ioctl(l->fd, USBDEVFS_CLEAR_HALT, &ep);
            }
            if (u->status == -ENODEV || u->status == -ESHUTDOWN || ++l->usb_errors > MAX_USB_ERRORS) l->dead = true;
        }
        if (!l->dead && ioctl(l->fd, USBDEVFS_SUBMITURB, u) < 0) l->dead = true;
    }
    if (errno == ENODEV) l->dead = true;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--paddles")) paddles = true;
        else if (!strcmp(argv[i], "--verbose")) verbose = true;
        else if (!strcmp(argv[i], "--restore")) { each_interface(restore_visit); return 0; }
        else {
            fprintf(stderr, "usage: %s [--paddles] [--verbose] | --restore\n"
                "  --paddles  back buttons act as face buttons (R5=A R4=B L5=X L4=Y)\n"
                "  --restore  hand back a controller left unusable by a crash\n", argv[0]);
            return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }

    char path[PATH_MAX];
    const char *run = getenv("XDG_RUNTIME_DIR");
    snprintf(path, sizeof path, "%s/steamless-xpad.lock", run ? run : "/tmp");
    int lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
        fprintf(stderr, "steamless-xpad is already running\n");
        return 1;
    }
    if (access("/dev/uinput", R_OK | W_OK) < 0) {
        fprintf(stderr, "no access to /dev/uinput: %s\n", strerror(errno));
        return 1;
    }

    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    int64_t scan_at = 0;
    while (!stop) {
        int64_t now = now_ms();
        if (now >= scan_at) {
            each_interface(scan_visit);
            scan_at = now_ms() + SCAN_MS;
        }
        struct pollfd p[MAX_LINKS * 2];
        struct link *owner[MAX_LINKS * 2];
        int n = 0, timeout = SCAN_MS / 4;
        for (int i = 0; i < MAX_LINKS; i++) {
            struct link *l = links[i];
            if (!l) continue;
            if (l->dead) { link_close(l); links[i] = NULL; continue; }
            p[n] = (struct pollfd){.fd = l->fd, .events = POLLOUT}; /* usbfs: a URB completed */
            owner[n++] = l;
            if (!l->connected) continue;
            now = now_ms();
            if (now >= l->lizard_at) { lizard_off(l); l->lizard_at = now + LIZARD_MS; }
            service_rumble(l, now);
            for (int j = 0; j < MAX_FX; j++)
                if (l->fx[j].playing) timeout = 10;
            if (l->strong | l->weak) timeout = 10;
            p[n] = (struct pollfd){.fd = l->pad, .events = POLLIN};
            owner[n++] = l;
        }
        if (poll(p, n, timeout) <= 0) continue;
        for (int i = 0; i < n; i++) {
            struct link *l = owner[i];
            if (!p[i].revents) continue;
            if (p[i].fd == l->fd) {
                errno = 0;
                reap(l);
                if (p[i].revents & (POLLERR | POLLHUP)) l->dead = true;
            } else if (p[i].fd == l->pad) {
                pad_events(l);
            }
        }
    }
    for (int i = 0; i < MAX_LINKS; i++)
        if (links[i]) link_close(links[i]);
    say("stopped; the controller is back to normal");
    return 0;
}
