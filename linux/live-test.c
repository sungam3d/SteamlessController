/* Finds the virtual Xbox pad as a game would, rumbles it briefly and reports its input. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 3, fd = -1; char p[64], name[80] = "";
    for (int i = 0; i < 64 && fd < 0; i++) {
        struct input_id id; snprintf(p, sizeof p, "/dev/input/event%d", i);
        int f = open(p, O_RDWR | O_NONBLOCK); if (f < 0) continue;
        if (!ioctl(f, EVIOCGID, &id) && id.vendor == 0x045e && id.product == 0x028e) fd = f; else close(f);
    }
    if (fd < 0) { puts("no virtual Xbox pad found"); return 1; }
    ioctl(fd, EVIOCGNAME(sizeof name), name); printf("found %s: %s\n", p, name);
    for (int a = 0; a < 6; a++) { struct input_absinfo i; if (!ioctl(fd, EVIOCGABS(a), &i)) printf("axis %d value %d range %d..%d\n", a, i.value, i.minimum, i.maximum); }
    struct ff_effect e = {.type = FF_RUMBLE, .id = -1, .replay = {250, 0}, .u.rumble = {0x6000, 0x6000}};
    if (ioctl(fd, EVIOCSFF, &e) < 0) perror("rumble upload"); else {
        struct input_event play = {.type = EV_FF, .code = e.id, .value = 1};
        printf("rumble %s\n", write(fd, &play, sizeof play) == sizeof play ? "played" : "FAILED");
    }
    int keys = 0, axes = 0; struct pollfd q = {fd, POLLIN, 0};
    for (int t = 0; t < secs * 20; t++) {
        poll(&q, 1, 50); struct input_event v;
        while (read(fd, &v, sizeof v) == sizeof v) { if (v.type == EV_KEY) { keys++; printf("button 0x%x %s\n", v.code, v.value ? "down" : "up"); } else if (v.type == EV_ABS) axes++; }
    }
    if (e.id >= 0) printf("effect erase: %d\n", ioctl(fd, EVIOCRMFF, e.id));
    printf("%d button events, %d axis events\n", keys, axes); return 0;
}
