/* Unit tests for report conversion, event output and rumble timing. No hardware needed. */
#define main program_main
#include "steamless-xpad.c"
#undef main
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static void put(uint8_t *r, int off, int v) { r[off] = v & 0xff; r[off + 1] = (v >> 8) & 0xff; }
static int only_key(uint32_t bits) {
    uint8_t r[REPORT_MAX] = {0x42}; struct state s; int hit = -1;
    for (int i = 0; i < 4; i++) r[2 + i] = bits >> (8 * i);
    convert(r, &s);
    for (size_t i = 0; i < N_KEYS; i++) if (s.key[i]) { if (hit >= 0) return -2; hit = KEYS[i].code; }
    return hit;
}
int main(void) {
    /* byte/bit positions as documented by SteamlessController */
    struct { int byte, bit, code; } t[] = {{2,0,BTN_A},{2,1,BTN_B},{2,2,BTN_X},{2,3,BTN_Y},{2,5,BTN_THUMBR},
        {2,6,BTN_START},{3,1,BTN_TR},{3,6,BTN_SELECT},{3,7,BTN_THUMBL},{4,0,BTN_MODE},{4,3,BTN_TL}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) CHECK(only_key(1u << ((t[i].byte - 2) * 8 + t[i].bit)) == t[i].code);
    CHECK(sizeof t / sizeof *t == N_KEYS);
    CHECK(only_key(B_R5) == -1); paddles = true;
    CHECK(only_key(B_R5) == BTN_A && only_key(B_R4) == BTN_B && only_key(B_L5) == BTN_X && only_key(B_L4) == BTN_Y);
    paddles = false;
    /* touch, grip and quick-access bits must not press anything */
    CHECK(only_key(1u << 4 | 0xf0u << 16 | 0xffu << 24) == -1);

    uint8_t r[REPORT_MAX] = {0x42}; struct state s, z = {0};
    put(r, 6, 32767); put(r, 8, 16384); put(r, 10, -32768); put(r, 12, 32767); put(r, 14, 1234); put(r, 16, -32768);
    r[3] = 0x20 | 0x08; /* up + right */
    convert(r, &s);
    CHECK(s.axis[0] == -32768 && s.axis[1] == -32767 && s.axis[2] == 255 && s.axis[3] == 1234);
    CHECK(s.axis[4] == 32767 && s.axis[5] == 127 && s.axis[6] == 1 && s.axis[7] == -1);
    for (int v = -32768; v <= 32767; v++) {
        put(r, 6, v); put(r, 12, v); convert(r, &s);
        if (s.axis[2] < 0 || s.axis[2] > 255 || s.axis[1] < -32768 || s.axis[1] > 32767) { CHECK(!"range"); break; }
    }
    struct input_event ev[N_KEYS + N_AXES + 1];
    CHECK(diff(&s, &s, ev) == 0);
    struct state a = z; a.key[0] = 1;
    CHECK(diff(&z, &a, ev) == 2 && ev[0].code == BTN_A && ev[0].value == 1 && ev[1].type == EV_SYN);
    struct state all; for (size_t i = 0; i < N_KEYS; i++) all.key[i] = 1; for (size_t i = 0; i < N_AXES; i++) all.axis[i] = 1;
    CHECK(diff(&z, &all, ev) == (int)(N_KEYS + N_AXES + 1));

    struct effect fx[MAX_FX] = {0}; uint16_t st, w;
    mix(fx, 0, &st, &w); CHECK(st == 0 && w == 0);
    fx[0] = (struct effect){.strong = 40000, .weak = 100, .length = 100, .delay = 50, .count = 2, .playing = true, .started = 1000};
    mix(fx, 1049, &st, &w); CHECK(st == 0);
    mix(fx, 1050, &st, &w); CHECK(st == 40000 && w == 100);
    mix(fx, 1160, &st, &w); CHECK(st == 0);
    mix(fx, 1299, &st, &w); CHECK(st == 40000);
    fx[1] = (struct effect){.strong = 40000, .playing = true, .started = 0, .count = 1};
    mix(fx, 1299, &st, &w); CHECK(st == 65535);
    mix(fx, 1300, &st, &w); CHECK(st == 40000 && !fx[0].playing && fx[1].playing);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
