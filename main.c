/*
 * PSPSurf - Audiosurf-подобная игра для PSP (PSPSDK, C)
 * Треки: ms0:/MUSIC (mp3, подпапки тоже сканируются)
 * Управление: D-pad / стик = двигать корабль, START = пауза, X = выбрать, O = назад
 */
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspgum.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <psppower.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <math.h>
#include <malloc.h>
#include <psputils.h>

PSP_MODULE_INFO("PSPSurf", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define BUF_W 512
#define SCR_W 480
#define SCR_H 272
#define FRAME_SIZE (BUF_W * SCR_H * 4)

/* ---------- настройки геймплея ---------- */
#define WIN        1024     /* окно анализа в сэмплах */
#define SPEED      14.0f    /* юниты/сек */
#define LW         1.8f     /* ширина полосы */
#define NLANES     3
#define LC         ((NLANES - 1) * 0.5f) /* центр в индексах полос */
#define VIS        5.0f     /* сколько секунд трассы видно вперёд */
#define HILL       6.0f     /* высота горок */
#define SHIP_SPD   8.0f     /* полос/сек */
#define PREROLL    2.5      /* секунд перед стартом музыки */
#define SYNC_OFFSET 0.0     /* подкрути, если блоки не попадают в бит (сек) */
#define GC 3
#define GR 8

/* u8/u32 берутся из psptypes.h */
typedef struct { u32 c; float x, y, z; } V;
typedef struct { float x, y, z; } P;
typedef struct { float t; float r; u8 col, lane, gray, done, bonus; } Blk;

#define RGB(r,g,b) (0xff000000u | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
static const u32 PAL[5] = {
    RGB(255, 50, 60), RGB(255, 170, 30), RGB(80, 230, 80), RGB(50, 200, 255), RGB(190, 80, 255)
};
#define GRAY RGB(130, 130, 130)
#define GOLD RGB(255, 215, 60)

/* ---------- колбэк выхода ---------- */
static int exit_cb(int a, int b, void *c) { sceKernelExitGame(); return 0; }
static int cb_thread(SceSize a, void *p) {
    int id = sceKernelCreateCallback("exit", exit_cb, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}
static void setup_cb(void) {
    int t = sceKernelCreateThread("cb", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
}

/* ---------- GU ---------- */
static unsigned int __attribute__((aligned(16))) list[262144];
static int draw_off = 0;
static int fade_a = 0;

static void gu_setup(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
    sceGuDispBuffer(SCR_W, SCR_H, (void *)FRAME_SIZE, BUF_W);
    sceGuDepthBuffer((void *)(FRAME_SIZE * 2), BUF_W);
    sceGuOffset(2048 - SCR_W / 2, 2048 - SCR_H / 2);
    sceGuViewport(2048, 2048, SCR_W, SCR_H);
    sceGuDepthRange(65535, 0);
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuShadeModel(GU_SMOOTH);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static void frame_begin(void) {
    sceGuStart(GU_DIRECT, list);
    sceGuClearColor(0xff200c0c);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
}
static void rect(float x0, float y0, float x1, float y1, u32 c);
static void text_flush(void);
static void frame_gu_end(void) {
    sceGuFinish();
    sceGuSync(0, 0);
    pspDebugScreenSetOffset(draw_off);
}
static void frame_swap(void) {
    text_flush();
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
    draw_off = draw_off ? 0 : FRAME_SIZE;
}

static void rect(float x0, float y0, float x1, float y1, u32 c) {
    V *v = (V *)sceGuGetMemory(2 * sizeof(V));
    v[0] = (V){c, x0, y0, 0};
    v[1] = (V){c, x1, y1, 0};
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
}
static void bg(u32 top, u32 bot) {
    V *v = (V *)sceGuGetMemory(4 * sizeof(V));
    v[0] = (V){top, 0, 0, 0};
    v[1] = (V){top, SCR_W, 0, 0};
    v[2] = (V){bot, 0, SCR_H, 0};
    v[3] = (V){bot, SCR_W, SCR_H, 0};
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_TRIANGLE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 4, 0, v);
}

/* ---------- скруглённые панели ---------- */
#define RSEG 6
#define F2D (GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)
static void rr_path(float x0, float y0, float x1, float y1, float r, float *px, float *py) {
    float cxs[4] = {x0 + r, x1 - r, x1 - r, x0 + r}, cys[4] = {y0 + r, y0 + r, y1 - r, y1 - r};
    float a0[4] = {3.14159f, 4.71239f, 0.0f, 1.5708f};
    int n = 0;
    for (int k = 0; k < 4; k++)
        for (int j = 0; j <= RSEG; j++) {
            float a = a0[k] + j * 1.5708f / RSEG;
            px[n] = cxs[k] + r * cosf(a);
            py[n] = cys[k] + r * sinf(a);
            n++;
        }
}
static void rrect(float x0, float y0, float x1, float y1, float r, u32 c) {
    float m = (x1 - x0) * 0.5f;
    if (r > m) r = m;
    m = (y1 - y0) * 0.5f;
    if (r > m) r = m;
    if (r < 0) r = 0;
    const int N = 4 * (RSEG + 1);
    float px[4 * (RSEG + 1)], py[4 * (RSEG + 1)];
    rr_path(x0, y0, x1, y1, r, px, py);
    V *v = (V *)sceGuGetMemory((N + 2) * sizeof(V));
    v[0] = (V){c, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, 0};
    for (int i = 0; i < N; i++) v[1 + i] = (V){c, px[i], py[i], 0};
    v[N + 1] = v[1];
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_TRIANGLE_FAN, F2D, N + 2, 0, v);
}
static void rring(float x0, float y0, float x1, float y1, float r, float w, u32 c) {
    float m = (x1 - x0) * 0.5f;
    if (r > m) r = m;
    m = (y1 - y0) * 0.5f;
    if (r > m) r = m;
    if (r < w) r = w;
    const int N = 4 * (RSEG + 1);
    float ox[4 * (RSEG + 1)], oy[4 * (RSEG + 1)], ix[4 * (RSEG + 1)], iy[4 * (RSEG + 1)];
    rr_path(x0, y0, x1, y1, r, ox, oy);
    rr_path(x0 + w, y0 + w, x1 - w, y1 - w, r - w, ix, iy);
    V *v = (V *)sceGuGetMemory((N + 1) * 2 * sizeof(V));
    for (int i = 0; i <= N; i++) {
        int k = i % N;
        v[2 * i] = (V){c, ox[k], oy[k], 0};
        v[2 * i + 1] = (V){c, ix[k], iy[k], 0};
    }
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_TRIANGLE_STRIP, F2D, (N + 1) * 2, 0, v);
}

/* ---------- гладкий векторный шрифт: штрихи -> антиалиасный атлас ---------- */
#define FA_W 256
#define FA_H 512
#define CELL_W 32
#define CELL_H 48
#define FSC 2.9f
static unsigned int *fatlas;
static float g_lb[64], g_adv[64];
/* символы 32..95; строчные буквы рисуются как уменьшенные заглавные */
static const char *GLYPH[64] = {
    "",                                                                           /* space */
    "4,0 4,8 / 4,11.4 4,11.9",                                                    /* ! */
    "2.5,0 2.5,3.5 / 5.5,0 5.5,3.5",                                              /* " */
    "2.5,1 1.5,11 / 6.5,1 5.5,11 / 0.5,4.2 7.5,4.2 / 0,7.8 7,7.8",                /* # */
    "7.5,2.5 6,1 4,0.8 2,1 0.8,2.8 1.2,4.8 4,6 6.8,7.2 7.6,9.2 6.2,11 4,11.4 2,11 0.5,9.5 / 4,-0.5 4,12.5", /* $ */
    "0.5,0.5 2.5,0.5 2.5,3.2 0.5,3.2 0.5,0.5 / 5.5,8.8 7.5,8.8 7.5,11.5 5.5,11.5 5.5,8.8 / 7.5,0.5 0.5,11.5", /* % */
    "7.5,12 2.2,5.8 1.5,3.5 2.5,1.2 4.5,0.8 6,2 5.8,4.2 1.8,8 1,10 2.2,11.8 4.5,12 6.5,10.5 7.8,7.5",         /* & */
    "4,0 4,3.5",                                                                  /* ' */
    "5.5,0 3.5,2 2.5,5 2.5,7 3.5,10 5.5,12",                                      /* ( */
    "2.5,0 4.5,2 5.5,5 5.5,7 4.5,10 2.5,12",                                      /* ) */
    "4,3 4,9 / 1.2,4.5 6.8,7.5 / 6.8,4.5 1.2,7.5",                                /* * */
    "1,6.5 7,6.5 / 4,3.5 4,9.5",                                                  /* + */
    "4.3,11 3.6,13.5",                                                            /* , */
    "1.2,6.5 6.8,6.5",                                                            /* - */
    "4,11.5 4,11.9",                                                              /* . */
    "0.5,12 7.5,0",                                                               /* / */
    "2.5,0 5.5,0 7,2 7.5,4 7.5,8 7,10 5.5,12 2.5,12 1,10 0.5,8 0.5,4 1,2 2.5,0",  /* 0 */
    "1.5,3 4.5,0 4.5,12 / 1.5,12 7.5,12",                                         /* 1 */
    "0.5,3 1.5,1 3.5,0 5,0 7,1 7.5,3 7,5 0.5,12 8,12",                            /* 2 */
    "0.5,1.5 3,0 5,0 7,1 7.5,3 6.5,5 4,6 6.5,7 7.5,9 7,11 5,12 3,12 0.5,10.5",    /* 3 */
    "6,12 6,0 0,8.5 8,8.5",                                                       /* 4 */
    "7.5,0 1,0 0.5,5.5 3,5 5,5 7,6 7.8,8 7.5,10.5 5.5,12 3,12 0.5,10.5",          /* 5 */
    "7,1.5 5,0 3,0 1,1.5 0,4 0,8 1,10.5 3,12 5,12 7,10.5 8,8.5 7.5,6.5 5.5,5.5 3.5,5.5 1.5,6.5 0,8", /* 6 */
    "0,0 8,0 3.5,12",                                                             /* 7 */
    "4,6 2,5.5 0.7,4 0.7,2 2,0.5 4,0 6,0.5 7.3,2 7.3,4 6,5.5 4,6 1.5,6.7 0.2,8.5 0.2,10 1.5,11.5 4,12 6.5,11.5 7.8,10 7.8,8.5 6.5,6.7 4,6", /* 8 */
    "1,10.5 3,12 5,12 7,10.5 8,8 8,4 7,1.5 5,0 3,0 1,1.5 0,3.5 0.5,5.5 2.5,6.5 4.5,6.5 6.5,5.5 8,4",        /* 9 */
    "4,3.5 4,3.9 / 4,10.5 4,10.9",                                                /* : */
    "4,3.5 4,3.9 / 4.3,10 3.6,12.5",                                              /* ; */
    "7,1.5 1.2,6.5 7,11.5",                                                       /* < */
    "1,4.5 7,4.5 / 1,8.5 7,8.5",                                                  /* = */
    "1,1.5 6.8,6.5 1,11.5",                                                       /* > */
    "0.5,2.5 1.5,0.8 4,0 6,0.8 7.5,2.5 7,5 4,7 4,8.5 / 4,11.5 4,11.9",            /* ? */
    "7.5,10 6,11.5 3.5,11.8 1.5,10.5 0.5,7.5 0.8,4 2.5,1.5 4.5,0.5 6.5,1.2 7.8,3.5 7.8,8 6.5,8.8 5.5,7.5 5.8,4.5 4.5,3.5 3.2,4.2 2.8,6.5 3.5,8.2 5,8.2", /* @ */
    "0,12 4,0 8,12 / 1.7,7.5 6.3,7.5",                                            /* A */
    "0,12 0,0 5,0 7,1.5 7,4.5 5,6 0,6 / 5,6 7.5,7.5 7.5,10.5 5.5,12 0,12",        /* B */
    "8,3 6.5,1 4.5,0 3,0 1,1.5 0,4 0,8 1,10.5 3,12 4.5,12 6.5,11 8,9",            /* C */
    "0,0 0,12 4,12 6.5,10.5 8,8 8,4 6.5,1.5 4,0 0,0",                             /* D */
    "8,0 0,0 0,12 8,12 / 0,6 6,6",                                                /* E */
    "8,0 0,0 0,12 / 0,6 6,6",                                                     /* F */
    "8,3 6.5,1 4.5,0 3,0 1,1.5 0,4 0,8 1,10.5 3,12 4.5,12 6.5,11 8,9 8,7 4.5,7",  /* G */
    "0,0 0,12 / 8,0 8,12 / 0,6 8,6",                                              /* H */
    "2,0 6,0 / 4,0 4,12 / 2,12 6,12",                                             /* I */
    "6,0 6,9 5,11 3.5,12 2,12 0.5,11 0,9",                                        /* J */
    "0,0 0,12 / 8,0 0,7 / 3,5 8,12",                                              /* K */
    "0,0 0,12 8,12",                                                              /* L */
    "0,12 0,0 4,7 8,0 8,12",                                                      /* M */
    "0,12 0,0 8,12 8,0",                                                          /* N */
    "2.5,0 5.5,0 7.5,2 8,4 8,8 7.5,10 5.5,12 2.5,12 0.5,10 0,8 0,4 0.5,2 2.5,0",  /* O */
    "0,12 0,0 5,0 7.5,1.5 8,3.5 7.5,5.5 5,7 0,7",                                 /* P */
    "2.5,0 5.5,0 7.5,2 8,4 8,8 7.5,10 5.5,12 2.5,12 0.5,10 0,8 0,4 0.5,2 2.5,0 / 5,9 8.5,12.5", /* Q */
    "0,12 0,0 5,0 7.5,1.5 8,3.5 7.5,5.5 5,7 0,7 / 3.5,7 8,12",                    /* R */
    "8,2.5 6.5,0.8 4,0 2,0.8 0.5,2.5 0.5,4.5 2,6 6,6.5 7.5,8 7.5,10 6,11.5 4,12 1.5,11.2 0,9.5", /* S */
    "0,0 8,0 / 4,0 4,12",                                                         /* T */
    "0,0 0,8 1,10.5 3,12 5,12 7,10.5 8,8 8,0",                                    /* U */
    "0,0 4,12 8,0",                                                               /* V */
    "0,0 2,12 4,5 6,12 8,0",                                                      /* W */
    "0,0 8,12 / 8,0 0,12",                                                        /* X */
    "0,0 4,6 8,0 / 4,6 4,12",                                                     /* Y */
    "0,0 8,0 0,12 8,12",                                                          /* Z */
    "5,0 2,0 2,12 5,12",                                                          /* [ */
    "0.5,0 7.5,12",                                                               /* \ */
    "3,0 6,0 6,12 3,12",                                                          /* ] */
    "1,5 4,0 7,5",                                                                /* ^ */
    "0,13 8,13",                                                                  /* _ */
};

static float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    float t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float qx = ax + t * dx - px, qy = ay + t * dy - py;
    return sqrtf(qx * qx + qy * qy);
}
static int parse_glyph(const char *p, float *seg, int maxseg, float *minx, float *maxx) {
    int n = 0, have = 0;
    float px = 0, py = 0;
    *minx = 99; *maxx = -99;
    while (*p) {
        if (*p == '/') { have = 0; p++; continue; }
        if (*p == ' ') { p++; continue; }
        char *e;
        float x = strtof(p, &e);
        if (e == p) break;
        p = e;
        if (*p == ',') p++;
        float y = strtof(p, &e);
        p = e;
        if (x < *minx) *minx = x;
        if (x > *maxx) *maxx = x;
        if (have && n < maxseg) {
            seg[4 * n] = px; seg[4 * n + 1] = py; seg[4 * n + 2] = x; seg[4 * n + 3] = y;
            n++;
        }
        px = x; py = y; have = 1;
    }
    return n;
}
static void font_init(void) {
    fatlas = (unsigned int *)memalign(16, FA_W * FA_H * 4);
    if (!fatlas) return;
    memset(fatlas, 0, FA_W * FA_H * 4);
    const float hw = 0.9f;
    for (int gi = 0; gi < 64; gi++) {
        float seg[4 * 40], minx, maxx;
        int n = parse_glyph(GLYPH[gi], seg, 40, &minx, &maxx);
        if (n == 0) { minx = 0; maxx = 0; }
        g_lb[gi] = n ? minx : 0;
        g_adv[gi] = n ? (maxx - minx) + 3.0f : 4.5f;
        if (!n) continue;
        int bx = (gi % 8) * CELL_W, by = (gi / 8) * CELL_H;
        for (int cy = 0; cy < CELL_H; cy++)
            for (int cx = 0; cx < CELL_W; cx++) {
                float ux = (cx + 0.5f) / FSC - 1.5f, uy = (cy + 0.5f) / FSC - 2.0f;
                float d = 1e9f;
                for (int k = 0; k < n; k++) {
                    float dd = seg_dist(ux, uy, seg[4 * k], seg[4 * k + 1], seg[4 * k + 2], seg[4 * k + 3]);
                    if (dd < d) d = dd;
                }
                float cov = (hw - d) * FSC + 0.5f;
                if (cov <= 0) continue;
                if (cov > 1) cov = 1;
                fatlas[(by + cy) * FA_W + bx + cx] = ((unsigned)(cov * 255) << 24) | 0x00ffffffu;
            }
    }
    sceKernelDcacheWritebackAll();
}

typedef struct { float x, y, cap; u32 c; int al; char s[96]; } TQ;
typedef struct { float u, v; u32 c; float x, y, z; } VT;
static TQ tq[320];
static int tq_n;
static float t_scale = 1.0f;

static float tw_measure(const char *s, float cap) {
    float k = cap / 12.0f, w = 0;
    for (; *s; s++) {
        int c = (unsigned char)*s;
        float kk = k;
        if (c >= 'a' && c <= 'z') { c -= 32; kk = k * 0.8f; }
        if (c < 32 || c > 95) c = '?';
        w += g_adv[c - 32] * kk;
    }
    return w;
}
static void txt_push(float x, float y, float cap, u32 c, int al, const char *s) {
    if (tq_n >= 320) return;
    TQ *q = &tq[tq_n++];
    q->x = x; q->y = y; q->cap = cap; q->c = c; q->al = al;
    strncpy(q->s, s, 95);
    q->s[95] = 0;
}
static void txtp(float x, float y, float cap, u32 col, const char *fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    txt_push(x, y, cap, col, 0, b);
}
static void txtpc(float cx, float y, float cap, u32 col, const char *fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    txt_push(cx, y, cap, col, 1, b);
}
/* старый интерфейс по сетке 8x8 (колонка, строка) */
static void txt(int x, int y, u32 col, const char *fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    txt_push(x * 8.0f, y * 8.0f, 7.8f * t_scale, col, 0, b);
}
static void txtc(int cxc, int row, u32 col, const char *fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    txt_push(cxc * 8.0f, row * 8.0f, 7.8f * t_scale, col, 1, b);
}

static void text_flush(void) {
    sceGuStart(GU_DIRECT, list);
    if (tq_n && fatlas) {
        int ng = 0;
        for (int i = 0; i < tq_n; i++)
            for (const char *p = tq[i].s; *p; p++) if (*p != ' ') ng++;
        VT *v = (VT *)sceGuGetMemory((ng * 4 + 2) * sizeof(VT)), *w = v;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < tq_n; i++) {
                TQ *q = &tq[i];
                float k = q->cap / 12.0f, x = q->x;
                if (q->al) x -= tw_measure(q->s, q->cap) * 0.5f;
                float base = q->y + 12 * k;
                u32 col = pass == 0 ? 0xa0000000u : q->c;
                float ox = pass == 0 ? 1.0f : 0.0f;
                for (const char *p = q->s; *p; p++) {
                    int c = (unsigned char)*p;
                    float kk = k;
                    if (c >= 'a' && c <= 'z') { c -= 32; kk = k * 0.8f; }
                    if (c < 32 || c > 95) c = '?';
                    int gi = c - 32;
                    if (c != ' ') {
                        float x0 = x + (-1.5f - g_lb[gi]) * kk, y0 = base + (-2.0f - 12.0f) * kk;
                        float x1 = x0 + (CELL_W / FSC) * kk, y1 = y0 + (CELL_H / FSC) * kk;
                        float u0 = (gi % 8) * (float)CELL_W / FA_W, v0 = (gi / 8) * (float)CELL_H / FA_H;
                        float u1 = u0 + (float)CELL_W / FA_W, v1 = v0 + (float)CELL_H / FA_H;
                        w[0] = (VT){u0, v0, col, x0 + ox, y0 + ox, 0};
                        w[1] = (VT){u1, v1, col, x1 + ox, y1 + ox, 0};
                        w += 2;
                    }
                    x += g_adv[gi] * kk;
                }
            }
        sceGuEnable(GU_TEXTURE_2D);
        sceGuTexMode(GU_PSM_8888, 0, 0, 0);
        sceGuTexImage(0, FA_W, FA_H, FA_W, fatlas);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuDisable(GU_DEPTH_TEST);
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, (int)(w - v), 0, v);
        sceGuDisable(GU_TEXTURE_2D);
    }
    tq_n = 0;
    if (fade_a > 0) {
        rect(0, 0, SCR_W, SCR_H, (u32)fade_a << 24);
        fade_a -= 14;
        if (fade_a < 0) fade_a = 0;
    }
    sceGuFinish();
    sceGuSync(0, 0);
}


/* ---------- ввод ---------- */
static SceCtrlData pad;
static unsigned prevb = 0, pressed = 0;
static void read_pad(void) {
    sceCtrlPeekBufferPositive(&pad, 1);
    pressed = pad.Buttons & ~prevb;
    prevb = pad.Buttons;
}

/* ---------- MP3 ---------- */
static SceUID mp3fd = -1;
static int mp3h = -1, mp3rate = 44100, mp3ch = 2, mp3size = 0;
static unsigned char mp3buf[16 * 1024] __attribute__((aligned(64)));
static unsigned char pcmbuf[36864] __attribute__((aligned(64)));

static unsigned char *cmem;
static int csize;
static char cpath[256];
static int mp3_pos;
static int open_err, dbg_n, mp3_init_err, mp3_end;
static const char *prog_label = "ANALYZING TRACK...";
static unsigned prog_t0;
static void draw_progress(const char *title, int pct);
static void ascii_fold(const char *src, char *dst, int cap);
static int cancel_req(void) {
    SceCtrlData p;
    sceCtrlPeekBufferPositive(&p, 1);
    return (p.Buttons & PSP_CTRL_CIRCLE) != 0;
}

/* ---- WAV (16-bit PCM) ---- */
static int wav_mode, wav_left;
static int rd_le16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static int rd_le32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }
static int wav_parse(SceUID fd, int fsize, int *rate, int *ch, int *dstart, int *dsize) {
    unsigned char h[16];
    sceIoLseek32(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 12) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return -1;
    int pos = 12, fmt_ok = 0;
    for (int guard = 0; guard < 64; guard++) {
        sceIoLseek32(fd, pos, PSP_SEEK_SET);
        if (sceIoRead(fd, h, 8) != 8) return -1;
        int sz = rd_le32(h + 4);
        if (sz < 0) return -1;
        if (!memcmp(h, "fmt ", 4)) {
            unsigned char f[16];
            if (sz < 16 || sceIoRead(fd, f, 16) != 16) return -1;
            if (rd_le16(f) != 1 || rd_le16(f + 14) != 16) return -2;
            *ch = rd_le16(f + 2);
            *rate = rd_le32(f + 4);
            fmt_ok = 1;
        } else if (!memcmp(h, "data", 4)) {
            if (!fmt_ok) return -1;
            *dstart = pos + 8;
            *dsize = sz;
            if (*dsize <= 0 || *dstart + *dsize > fsize) *dsize = fsize - *dstart;
            return 0;
        }
        pos += 8 + sz + (sz & 1);
        if (pos >= fsize) return -1;
    }
    return -1;
}
static int is_wav(const char *p) {
    int n = (int)strlen(p);
    return n > 4 && strcasecmp(p + n - 4, ".wav") == 0;
}
static int wav_open(void) {
    static const int okr[9] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    int rate = 0, ch = 0, ds = 0, dz = 0, good = 0;
    if (wav_parse(mp3fd, mp3size, &rate, &ch, &ds, &dz) < 0 || ch < 1 || ch > 2) {
        sceIoClose(mp3fd); mp3fd = -1;
        return -4;
    }
    for (int i = 0; i < 9; i++) if (okr[i] == rate) good = 1;
    if (!good) { sceIoClose(mp3fd); mp3fd = -1; return -5; }
    sceIoLseek32(mp3fd, ds, PSP_SEEK_SET);
    wav_mode = 1; wav_left = dz; mp3rate = rate; mp3ch = ch; mp3h = -1; mp3_pos = 0;
    return 0;
}

/* ищем первый настоящий MP3-фрейм после тега (защита от мусора/паддинга) */
static int find_first_frame(const unsigned char *d, int size, int start) {
    static const int br1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int br2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const int sr1[3] = {44100, 48000, 32000};
    int lim = start + 65536;
    if (lim > size - 8) lim = size - 8;
    for (int i = start; i < lim; i++) {
        if (d[i] != 0xff || (d[i + 1] & 0xe0) != 0xe0) continue;
        int ver = (d[i + 1] >> 3) & 3, lay = (d[i + 1] >> 1) & 3, bri = d[i + 2] >> 4, sri = (d[i + 2] >> 2) & 3;
        int pad = (d[i + 2] >> 1) & 1;
        if (ver == 1 || lay != 1 || bri == 0 || bri == 15 || sri == 3) continue;
        int mpeg1 = (ver == 3);
        int br = mpeg1 ? br1[bri] : br2[bri];
        int sr = sr1[sri] >> (ver == 2 ? 1 : (ver == 0 ? 2 : 0));
        int fl = (mpeg1 ? 144000 : 72000) * br / sr + pad;
        if (fl < 24) continue;
        if (i + fl + 2 <= size && d[i + fl] == 0xff && (d[i + fl + 1] & 0xe0) == 0xe0) return i;
    }
    return start;
}

static int mp3_fill(void) {
    unsigned char *dst;
    SceInt32 towrite, srcpos;
    if (sceMp3GetInfoToAddStreamData(mp3h, &dst, &towrite, &srcpos) < 0) return -1;
    int r;
    if (cmem) {
        r = csize - srcpos;
        if (r > towrite) r = towrite;
        if (r < 0) r = 0;
        memcpy(dst, cmem + srcpos, r);
    } else {
        sceIoLseek32(mp3fd, srcpos, PSP_SEEK_SET);
        r = sceIoRead(mp3fd, dst, towrite);
        if (r < 0) return -1;
    }
    mp3_pos = srcpos + r;
    sceMp3NotifyAddStreamData(mp3h, r);
    return r;
}

static int mp3_open(const char *path) {
    mp3fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (mp3fd < 0) return -1;
    mp3size = sceIoLseek32(mp3fd, 0, PSP_SEEK_END);
    sceIoLseek32(mp3fd, 0, PSP_SEEK_SET);
    mp3_end = mp3size;
    wav_mode = 0;
    if (is_wav(path)) return wav_open();
    /* весь файл в память: никаких задержек карты памяти при игре */
    if (!(cmem && csize == mp3size && strcmp(cpath, path) == 0)) {
        free(cmem);
        cmem = (mp3size <= 48 * 1024 * 1024) ? (unsigned char *)malloc(mp3size) : NULL;
        if (cmem) {
            int got = 0, rc = 0;
            char base[64];
            const char *bs = strrchr(path, '/');
            ascii_fold(bs ? bs + 1 : path, base, sizeof base);
            prog_label = "READING FILE...";
            prog_t0 = sceKernelGetSystemTimeLow();
            while (got < mp3size) {
                int want = mp3size - got > 262144 ? 262144 : mp3size - got;
                int r = sceIoRead(mp3fd, cmem + got, want);
                if (r <= 0) break;
                got += r;
                if ((++rc & 3) == 0) {
                    if (cancel_req()) {
                        free(cmem); cmem = NULL;
                        sceIoClose(mp3fd); mp3fd = -1;
                        prog_label = "ANALYZING TRACK...";
                        return -9;
                    }
                    draw_progress(base, (int)((long long)got * 100 / mp3size));
                }
            }
            prog_label = "ANALYZING TRACK...";
            if (got != mp3size) { free(cmem); cmem = NULL; }
            else { csize = mp3size; strncpy(cpath, path, 255); cpath[255] = 0; }
        }
        sceIoLseek32(mp3fd, 0, PSP_SEEK_SET);
    }
    unsigned char h[10];
    int start = 0, have = 0;
    if (cmem && mp3size >= 10) { memcpy(h, cmem, 10); have = 1; }
    else have = (sceIoRead(mp3fd, h, 10) == 10);
    if (have && h[0] == 'I' && h[1] == 'D' && h[2] == '3')
        start = 10 + (((h[6] & 0x7f) << 21) | ((h[7] & 0x7f) << 14) | ((h[8] & 0x7f) << 7) | (h[9] & 0x7f));
    if (start >= mp3size) start = 0;
    if (cmem) start = find_first_frame(cmem, mp3size, start);
    /* ID3v1-хвост в конце файла сбивает декодер: отрезаем его */
    if (cmem && mp3size > 128 && !memcmp(cmem + mp3size - 128, "TAG", 3)) mp3_end = mp3size - 128;

    SceMp3InitArg a;
    memset(&a, 0, sizeof a);
    a.mp3StreamStart = start;
    a.mp3StreamEnd = mp3_end;
    a.mp3Buf = mp3buf;
    a.mp3BufSize = sizeof mp3buf;
    a.pcmBuf = pcmbuf;
    a.pcmBufSize = sizeof pcmbuf;
    mp3h = sceMp3ReserveMp3Handle(&a);
    if (mp3h < 0) { sceIoClose(mp3fd); mp3fd = -1; return -2; }
    mp3_fill();
    int ir = sceMp3Init(mp3h);
    if (ir < 0) {
        mp3_init_err = ir;
        sceMp3ReleaseMp3Handle(mp3h); mp3h = -1;
        sceIoClose(mp3fd); mp3fd = -1;
        return -3;
    }
    sceMp3SetLoopNum(mp3h, 0); /* без зацикливания потока */
    mp3rate = sceMp3GetSamplingRate(mp3h);
    mp3ch = sceMp3GetMp3ChannelNum(mp3h);
    if (mp3ch < 1) mp3ch = 2;
    if (cmem) { sceIoClose(mp3fd); mp3fd = -1; }
    return 0;
}
static void mp3_close(void) {
    if (mp3h >= 0) sceMp3ReleaseMp3Handle(mp3h);
    if (mp3fd >= 0) sceIoClose(mp3fd);
    mp3h = -1; mp3fd = -1;
    wav_mode = 0;
}
/* возвращает число сэмпл-фреймов, 0 = конец */
static int mp3_decode(short **out) {
    if (wav_mode) {
        static short wb[1152 * 2];
        int bytes = 1152 * 2 * mp3ch;
        if (bytes > wav_left) bytes = wav_left;
        if (bytes <= 0) return 0;
        int r = sceIoRead(mp3fd, wb, bytes);
        if (r <= 0) return 0;
        wav_left -= r;
        mp3_pos += r;
        *out = wb;
        return r / (2 * mp3ch);
    }
    if (sceMp3CheckStreamDataNeeded(mp3h) > 0) mp3_fill();
    int bytes = sceMp3Decode(mp3h, out);
    if (bytes <= 0) return 0;
    return bytes / (2 * mp3ch);
}

/* ---------- теги, транслит, длительность ---------- */
static const char *CYU[32] = {"A", "B", "V", "G", "D", "E", "Zh", "Z", "I", "Y", "K", "L", "M", "N", "O", "P",
                              "R", "S", "T", "U", "F", "Kh", "Ts", "Ch", "Sh", "Sch", "", "Y", "", "E", "Yu", "Ya"};
static const char *CYL[32] = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p",
                              "r", "s", "t", "u", "f", "kh", "ts", "ch", "sh", "sch", "", "y", "", "e", "yu", "ya"};
static void put_cp(char *dst, int *o, int cap, unsigned cp) {
    const char *r = NULL;
    if (cp >= 0x410 && cp <= 0x42f) r = CYU[cp - 0x410];
    else if (cp >= 0x430 && cp <= 0x44f) r = CYL[cp - 0x430];
    else if (cp == 0x401) r = "Yo";
    else if (cp == 0x451) r = "yo";
    if (r) { while (*r && *o < cap - 1) dst[(*o)++] = *r++; }
    else if (*o < cap - 1) dst[(*o)++] = (cp >= 32 && cp < 127) ? (char)cp : '?';
}
static void ascii_fold(const char *src, char *dst, int cap) {
    int o = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && o < cap - 4) {
        unsigned cp;
        if (*p < 0x80) cp = *p++;
        else if ((*p & 0xe0) == 0xc0 && p[1]) { cp = ((p[0] & 0x1f) << 6) | (p[1] & 0x3f); p += 2; }
        else if ((*p & 0xf0) == 0xe0 && p[1] && p[2]) { cp = ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f); p += 3; }
        else { cp = '?'; p++; while (*p && (*p & 0xc0) == 0x80) p++; }
        put_cp(dst, &o, cap, cp);
    }
    dst[o] = 0;
}
static void id3_text(const unsigned char *d, int n, char *out, int cap) {
    int o = 0;
    out[0] = 0;
    if (n < 2) return;
    int enc = d[0];
    const unsigned char *p = d + 1;
    n--;
    if (enc == 0) { /* latin1, чаще всего на деле cp1251 */
        for (int i = 0; i < n && p[i] && o < cap - 4; i++) {
            unsigned b = p[i];
            unsigned cp = b == 0xA8 ? 0x401 : (b == 0xB8 ? 0x451 : (b >= 0xC0 ? 0x410 + (b - 0xC0) : b));
            put_cp(out, &o, cap, cp);
        }
    } else if (enc == 1 || enc == 2) {
        int le = 1, i = 0;
        if (enc == 1 && n >= 2) {
            if (p[0] == 0xFE && p[1] == 0xFF) { le = 0; i = 2; }
            else if (p[0] == 0xFF && p[1] == 0xFE) { le = 1; i = 2; }
        } else if (enc == 2) le = 0;
        for (; i + 1 < n && o < cap - 4; i += 2) {
            unsigned cp = le ? (p[i] | (p[i + 1] << 8)) : ((p[i] << 8) | p[i + 1]);
            if (!cp) break;
            put_cp(out, &o, cap, cp);
        }
    } else {
        char tmp[256];
        int m = n > 255 ? 255 : n;
        memcpy(tmp, p, m);
        tmp[m] = 0;
        ascii_fold(tmp, out, cap);
        return;
    }
    out[o] = 0;
}
static void read_tags(const char *path, char *title, int tcap, char *artist, int acap) {
    title[0] = artist[0] = 0;
    if (is_wav(path)) return;
    SceUID f = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (f < 0) return;
    unsigned char h[10];
    if (sceIoRead(f, h, 10) == 10 && !memcmp(h, "ID3", 3) && (h[3] == 3 || h[3] == 4)) {
        int tagend = 10 + (((h[6] & 0x7f) << 21) | ((h[7] & 0x7f) << 14) | ((h[8] & 0x7f) << 7) | (h[9] & 0x7f));
        int pos = 10;
        while (pos + 10 < tagend) {
            unsigned char fh[10];
            sceIoLseek32(f, pos, PSP_SEEK_SET);
            if (sceIoRead(f, fh, 10) != 10 || fh[0] == 0) break;
            int sz = (h[3] == 4) ? (((fh[4] & 0x7f) << 21) | ((fh[5] & 0x7f) << 14) | ((fh[6] & 0x7f) << 7) | (fh[7] & 0x7f))
                                 : ((fh[4] << 24) | (fh[5] << 16) | (fh[6] << 8) | fh[7]);
            if (sz <= 0 || pos + 10 + sz > tagend) break;
            int is_t = !memcmp(fh, "TIT2", 4), is_a = !memcmp(fh, "TPE1", 4);
            if (is_t || is_a) {
                unsigned char buf[256];
                int n = sz > 255 ? 255 : sz;
                if (sceIoRead(f, buf, n) == n) id3_text(buf, n, is_t ? title : artist, is_t ? tcap : acap);
            }
            pos += 10 + sz;
            if (title[0] && artist[0]) break;
        }
    }
    sceIoClose(f);
}
/* длительность в секундах без полного открытия (или -1) */
static int track_duration(const char *path) {
    SceUID f = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (f < 0) return -1;
    int size = sceIoLseek32(f, 0, PSP_SEEK_END), dur = -1;
    if (is_wav(path)) {
        int rate = 0, ch = 0, ds = 0, dz = 0;
        if (wav_parse(f, size, &rate, &ch, &ds, &dz) == 0 && rate > 0 && ch > 0) dur = dz / (rate * ch * 2);
        sceIoClose(f);
        return dur;
    }
    static unsigned char b[2048];
    sceIoLseek32(f, 0, PSP_SEEK_SET);
    int r = sceIoRead(f, b, 10), start = 0;
    if (r == 10 && b[0] == 'I' && b[1] == 'D' && b[2] == '3')
        start = 10 + (((b[6] & 0x7f) << 21) | ((b[7] & 0x7f) << 14) | ((b[8] & 0x7f) << 7) | (b[9] & 0x7f));
    sceIoLseek32(f, start, PSP_SEEK_SET);
    r = sceIoRead(f, b, sizeof b);
    static const int br1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int br2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const int sr1[3] = {44100, 48000, 32000};
    for (int i = 0; i + 12 < r; i++) {
        if (b[i] != 0xff || (b[i + 1] & 0xe0) != 0xe0) continue;
        int ver = (b[i + 1] >> 3) & 3, lay = (b[i + 1] >> 1) & 3, bri = b[i + 2] >> 4, sri = (b[i + 2] >> 2) & 3;
        if (ver == 1 || lay != 1 || bri == 0 || bri == 15 || sri == 3) continue;
        int mpeg1 = (ver == 3);
        int br = mpeg1 ? br1[bri] : br2[bri];
        int sr = sr1[sri] >> (ver == 2 ? 1 : (ver == 0 ? 2 : 0));
        int mono = ((b[i + 3] >> 6) == 3);
        int spf = mpeg1 ? 1152 : 576;
        int off = i + 4 + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
        if (off + 12 <= r && (!memcmp(b + off, "Xing", 4) || !memcmp(b + off, "Info", 4)) && (b[off + 7] & 1)) {
            unsigned frames = ((unsigned)b[off + 8] << 24) | (b[off + 9] << 16) | (b[off + 10] << 8) | b[off + 11];
            dur = (int)((double)frames * spf / sr);
        } else if (br > 0) dur = (int)((double)(size - start) * 8 / (br * 1000.0));
        break;
    }
    sceIoClose(f);
    return dur;
}

/* ---------- данные трека ---------- */
static float *envA, *intA, *envN;
static int nwin, arate;
static Blk *blk;
static int nblk;
static double duration;
#define MAXDROPS 16
static float drops[MAXDROPS];
static int ndrops;
static int diff = 1; /* 0 easy, 1 normal, 2 hard */
static const char *DN[3] = {"EASY", "NORMAL", "HARD"};
static int mode = 0;     /* 0 classic, 1 zen, 2 solo */
static int ship_sel = 0; /* 0 vector, 1 needle, 2 manta */
static int sync_ms = 0;  /* подстройка синхронизации, мс */
static const char *MN[3] = {"CLASSIC", "ZEN", "SOLO"};
static const char *SN[3] = {"VECTOR", "NEEDLE", "MANTA"};
static const float SHIP_SPDM[3] = {1.0f, 1.25f, 0.85f};
static const float SHIP_HIT[3] = {0.65f, 0.5f, 0.8f};
#define SSPD (SHIP_SPD * SHIP_SPDM[ship_sel])
static float *bandA;
static float *hillA;      /* 8 полос эквалайзера на окно */
static int theme;         /* фон конкретной песни */
static float theme_h, curve_ph1, curve_ph2;
static int song_bpm, song_int;
static int volume = 100, opt_bg = 1, opt_flash = 1;

static unsigned rs;
static unsigned rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 16; }

static float idx_f(const float *a, double t) {
    double p = t * arate / WIN;
    if (p < 0) p = 0;
    if (p > nwin - 1.001) p = nwin - 1.001;
    int i = (int)p;
    float f = (float)(p - i);
    return a[i] * (1 - f) + a[i + 1] * f;
}
static float hgt(double t) {
    /* длинные плавные холмы: период ~28 с и ~63 с + очень сглаженная громкость */
    return -HILL * idx_f(hillA, t) + 6.5f * sinf((float)t * 0.22f + curve_ph2) + 2.5f * sinf((float)t * 0.10f + curve_ph1);
}
static float band_f(int b, double t) {
    double p = t * arate / WIN;
    if (p < 0) p = 0;
    if (p > nwin - 1.001) p = nwin - 1.001;
    int i = (int)p;
    float f = (float)(p - i);
    return bandA[i * 8 + b] * (1 - f) + bandA[(i + 1) * 8 + b] * f;
}

static void draw_progress(const char *title, int pct) {
    frame_begin();
    bg(0xff3a1a0a, 0xff601830);
    rect(100, 150, 100 + 280 * pct / 100.0f, 162, RGB(80, 230, 80));
    frame_gu_end();
    txt((60 - (int)strlen(prog_label)) / 2, 10, 0xff00ffff, "%s", prog_label);
    txt(5, 13, 0xffffffff, "%.50s", title);
    txt(27, 20, 0xffffffff, "%d%%", pct);
    txt(24, 23, 0xffc0c0c0, "%d s elapsed", (int)((sceKernelGetSystemTimeLow() - prog_t0) / 1000000));
    txt(23, 26, 0xff80ff80, "[O] cancel");
    frame_swap();
}

static int cmpf(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static int pick(const float *f, const float *fl, const float *fh, float ml, float mh, float mult, double dur, int mgap) {
    /* локальное среднее через префиксные суммы */
    static float *ps = NULL;
    free(ps);
    ps = (float *)malloc((nwin + 1) * sizeof(float));
    ps[0] = 0;
    for (int i = 0; i < nwin; i++) ps[i + 1] = ps[i] + f[i];
    nblk = 0;
    int last = -100;
    for (int i = 2; i < nwin - 2; i++) {
        int a = i - 20 < 0 ? 0 : i - 20, b = i + 21 > nwin ? nwin : i + 21;
        float lm = (ps[b] - ps[a]) / (b - a);
        if (f[i] > mult * lm + 0.3f && f[i] >= f[i - 1] && f[i] > f[i + 1] && i - last >= mgap) {
            Blk *k = &blk[nblk++];
            memset(k, 0, sizeof *k);
            k->t = (float)i * WIN / arate;
            float hn = fh[i] / (mh + 1e-9f), ln = fl[i] / (ml + 1e-9f);
            k->r = hn / (hn + ln + 1e-6f);
            last = i;
        }
    }
    return nblk;
}

#define ANA_MAGIC 0x31415341u
static char cache_dir[256] = "ms0:/PSP/GAME/PSPSurf/cache";
static void ana_key(const char *path, char *out) {
    unsigned h = 5381;
    for (const char *c = path; *c; c++) h = h * 33 + (unsigned char)*c;
    unsigned size = 0;
    SceUID f = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (f >= 0) { size = (unsigned)sceIoLseek32(f, 0, PSP_SEEK_END); sceIoClose(f); }
    snprintf(out, 24, "%08x%08x", h, size);
}
static int ana_load(const char *key, float **pe, float **pl, float **ph, float **pb, int *pn, int *prate) {
    char p[300];
    snprintf(p, sizeof p, "%s/%s.psa", cache_dir, key);
    SceUID f = sceIoOpen(p, PSP_O_RDONLY, 0777);
    if (f < 0) return 0;
    unsigned hd[4];
    if (sceIoRead(f, hd, 16) != 16 || hd[0] != ANA_MAGIC) { sceIoClose(f); return 0; }
    int n = (int)hd[1], rate = (int)hd[2];
    if (n < 128 || n > 400000 || rate < 8000) { sceIoClose(f); return 0; }
    float *e = malloc(n * 4), *l = malloc(n * 4), *h = malloc(n * 4), *b = malloc(n * 8 * 4);
    int ok = e && l && h && b;
    if (ok) ok = sceIoRead(f, e, n * 4) == n * 4 && sceIoRead(f, l, n * 4) == n * 4 &&
                 sceIoRead(f, h, n * 4) == n * 4 && sceIoRead(f, b, n * 32) == n * 32;
    sceIoClose(f);
    if (!ok) { free(e); free(l); free(h); free(b); return 0; }
    *pe = e; *pl = l; *ph = h; *pb = b; *pn = n; *prate = rate;
    return 1;
}
static void ana_save(const char *key, const float *e, const float *l, const float *h, const float *b, int n, int rate) {
    char p[300];
    sceIoMkdir(cache_dir, 0777);
    snprintf(p, sizeof p, "%s/%s.psa", cache_dir, key);
    SceUID f = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f < 0) return;
    unsigned hd[4] = {ANA_MAGIC, (unsigned)n, (unsigned)rate, 0};
    sceIoWrite(f, hd, 16);
    sceIoWrite(f, e, n * 4);
    sceIoWrite(f, l, n * 4);
    sceIoWrite(f, h, n * 4);
    sceIoWrite(f, b, n * 32);
    sceIoClose(f);
}

static int load_track(const char *path, const char *title) {
    char ckey[24];
    float *ce = NULL, *cl = NULL, *chh = NULL, *cbn = NULL;
    int cn = 0, crate = 0, cancelled = 0;
    prog_t0 = sceKernelGetSystemTimeLow();
    prog_label = "ANALYZING TRACK...";
    ana_key(path, ckey);
    int cached = ana_load(ckey, &ce, &cl, &chh, &cbn, &cn, &crate);
    if (!cached) {
        int orr = mp3_open(path);
        if (orr < 0) { open_err = orr; return orr == -9 ? -9 : -1; }
    }
    int cap = 8192, n = 0;
    float *e = malloc(cap * 4), *l = malloc(cap * 4), *h = malloc(cap * 4);
    double aE = 0, aL = 0, aH = 0;
    int cnt = 0, lastpct = -1, calls = 0, maxpos = 0, tail = 0;
    float lp = 0, prev = 0;
    arate = cached ? crate : mp3rate;
    float *bn = malloc(cap * 8 * 4);
    float bk[7], blp[7] = {0}, bacc[8] = {0}, dsum = 0;
    {
        static const float fcs[7] = {50, 110, 230, 450, 900, 1800, 3600};
        for (int b = 0; b < 7; b++) bk[b] = 1.0f - expf(-6.2832f * fcs[b] / (arate / 4.0f));
    }
    draw_progress(title, 0);
    for (; !cached;) {
        short *p;
        int fr = mp3_decode(&p);
        if (fr <= 0) break;
        /* поток зациклился или декодер крутится после конца файла: выходим */
        if (mp3_pos > maxpos) maxpos = mp3_pos;
        if (maxpos - mp3_pos > mp3size / 4) break;
        if (mp3_pos >= mp3_end && ++tail > 600) break;
        for (int i = 0; i < fr; i++) {
            float m = (mp3ch == 2) ? (p[2 * i] + p[2 * i + 1]) * (0.5f / 32768.f) : p[i] / 32768.f;
            lp += 0.02f * (m - lp);
            float d = m - prev;
            prev = m;
            aE += m * m; aL += lp * lp; aH += d * d;
            dsum += m;
            if ((i & 3) == 3) {
                float x = dsum * 0.25f, pl = 0;
                dsum = 0;
                for (int b = 0; b < 7; b++) {
                    blp[b] += bk[b] * (x - blp[b]);
                    float bd = blp[b] - pl;
                    bacc[b] += bd * bd;
                    pl = blp[b];
                }
                float bd = x - pl;
                bacc[7] += bd * bd;
            }
            if (++cnt == WIN) {
                if (n >= cap) {
                    cap *= 2;
                    e = realloc(e, cap * 4); l = realloc(l, cap * 4); h = realloc(h, cap * 4);
                    bn = realloc(bn, cap * 8 * 4);
                }
                e[n] = sqrtf(aE / WIN); l[n] = sqrtf(aL / WIN); h[n] = sqrtf(aH / WIN);
                for (int b = 0; b < 8; b++) { bn[n * 8 + b] = sqrtf(bacc[b] / (WIN / 4)); bacc[b] = 0; }
                n++; cnt = 0; aE = aL = aH = 0;
            }
        }
        if ((++calls & 31) == 0 && mp3size > 0) {
            int pct = (int)((long long)mp3_pos * 100 / mp3size);
            if (pct > 99) pct = 99;
            if (pct >= lastpct + 2) { lastpct = pct; draw_progress(title, pct); }
            if (cancel_req()) { cancelled = 1; break; }
        }
    }
    if (cached) {
        free(e); free(l); free(h); free(bn);
        e = ce; l = cl; h = chh; bn = cbn; n = cn;
    } else {
        mp3_close();
        if (cancelled) { free(e); free(l); free(h); free(bn); return -9; }
        if (n >= 128) {
            prog_label = "SAVING CACHE...";
            draw_progress(title, 100);
            ana_save(ckey, e, l, h, bn, n, arate);
        }
    }
    dbg_n = n;
    prog_label = "BUILDING LEVEL...";
    draw_progress(title, 100);
    if (n < 128) { free(e); free(l); free(h); free(bn); return -2; }
    nwin = n;
    duration = (double)n * WIN / arate;

    /* интенсивность (для горок/цвета) и огибающая (для пульса) */
    free(envA); free(intA); free(envN);
    envA = e;
    intA = malloc((n + 2) * 4);
    envN = malloc((n + 2) * 4);
    float mn = 1e9f, mx = 0, avg = 0;
    for (int i = 0; i < n; i++) avg += e[i];
    avg /= n;
    for (int i = 0; i < n; i++) {
        int a = i - 40 < 0 ? 0 : i - 40, b = i + 41 > n ? n : i + 41;
        float s = 0;
        for (int k = a; k < b; k += 4) s += e[k];
        s /= ((b - a) + 3) / 4;
        intA[i] = s;
        if (s < mn) mn = s;
        if (s > mx) mx = s;
        envN[i] = e[i] / (avg * 2.2f + 1e-9f);
        if (envN[i] > 1) envN[i] = 1;
    }
    for (int i = 0; i < n; i++) intA[i] = (intA[i] - mn) / (mx - mn + 1e-9f);
    intA[n] = intA[n - 1]; envN[n] = envN[n - 1];
    intA[n + 1] = intA[n]; envN[n + 1] = envN[n];

    /* сильно сглаженная громкость для холмов (окно ~9 с) */
    free(hillA);
    hillA = (float *)malloc((n + 2) * sizeof(float));
    {
        float *ps = (float *)malloc((n + 1) * sizeof(float));
        ps[0] = 0;
        for (int i = 0; i < n; i++) ps[i + 1] = ps[i] + intA[i];
        for (int i = 0; i < n; i++) {
            int a = i - 200 < 0 ? 0 : i - 200, b = i + 201 > n ? n : i + 201;
            hillA[i] = (ps[b] - ps[a]) / (b - a);
        }
        hillA[n] = hillA[n + 1] = hillA[n - 1];
        free(ps);
    }

    /* полосы эквалайзера для фона */
    free(bandA);
    bandA = (float *)realloc(bn, (n + 2) * 8 * sizeof(float));
    {
        float bavg[8] = {0};
        for (int i = 0; i < n; i++) for (int b = 0; b < 8; b++) bavg[b] += bandA[i * 8 + b];
        for (int b = 0; b < 8; b++) bavg[b] /= n;
        for (int i = 0; i < n; i++)
            for (int b = 0; b < 8; b++) {
                float v = bandA[i * 8 + b] / (bavg[b] * 2.2f + 1e-9f);
                bandA[i * 8 + b] = v > 1 ? 1 : v;
            }
        for (int b = 0; b < 8; b++) { bandA[n * 8 + b] = bandA[(n - 1) * 8 + b]; bandA[(n + 1) * 8 + b] = bandA[(n - 1) * 8 + b]; }
    }

    /* поиск дропов: резкий скачок громкости после более тихого участка */
    ndrops = 0;
    {
        float *ps = malloc((n + 1) * 4);
        ps[0] = 0;
        for (int i = 0; i < n; i++) ps[i + 1] = ps[i] + e[i];
        const int pre = 86, post = 43, w8 = 8;
        float lastd = -100;
        for (int i = pre; i < n - post - w8 && ndrops < MAXDROPS; i++) {
            float before = (ps[i] - ps[i - pre]) / pre, after = (ps[i + post] - ps[i]) / post;
            if (after > before * 1.6f + 1e-4f && after > avg * 1.1f && (float)i * WIN / arate - lastd > 10.0f) {
                int bj = i;
                float bv = -1;
                for (int j = i; j < i + post && j > w8 && j + w8 < n; j++) {
                    float d = (ps[j + w8] - ps[j]) - (ps[j] - ps[j - w8]);
                    if (d > bv) { bv = d; bj = j; }
                }
                drops[ndrops] = (float)bj * WIN / arate;
                lastd = drops[ndrops++];
            }
        }
        free(ps);
    }

    /* onset-функция по низким и высоким частотам */
    float *fl = calloc(n, 4), *fh = calloc(n, 4), *f = calloc(n, 4);
    float ml = 0, mh = 0;
    for (int i = 1; i < n; i++) {
        fl[i] = l[i] > l[i - 1] ? l[i] - l[i - 1] : 0;
        fh[i] = h[i] > h[i - 1] ? h[i] - h[i - 1] : 0;
        ml += fl[i]; mh += fh[i];
    }
    ml /= n; mh /= n;
    for (int i = 0; i < n; i++) f[i] = 0.6f * fl[i] / (ml + 1e-9f) + 0.4f * fh[i] / (mh + 1e-9f);

    free(blk);
    blk = malloc((n / 5 + 4) * sizeof(Blk));
    static const float dens[3] = {0.9f, 1.3f, 1.9f};
    static const float mult0[3] = {1.7f, 1.3f, 1.0f};
    static const int gaps[3] = {12, 8, 6};
    float mult = mult0[diff];
    for (;;) {
        int c = pick(f, fl, fh, ml, mh, mult, duration, gaps[diff]);
        if (c >= duration * dens[diff] || mult < 0.45f) break;
        mult -= 0.15f;
    }
    /* BPM: автокорреляция onset-функции */
    {
        double dt = (double)WIN / arate;
        int lmin = (int)(60.0 / (180.0 * dt)), lmax = (int)(60.0 / (70.0 * dt)) + 1;
        static double sc[260];
        if (lmin < 2) lmin = 2;
        if (lmax > 250) lmax = 250;
        double bestv = -1, bl = 0;
        for (int lag = lmin; lag <= lmax && lag < n / 2; lag++) {
            double a = 0;
            for (int i = 0; i + lag < n; i++) a += f[i] * f[i + lag];
            a /= (n - lag);
            sc[lag] = a;
            if (a > bestv) { bestv = a; bl = lag; }
        }
        double lagf = bl;
        int L = (int)bl;
        if (L > lmin && L < lmax) {
            double y0 = sc[L - 1], y1 = sc[L], y2 = sc[L + 1], den = y0 - 2 * y1 + y2;
            if (den != 0) lagf = L + 0.5 * (y0 - y2) / den;
        }
        song_bpm = lagf > 0 ? (int)(60.0 / (lagf * dt) + 0.5) : 0;
    }
    free(l); free(h); free(fl); free(fh); free(f);
    if (nblk < 8) return -3;
    {
        double ai = 0;
        for (int i = 0; i < nwin; i++) ai += intA[i];
        ai /= nwin;
        double rr2 = nblk / duration / 4.0;
        if (rr2 > 1) rr2 = 1;
        song_int = (int)(100 * (0.5 * ai + 0.5 * rr2));
    }

    /* цвета по квантилям (равномерно по 5 цветам) */
    float *sr = malloc(nblk * 4);
    for (int i = 0; i < nblk; i++) sr[i] = blk[i].r;
    qsort(sr, nblk, 4, cmpf);
    float q[4];
    for (int k = 0; k < 4; k++) q[k] = sr[(k + 1) * nblk / 5];
    free(sr);

    rs = (unsigned)n * 2654435761u;
    int lane = NLANES / 2;
    float lastt = 0;
    for (int i = 0; i < nblk; i++) {
        Blk *k = &blk[i];
        int c = 0;
        for (int j = 0; j < 4; j++) if (k->r > q[j]) c = j + 1;
        k->col = c;
        float I = idx_f(intA, k->t);
        if (k->t > 4.0f && I > 0.45f && (int)(rnd() % 100) < (int)((I - 0.4f) * 60)) k->gray = 1;
        if (mode != 0) k->gray = 0;
        if (mode == 2) k->col = 0;
        if (!k->gray && mode != 2 && i % 23 == 11) k->bonus = 1;
        float dt = k->t - lastt;
        int ms = (int)(dt * 6.0f);
        if (ms < 1) ms = 1;
        if (ms > 4) ms = 4;
        lane += (int)(rnd() % (2 * ms + 1)) - ms;
        if (lane < 0) lane = 0;
        if (lane > NLANES - 1) lane = NLANES - 1;
        k->lane = lane;
        lastt = k->t;
    }
    /* изгибы трассы и фон для этой песни */
    curve_ph1 = (rnd() % 628) / 100.0f;
    curve_ph2 = (rnd() % 628) / 100.0f;
    {
        unsigned hs = 5381;
        for (const char *c = title; *c; c++) hs = hs * 33 + (unsigned char)*c;
        theme = (int)(hs % 6);
        theme_h = (float)((hs >> 8) % 628) / 100.0f;
    }
    return 0;
}

/* ---------- аудио: поток-декодер + поток-вывод через кольцевой буфер ---------- */
#define RING 131072 /* фреймов, ~3 сек */
#define OUTN 2048   /* размер блока вывода (кратен 64) */
static short *ring;
static volatile unsigned r_w, r_r;
static volatile int a_quit, a_paused, a_done, d_done;
static volatile unsigned a_samples, a_stamp;
static volatile int a_first;
static SceUID a_thid = -1, d_thid = -1;

static int decoder_thread(SceSize args, void *argp) {
    while (!a_quit) {
        if (RING - (r_w - r_r) < 1152 + 64) { sceKernelDelayThread(4000); continue; }
        short *p;
        int fr = mp3_decode(&p);
        if (fr <= 0) break;
        unsigned w = r_w;
        for (int i = 0; i < fr; i++) {
            unsigned ix = ((w + i) & (RING - 1)) * 2;
            if (mp3ch == 2) { ring[ix] = p[2 * i]; ring[ix + 1] = p[2 * i + 1]; }
            else ring[ix] = ring[ix + 1] = p[i];
        }
        r_w = w + fr;
    }
    d_done = 1;
    return 0;
}

static volatile float live_band[8];
static void live_analyze(const short *o, int n) {
    static float lp[7], avg[8] = {0.02f, 0.02f, 0.02f, 0.02f, 0.02f, 0.02f, 0.02f, 0.02f};
    float k[7], acc[8] = {0}, dsum = 0;
    static const float fcs[7] = {50, 110, 230, 450, 900, 1800, 3600};
    int cnt = 0;
    for (int b = 0; b < 7; b++) k[b] = 1.0f - expf(-6.2832f * fcs[b] / (mp3rate / 4.0f));
    for (int i = 0; i < n; i++) {
        dsum += (o[2 * i] + o[2 * i + 1]) * (0.5f / 32768.f);
        if ((i & 3) == 3) {
            float x = dsum * 0.25f, pl = 0;
            dsum = 0;
            cnt++;
            for (int b = 0; b < 7; b++) {
                lp[b] += k[b] * (x - lp[b]);
                float d = lp[b] - pl;
                acc[b] += d * d;
                pl = lp[b];
            }
            float d = x - pl;
            acc[7] += d * d;
        }
    }
    if (!cnt) return;
    for (int b = 0; b < 8; b++) {
        float rms = sqrtf(acc[b] / cnt);
        avg[b] = avg[b] * 0.98f + rms * 0.02f;
        float v = rms / (avg[b] * 2.2f + 1e-6f);
        if (v > 1) v = 1;
        float cur = live_band[b];
        live_band[b] = v > cur ? v : cur * 0.85f;
    }
}

static int output_thread(SceSize args, void *argp) {
    static short out[OUTN * 2] __attribute__((aligned(64)));
    unsigned tot = 0;
    int ch = sceAudioSRCChReserve(OUTN, mp3rate, 2);
    if (ch < 0) { a_done = 1; return 0; }
    /* предбуферизация ~0.5 сек */
    while (!a_quit && !d_done && (r_w - r_r) < 22050) sceKernelDelayThread(2000);
    while (!a_quit) {
        if (a_paused) { sceKernelDelayThread(10000); continue; }
        unsigned avail = r_w - r_r;
        if (avail < OUTN) {
            if (d_done && avail == 0) break;
            if (!d_done) { sceKernelDelayThread(2000); continue; }
        }
        int n = avail < OUTN ? (int)avail : OUTN;
        unsigned rr = r_r;
        memset(out, 0, sizeof out);
        for (int i = 0; i < n; i++) {
            unsigned ix = ((rr + i) & (RING - 1)) * 2;
            out[2 * i] = ring[ix];
            out[2 * i + 1] = ring[ix + 1];
        }
        live_analyze(out, n);
        r_r = rr + n;
        unsigned before = tot;
        sceAudioSRCOutputBlocking(volume * PSP_AUDIO_VOLUME_MAX / 100, out);
        tot += n;
        a_samples = before; /* позиция начала только что запущенного блока */
        a_stamp = sceKernelGetSystemTimeLow();
        a_first = 1;
    }
    sceAudioSRCChRelease();
    a_done = 1;
    return 0;
}

static void audio_start(void) {
    if (!ring) ring = (short *)malloc(RING * 2 * sizeof(short));
    r_w = r_r = 0;
    d_done = 0; a_done = 0; a_quit = 0; a_samples = 0; a_first = 0; a_paused = 0;
    d_thid = sceKernelCreateThread("dec", decoder_thread, 0x14, 0x10000, PSP_THREAD_ATTR_USER, NULL);
    if (d_thid >= 0) sceKernelStartThread(d_thid, 0, NULL);
    a_thid = sceKernelCreateThread("aout", output_thread, 0x10, 0x10000, PSP_THREAD_ATTR_USER, NULL);
    if (a_thid >= 0) sceKernelStartThread(a_thid, 0, NULL);
}
static void audio_stop(void) {
    a_quit = 1;
    if (a_thid >= 0) { sceKernelWaitThreadEnd(a_thid, NULL); sceKernelDeleteThread(a_thid); a_thid = -1; }
    if (d_thid >= 0) { sceKernelWaitThreadEnd(d_thid, NULL); sceKernelDeleteThread(d_thid); d_thid = -1; }
    mp3_close();
}

static double audio_time(void) {
    double t = (double)a_samples / mp3rate;
    if (a_first && !a_paused) {
        double e = (double)(unsigned)(sceKernelGetSystemTimeLow() - a_stamp) / 1e6;
        if (e > 0.046) e = 0.046;
        t += e;
    }
    return t + sync_ms / 1000.0;
}

/* ---------- состояние игры ---------- */
static int score, combo, maxcombo, hits, grays, missed, colored_total;
static int grid[GC][GR], gh[GC];
static double flash_until, hit_until;
static u32 hit_col;

/* эффекты */
static double drop_start = -100, drop_end = -100;
static int next_drop;
static float shake;
#define OD_LEN 6.0
static double od_until = -100, perfect_until = -100;
static int perfects;
static double magnet_until = -100;
#define MAGNET_LEN 4.0
static float hist_t[128], hist_x[128];
static int hist_n;
static int pop_v[4];
static double pop_t[4];
static u32 pop_c[4];
static int pop_i;
static double glow_t[NLANES];
static u32 glow_c[NLANES];
typedef struct { float x, y, z, vx, vy, vz, life; u32 c; } Part;
static Part parts[64];
static void spawn(float x, float y, float z, u32 c, int n) {
    for (int i = 0; i < n; i++)
        for (int j = 0; j < 64; j++)
            if (parts[j].life <= 0) {
                Part *p = &parts[j];
                p->x = x; p->y = y; p->z = z;
                p->vx = ((int)(rnd() % 200) - 100) / 30.0f;
                p->vy = (rnd() % 100) / 20.0f + 1;
                p->vz = ((int)(rnd() % 100) - 60) / 20.0f;
                p->life = 0.5f + (rnd() % 50) / 100.0f;
                p->c = c;
                break;
            }
}
static void update_parts(float dt) {
    for (int i = 0; i < 64; i++) {
        Part *p = &parts[i];
        if (p->life <= 0) continue;
        p->life -= dt;
        p->x += p->vx * dt; p->y += p->vy * dt; p->z += (p->vz + SPEED) * dt;
        p->vy -= 7 * dt;
    }
}

/* рекорды */
static char hs_path[256] = "ms0:/PSP/GAME/PSPSurf/scores.bin";
typedef struct { u32 h; int score; } HS;
static u32 hash_name(const char *s) {
    u32 h = 5381;
    while (*s) h = h * 33 + (u8)*s++;
    return h ^ ((u32)diff * 0x9e3779b9u) ^ ((u32)mode * 0x85ebca6bu);
}
static int hs_get(u32 h) {
    SceUID f = sceIoOpen(hs_path, PSP_O_RDONLY, 0777);
    if (f < 0) return 0;
    HS e;
    int r = 0;
    while (sceIoRead(f, &e, sizeof e) == (int)sizeof e)
        if (e.h == h) { r = e.score; break; }
    sceIoClose(f);
    return r;
}
typedef struct { u32 h; int score, combo; unsigned char rank, acc, pad[2]; } TE;
#define TOPMAX 1024
static char top_path[256] = "ms0:/PSP/GAME/PSPSurf/top10.bin";
static TE top_all[TOPMAX];
static int top_n;
static void top_load(void) {
    top_n = 0;
    SceUID f = sceIoOpen(top_path, PSP_O_RDONLY, 0777);
    if (f < 0) return;
    while (top_n < TOPMAX && sceIoRead(f, &top_all[top_n], sizeof(TE)) == (int)sizeof(TE)) top_n++;
    sceIoClose(f);
}
/* записи для ключа h, по убыванию очков; возвращает число (до 10) */
static int top_get(u32 h, TE *out) {
    top_load();
    int n = 0;
    for (int i = 0; i < top_n && n < 10; i++) if (top_all[i].h == h) out[n++] = top_all[i];
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (out[j].score > out[i].score) { TE t = out[i]; out[i] = out[j]; out[j] = t; }
    return n;
}
/* добавляет результат, возвращает место (1..10) или 0, если не попал в топ */
static int top_add(u32 h, int score, int combo, char rk, int acc) {
    top_load();
    if (top_n >= TOPMAX) { memmove(&top_all[0], &top_all[1], (TOPMAX - 1) * sizeof(TE)); top_n--; }
    TE e;
    memset(&e, 0, sizeof e);
    e.h = h; e.score = score; e.combo = combo; e.rank = (unsigned char)rk; e.acc = (unsigned char)(acc > 100 ? 100 : acc);
    top_all[top_n++] = e;
    int cnt = 0;
    for (int i = 0; i < top_n; i++) if (top_all[i].h == h) cnt++;
    int dropped_self = 0;
    while (cnt > 10) {
        int lo = -1;
        for (int i = 0; i < top_n; i++)
            if (top_all[i].h == h && (lo < 0 || top_all[i].score < top_all[lo].score)) lo = i;
        if (lo == top_n - 1) dropped_self = 1;
        memmove(&top_all[lo], &top_all[lo + 1], (top_n - lo - 1) * sizeof(TE));
        top_n--;
        cnt--;
    }
    int place = 0;
    if (!dropped_self) {
        place = 1;
        for (int i = 0; i < top_n - 1; i++) if (top_all[i].h == h && top_all[i].score >= score) place++;
    }
    SceUID f = sceIoOpen(top_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f >= 0) { sceIoWrite(f, top_all, top_n * sizeof(TE)); sceIoClose(f); }
    return place;
}

static void hs_set(u32 h, int score) {
    static HS arr[512];
    int n = 0;
    SceUID f = sceIoOpen(hs_path, PSP_O_RDONLY, 0777);
    if (f >= 0) {
        while (n < 512 && sceIoRead(f, &arr[n], sizeof(HS)) == (int)sizeof(HS)) n++;
        sceIoClose(f);
    }
    int found = 0;
    for (int i = 0; i < n; i++) if (arr[i].h == h) { arr[i].score = score; found = 1; }
    if (!found && n < 512) { arr[n].h = h; arr[n].score = score; n++; }
    f = sceIoOpen(hs_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f >= 0) { sceIoWrite(f, arr, n * sizeof(HS)); sceIoClose(f); }
}

static int mult(void) { int m = 1 + combo / (mode == 2 ? 4 : 8); int cap = mode == 2 ? 12 : 8; return m > cap ? cap : m; }

static void resolve(void) {
    int chain = 1;
    for (;;) {
        int vis[GC][GR] = {{0}}, clr[GC][GR] = {{0}}, found = 0;
        for (int c = 0; c < GC; c++)
            for (int r = 0; r < gh[c]; r++) {
                if (vis[c][r]) continue;
                int st[GC * GR][2], sp = 0, cell[GC * GR][2], cn = 0, col = grid[c][r];
                st[sp][0] = c; st[sp][1] = r; sp++;
                vis[c][r] = 1;
                while (sp) {
                    sp--;
                    int cc = st[sp][0], rr = st[sp][1];
                    cell[cn][0] = cc; cell[cn][1] = rr; cn++;
                    static const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                    for (int d = 0; d < 4; d++) {
                        int nc = cc + dx[d], nr = rr + dy[d];
                        if (nc < 0 || nc >= GC || nr < 0 || nr >= gh[nc]) continue;
                        if (vis[nc][nr] || grid[nc][nr] != col) continue;
                        vis[nc][nr] = 1;
                        st[sp][0] = nc; st[sp][1] = nr; sp++;
                    }
                }
                if (cn >= 3) {
                    found = 1;
                    for (int i = 0; i < cn; i++) clr[cell[i][0]][cell[i][1]] = 1;
                    score += 150 * cn * mult() * chain;
                }
            }
        if (!found) break;
        for (int c = 0; c < GC; c++) {
            int nh = 0;
            for (int r = 0; r < gh[c]; r++) if (!clr[c][r]) grid[c][nh++] = grid[c][r];
            gh[c] = nh;
        }
        chain++;
    }
}
static void grid_add(int col, int color) {
    if (gh[col] >= GR) {
        memmove(&grid[col][0], &grid[col][1], (GR - 1) * sizeof(int));
        gh[col]--;
    }
    grid[col][gh[col]++] = color;
    resolve();
}

/* ---------- геометрия ---------- */
static u32 cl8(float v) { return v > 255.f ? 255u : (v < 0 ? 0u : (u32)v); }
static u32 shade(u32 c, float f) {
    return 0xff000000u | (cl8(((c >> 16) & 255) * f) << 16) | (cl8(((c >> 8) & 255) * f) << 8) | cl8((c & 255) * f);
}
static u32 rainbow(float h, float b) {
    return RGB((int)((128 + 127 * sinf(h)) * b), (int)((128 + 127 * sinf(h + 2.094f)) * b), (int)((128 + 127 * sinf(h + 4.188f)) * b));
}
static V *tri(V *v, u32 c, P a, P b, P d) {
    v[0] = (V){c, a.x, a.y, a.z};
    v[1] = (V){c, b.x, b.y, b.z};
    v[2] = (V){c, d.x, d.y, d.z};
    return v + 3;
}
static V *quadv(V *v, u32 c, P a, P b, P d, P e) {
    v = tri(v, c, a, b, d);
    return tri(v, c, a, d, e);
}
static V *cube(V *v, float cx, float by, float cz, float hw, float h, float hd, u32 c) {
    float x0 = cx - hw, x1 = cx + hw, y0 = by, y1 = by + h, z0 = cz - hd, z1 = cz + hd;
    v = quadv(v, c, (P){x0, y1, z0}, (P){x1, y1, z0}, (P){x1, y1, z1}, (P){x0, y1, z1});
    v = quadv(v, shade(c, .75f), (P){x0, y0, z1}, (P){x1, y0, z1}, (P){x1, y1, z1}, (P){x0, y1, z1});
    v = quadv(v, shade(c, .55f), (P){x0, y0, z0}, (P){x0, y0, z1}, (P){x0, y1, z1}, (P){x0, y1, z0});
    v = quadv(v, shade(c, .55f), (P){x1, y0, z1}, (P){x1, y0, z0}, (P){x1, y1, z0}, (P){x1, y1, z1});
    return v;
}
static u32 tcol(float I, float e) {
    float b = 0.45f + 0.55f * e;
    return RGB((int)((40 + 190 * I) * b), (int)((30 + 60 * (1 - I)) * b), (int)((200 - 150 * I) * b));
}

/* ---- стиль: неон на чёрном ---- */
static float g_shx, g_shy, g_bank, burst_t0 = -100, g_c0, g_s0, g_th;
static double g_now;
static u32 burst_col;
#define GMV(n) ((V *)sceGuGetMemory((n) * sizeof(V)))

typedef struct { float nz, bw, tz, ws, wz, fh, ex, th; } ShipDef;
static const ShipDef SHIPS[3] = {
    {-1.2f, 0.20f, 0.65f, 1.00f, 0.65f, 0.40f, 0.28f, 0.40f}, /* VECTOR */
    {-1.7f, 0.12f, 0.95f, 0.55f, 0.70f, 0.30f, 0.14f, 0.30f}, /* NEEDLE */
    {-0.9f, 0.30f, 0.55f, 1.30f, 0.45f, 0.28f, 0.45f, 0.30f}, /* MANTA  */
};

/* изгиб трассы: боковое смещение относительно текущего положения */
static float cx_raw(double t) {
    return 9.0f * (sinf((float)t * 0.21f + curve_ph1) + 0.5f * sinf((float)t * 0.37f + curve_ph2));
}
static float coff(double t) { return cx_raw(t) - g_c0 - g_s0 * (float)(t - g_now); }

static P sp(float x, float y, float z) {
    float c = cosf(g_bank), sn = sinf(g_bank);
    return (P){g_shx + x * c - y * sn, g_shy + x * sn + y * c, z};
}
static u32 alpha(u32 c, int a) {
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return ((u32)a << 24) | (c & 0x00ffffffu);
}
static u32 ramp(float I) { /* синий -> голубой -> зелёный -> жёлтый -> красный */
    static const int K[5][3] = {{40, 60, 255}, {40, 220, 255}, {60, 255, 90}, {255, 230, 40}, {255, 60, 40}};
    float p = I * 4;
    if (p < 0) p = 0;
    if (p > 3.999f) p = 3.999f;
    int i = (int)p;
    float f = p - i;
    return RGB((int)(K[i][0] * (1 - f) + K[i + 1][0] * f), (int)(K[i][1] * (1 - f) + K[i + 1][1] * f),
               (int)(K[i][2] * (1 - f) + K[i + 1][2] * f));
}
static V *triC(V *v, u32 c0, P a, u32 c1, P b, u32 c2, P d) {
    v[0] = (V){c0, a.x, a.y, a.z};
    v[1] = (V){c1, b.x, b.y, b.z};
    v[2] = (V){c2, d.x, d.y, d.z};
    return v + 3;
}
static V *line(V *v, u32 c, P a, P b) {
    v[0] = (V){c, a.x, a.y, a.z};
    v[1] = (V){c, b.x, b.y, b.z};
    return v + 2;
}
static V *vseg(V *v, u32 c, float xa, float xb, float w, float y0, float z0, float y1, float z1) {
    return quadv(v, c, (P){xa - w, y0, z0}, (P){xa + w, y0, z0}, (P){xb + w, y1, z1}, (P){xb - w, y1, z1});
}
static V *hseg(V *v, u32 c, float x0, float x1, float y, float z, float w) {
    return quadv(v, c, (P){x0, y, z - w}, (P){x1, y, z - w}, (P){x1, y, z + w}, (P){x0, y, z + w});
}
static void additive(int on) {
    if (on) { sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xffffffff); sceGuDepthMask(1); }
    else { sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0); sceGuDepthMask(0); }
}

static V *quadC(V *v, u32 c0, P p0, u32 c1, P p1, u32 c2, P p2, u32 c3, P p3) {
    v = triC(v, c0, p0, c1, p1, c2, p2);
    return triC(v, c0, p0, c2, p2, c3, p3);
}
/* "скруглённый" куб: фаски на рёбрах с плавным переходом света, 60 вершин */
static V *rbox(V *v, float cx, float by, float cz, float hw, float h, float hd, float b, u32 c) {
    float x0 = cx - hw, x1 = cx + hw, y0 = by, y1 = by + h, z0 = cz - hd, z1 = cz + hd;
    float xa = x0 + b, xb = x1 - b, yb = y1 - b, za = z0 + b, zb = z1 - b;
    u32 ct = shade(c, 1.15f), cf = shade(c, 0.75f), cs = shade(c, 0.5f);
    v = quadv(v, ct, (P){xa, y1, za}, (P){xb, y1, za}, (P){xb, y1, zb}, (P){xa, y1, zb});
    v = quadv(v, cf, (P){xa, y0, z1}, (P){xb, y0, z1}, (P){xb, yb, z1}, (P){xa, yb, z1});
    v = quadv(v, cs, (P){x0, y0, za}, (P){x0, y0, zb}, (P){x0, yb, zb}, (P){x0, yb, za});
    v = quadv(v, cs, (P){x1, y0, zb}, (P){x1, y0, za}, (P){x1, yb, za}, (P){x1, yb, zb});
    v = quadC(v, ct, (P){xa, y1, zb}, ct, (P){xb, y1, zb}, cf, (P){xb, yb, z1}, cf, (P){xa, yb, z1});
    v = quadC(v, ct, (P){xa, y1, za}, ct, (P){xa, y1, zb}, cs, (P){x0, yb, zb}, cs, (P){x0, yb, za});
    v = quadC(v, ct, (P){xb, y1, zb}, ct, (P){xb, y1, za}, cs, (P){x1, yb, za}, cs, (P){x1, yb, zb});
    v = quadC(v, cf, (P){xa, y0, z1}, cf, (P){xa, yb, z1}, cs, (P){x0, yb, zb}, cs, (P){x0, y0, zb});
    v = quadC(v, cf, (P){xb, yb, z1}, cf, (P){xb, y0, z1}, cs, (P){x1, y0, zb}, cs, (P){x1, yb, zb});
    v = triC(v, ct, (P){xa, y1, zb}, cf, (P){xa, yb, z1}, cs, (P){x0, yb, zb});
    v = triC(v, ct, (P){xb, y1, zb}, cs, (P){x1, yb, zb}, cf, (P){xb, yb, z1});
    return v;
}

static void draw_ship(int fl, u32 acc, double now) {
    const ShipDef *d = &SHIPS[ship_sel];
    u32 body = RGB(58, 64, 84);
    P N = sp(0, 0.12f, d->nz), L = sp(-d->bw, 0.12f, 0.3f), R = sp(d->bw, 0.12f, 0.3f), T = sp(0, d->th, 0.15f);
    P B = sp(0, -0.02f, 0.3f), TL = sp(0, 0.16f, d->tz);
    P WL = sp(-d->ws, 0.06f, d->wz), WR = sp(d->ws, 0.06f, d->wz);
    P WLf = sp(-d->bw, 0.1f, -0.1f), WRf = sp(d->bw, 0.1f, -0.1f);
    P WLb = sp(-d->bw, 0.1f, d->tz - 0.05f), WRb = sp(d->bw, 0.1f, d->tz - 0.05f);
    P FLt = sp(-d->ws, 0.06f + d->fh, d->wz + 0.07f), FLb = sp(-d->ws * 0.85f, 0.08f, d->wz + 0.07f);
    P FRt = sp(d->ws, 0.06f + d->fh, d->wz + 0.07f), FRb = sp(d->ws * 0.85f, 0.08f, d->wz + 0.07f);

    V *sv = GMV(36), *w = sv;
    w = tri(w, shade(body, 0.9f), N, L, T);
    w = tri(w, shade(body, 1.2f), N, T, R);
    w = tri(w, shade(body, 0.5f), N, B, L);
    w = tri(w, shade(body, 0.6f), N, R, B);
    w = tri(w, shade(body, 0.8f), T, L, TL);
    w = tri(w, shade(body, 1.0f), T, TL, R);
    w = tri(w, shade(body, 0.4f), L, B, TL);
    w = tri(w, shade(body, 0.5f), B, R, TL);
    w = tri(w, shade(body, 0.7f), WLf, WL, WLb);
    w = tri(w, shade(body, 0.9f), WRf, WR, WRb);
    w = tri(w, shade(acc, 0.8f), WL, FLt, FLb);
    w = tri(w, shade(acc, 0.8f), WR, FRt, FRb);
    sceGumDrawArray(GU_TRIANGLES, fl, 36, 0, sv);

    V *lv = GMV(24), *q = lv;
    u32 lc = shade(acc, 1.3f);
    q = line(q, lc, N, L); q = line(q, lc, N, R); q = line(q, lc, N, T);
    q = line(q, lc, L, WLf); q = line(q, lc, WLf, WL); q = line(q, lc, WL, WLb);
    q = line(q, lc, R, WRf); q = line(q, lc, WRf, WR); q = line(q, lc, WR, WRb);
    q = line(q, lc, T, TL); q = line(q, lc, WL, FLt); q = line(q, lc, WR, FRt);
    sceGumDrawArray(GU_LINES, fl, 24, 0, lv);

    additive(1);
    float len = 1.3f + 0.5f * sinf((float)now * 45);
    V *fv = GMV(12), *f = fv;
    u32 hot = shade(acc, 1.3f);
    for (int e = -1; e <= 1; e += 2) {
        float ex = e * d->ex, z0 = d->tz;
        P tip = sp(ex, 0.1f, z0 + len);
        f = triC(f, alpha(hot, 220), sp(ex - 0.09f, 0.1f, z0), alpha(hot, 220), sp(ex + 0.09f, 0.1f, z0), alpha(hot, 0), tip);
        f = triC(f, alpha(hot, 220), sp(ex, 0.0f, z0), alpha(hot, 220), sp(ex, 0.2f, z0), alpha(hot, 0), tip);
    }
    sceGumDrawArray(GU_TRIANGLES, fl, 12, 0, fv);
    additive(0);
}

static void draw_burst(int fl, double now) {
    double k = (now - burst_t0) / 0.45;
    if (k < 0 || k > 1) return;
    float sz = 1.0f + 2.5f * (float)k;
    int a = (int)((1 - k) * 200);
    P c = {g_shx, g_shy + 0.4f, -0.9f};
    V *v = GMV(24), *w = v;
    for (int r = 0; r < 8; r++) {
        float ang = r * 0.7854f + (float)now * 2.5f, len = ((r & 1) ? 1.1f : 2.2f) * sz;
        float dx = cosf(ang), dy = sinf(ang);
        float px = -dy * 0.12f * sz, py = dx * 0.12f * sz;
        P b1 = {c.x + px, c.y + py, c.z}, b2 = {c.x - px, c.y - py, c.z}, tp = {c.x + dx * len, c.y + dy * len * 0.8f, c.z};
        w = triC(w, alpha(burst_col, a), b1, alpha(burst_col, a), b2, alpha(burst_col, 0), tp);
    }
    additive(1);
    sceGumDrawArray(GU_TRIANGLES, fl, 24, 0, v);
    additive(0);
}

/* ---- фон-эквалайзер (6 вариантов, выбирается по песне) ---- */
static u32 thc(float k, int a) { return alpha(rainbow(g_th + k, 0.95f), a); }
static float bvf(const float *b, int i, int n) {
    float p = (float)i * 7 / (n - 1);
    int k = (int)p;
    if (k > 6) k = 6;
    float f = p - k;
    return b[k] * (1 - f) + b[k + 1] * f;
}
static void draw_theme(double now, int indrop) {
    float b[8];
    for (int i = 0; i < 8; i++) b[i] = band_f(i, now);
    float bo = indrop ? 1.4f : 1.0f;
    g_th = theme_h + (indrop ? (float)now * 4 : 0);
    const int F2 = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
    sceGuDisable(GU_DEPTH_TEST);
    switch (theme) {
    case 0: /* столбики */
        for (int i = 0; i < 32; i++) {
            float h = bvf(b, i, 32) * 130 * bo, x = i * 15.0f;
            rect(x + 1, 175 - h, x + 14, 175, thc(i * 0.2f, 140));
            rect(x + 1, 175 - h - 3, x + 14, 175 - h, thc(i * 0.2f, 255));
        }
        break;
    case 1: { /* солнце с лучами */
        V *tv = GMV(120), *w = tv;
        for (int r = 0; r < 24; r++) {
            float ang = r * 0.2618f + (float)now * 0.2f;
            float len = 70 + b[r % 8] * 150 * bo;
            u32 ci = thc(r * 0.3f, 200), co = thc(r * 0.3f, 0);
            w = triC(w, ci, (P){240, 120, 0}, co, (P){240 + cosf(ang - 0.09f) * len, 120 + sinf(ang - 0.09f) * len, 0},
                     co, (P){240 + cosf(ang + 0.09f) * len, 120 + sinf(ang + 0.09f) * len, 0});
        }
        float rad = 22 + b[0] * 50 * bo;
        u32 c = thc(0, 230);
        for (int r = 0; r < 16; r++) {
            float a0 = r * 0.3927f, a1 = (r + 1) * 0.3927f;
            w = triC(w, c, (P){240, 120, 0}, c, (P){240 + cosf(a0) * rad, 120 + sinf(a0) * rad, 0},
                     c, (P){240 + cosf(a1) * rad, 120 + sinf(a1) * rad, 0});
        }
        sceGuDrawArray(GU_TRIANGLES, F2, 120, 0, tv);
    } break;
    case 2: /* город */
        for (int i = 0; i < 24; i++) {
            float h = 30 + bvf(b, i, 24) * 110 * bo + (float)((i * 37) % 40), x = i * 20.0f;
            rect(x, 190 - h, x + 19, 190, alpha(RGB(12, 8, 26), 235));
            rect(x, 190 - h, x + 19, 193 - h, thc(i * 0.25f, 255));
            rect(x, 190 - h, x + 2, 190, thc(i * 0.25f, 180));
            rect(x + 17, 190 - h, x + 19, 190, thc(i * 0.25f, 180));
        }
        break;
    case 3: /* волны */
        for (int k = 0; k < 4; k++) {
            V *wv = GMV(61);
            float amp = 8 + b[k * 2] * 45 * bo;
            for (int i = 0; i < 61; i++) {
                float x = i * 8.0f;
                wv[i] = (V){thc(k * 0.8f, 200), x, 130 + k * 14 + sinf(x * 0.025f * (k + 1) + (float)now * (1 + k * 0.5f)) * amp, 0};
            }
            sceGuDrawArray(GU_LINE_STRIP, F2, 61, 0, wv);
        }
        break;
    case 4: { /* тоннель из рамок */
        float ph = fmodf((float)now * 0.6f, 1.0f);
        for (int k = 0; k < 8; k++) {
            float sc = (k + ph) / 8.0f;
            sc = sc * sc;
            float w = (40 + sc * 440) * (1 + b[0] * 0.25f * bo), h = w * 0.55f;
            u32 c = thc(k * 0.4f, (int)(220 * (1 - sc * 0.6f)));
            rect(240 - w / 2, 110 - h / 2, 240 + w / 2, 110 - h / 2 + 2, c);
            rect(240 - w / 2, 110 + h / 2 - 2, 240 + w / 2, 110 + h / 2, c);
            rect(240 - w / 2, 110 - h / 2, 240 - w / 2 + 2, 110 + h / 2, c);
            rect(240 + w / 2 - 2, 110 - h / 2, 240 + w / 2, 110 + h / 2, c);
        }
    } break;
    default: /* зеркальные столбики */
        for (int i = 0; i < 24; i++) {
            float h = bvf(b, i, 24) * 70 * bo, x = i * 20.0f;
            rect(x + 2, 100 - h, x + 18, 100 + h, thc(i * 0.25f, 130));
            rect(x + 2, 100 - h - 2, x + 18, 100 - h, thc(i * 0.25f, 255));
            rect(x + 2, 100 + h, x + 18, 100 + h + 2, thc(i * 0.25f, 255));
        }
        break;
    }
}

static void glass(float x0, float y0, float x1, float y1, u32 acc) {
    rrect(x0, y0, x1, y1, 7, 0x8c2a1408);
    rrect(x0 + 1.5f, y0 + 1.5f, x1 - 1.5f, y0 + (y1 - y0) * 0.42f, 5, alpha(0xffffff, 0x12));
    rring(x0, y0, x1, y1, 7, 1.3f, alpha(acc, 0xb0));
}

static void draw_game(double now, float sx, int chk) {
    const int fl = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D;
    int indrop = (now >= drop_start && now < drop_end);
    float en = idx_f(envN, now);
    float inow = idx_f(intA, now);
    float hi = band_f(7, now), bass = band_f(0, now);
    float odk = 0;
    if (now < od_until) {
        float a = (float)(now - (od_until - OD_LEN)) * 3, b2 = (float)(od_until - now) * 3;
        odk = a < b2 ? a : b2;
        if (odk > 1) odk = 1;
        if (odk < 0) odk = 0;
    }
    g_now = now;
    g_c0 = cx_raw(now);
    g_s0 = (cx_raw(now + 0.05) - cx_raw(now - 0.05)) / 0.1f;
    g_shx = (sx - LC) * LW;
    g_shy = hgt(now) + 0.25f;
    float shx = g_shx;

    u32 bt, bb;
    if (indrop && opt_flash) {
        int kk = (int)(now * 8);
        bt = shade(PAL[kk % 5], 0.35f);
        bb = shade(PAL[(kk + 2) % 5], 0.2f);
    } else {
        bt = RGB((int)(10 * en), 0, 6 + (int)(30 * en));
        bb = RGB(4, 0, 10 + (int)(12 * en));
    }
    bg(bt, bb);
    for (int i = 0; i < 60; i++) {
        float x = (float)((i * 7919) % 480), y = (float)((i * 104729) % 140);
        int a = 60 + (int)(90 * (0.5f + 0.5f * sinf((float)now * 2 + i))) + (int)(100 * hi);
        rect(x - 1, y - 1, x + 3, y + 3, alpha(RGB(200, 220, 255), a / 5));
        rect(x, y, x + 2, y + 2, alpha(RGB(255, 255, 255), a));
    }
    if (opt_bg) draw_theme(now, indrop);

    sceGumMatrixMode(GU_PROJECTION);
    sceGumLoadIdentity();
    sceGumPerspective(60.0f + 8.0f * odk + 1.5f * bass + 4.0f * inow, (float)SCR_W / SCR_H, 0.5f, 90.0f);
    sceGumMatrixMode(GU_VIEW);
    sceGumLoadIdentity();
    ScePspFVector3 eye = {shx * 0.5f + sinf((float)now * 70) * 0.08f * shake, hgt(now) + 2.4f + bass * 0.02f + cosf((float)now * 83) * 0.06f * shake, 4.5f};
    ScePspFVector3 ctr = {shx * 0.4f + coff(now + 12.0 / SPEED) * 0.7f, hgt(now + 12.0 / SPEED) + 0.2f, -12.0f};
    float roll = -g_s0 * 0.02f;
    if (roll > 0.3f) roll = 0.3f;
    if (roll < -0.3f) roll = -0.3f;
    ScePspFVector3 up = {sinf(roll), cosf(roll), 0};
    sceGumLookAt(&eye, &ctr, &up);
    sceGumMatrixMode(GU_MODEL);
    sceGumLoadIdentity();

    sceGuDisable(GU_DEPTH_TEST);

    /* радужные ленты в небе */
    for (int r = 0; r < 3; r++)
        for (int l = 0; l < 4; l++) {
            const int NR = 44;
            V *rv = GMV(NR);
            for (int i = 0; i < NR; i++) {
                double t = now + 0.4 + i * 0.12;
                float z = -(float)(t - now) * SPEED, ph = r * 2.1f;
                float x = sinf((float)t * 0.6f + ph) * (7 + 3 * r) + (r - 1) * 6.0f + coff(t) * 0.5f;
                float y = hgt(t) + 5 + r * 1.5f + 3 * sinf((float)t * 0.9f + ph * 1.7f) + l * 0.14f;
                rv[i] = (V){alpha(rainbow((float)t * 1.2f + l * 0.5f + r, 0.9f), 255 - i * 5), x, y, z};
            }
            sceGumDrawArray(GU_LINE_STRIP, fl, NR, 0, rv);
        }

    /* трасса */
    const int NS = 57;
    double base = floor(now * 10) / 10 - 0.3;
    float hw = NLANES * LW * 0.5f;
    V *fv = GMV(NS * 2), *wl = GMV(NS * 2), *wr = GMV(NS * 2), *el = GMV(NS * 2), *er = GMV(NS * 2), *hv = GMV(NS * 2);
    for (int i = 0; i < NS; i++) {
        double t = base + i * 0.1;
        float z = -(float)(t - now) * SPEED, y = hgt(t), ox = coff(t);
        float I = idx_f(intA, t), eb = idx_f(envN, t);
        u32 rc = (indrop || now < od_until) ? rainbow((float)(now * 3 + t * 0.8), 1.0f) : ramp(I);
        rc = shade(rc, 0.55f + 0.4f * eb + 0.5f * bass);
        u32 rcb = shade(rc, 1.4f);
        u32 fc = alpha(RGB(3, 3, 9), 0xf0);
        fv[2 * i] = (V){fc, -hw + ox, y, z};
        fv[2 * i + 1] = (V){fc, hw + ox, y, z};
        wl[2 * i] = (V){alpha(rc, 0xc0), -hw + ox, y, z};
        wl[2 * i + 1] = (V){alpha(shade(rc, 0.5f), 0x10), -hw - 1.6f + ox, y + 1.1f, z};
        wr[2 * i] = (V){alpha(shade(rc, 0.5f), 0x10), hw + 1.6f + ox, y + 1.1f, z};
        wr[2 * i + 1] = (V){alpha(rc, 0xc0), hw + ox, y, z};
        el[2 * i] = (V){rcb, -hw - 0.05f + ox, y + 0.01f, z};
        el[2 * i + 1] = (V){rcb, -hw + 0.05f + ox, y + 0.01f, z};
        er[2 * i] = (V){rcb, hw - 0.05f + ox, y + 0.01f, z};
        er[2 * i + 1] = (V){rcb, hw + 0.05f + ox, y + 0.01f, z};
        u32 hc = alpha(rcb, 200 - i * 3);
        hv[2 * i] = (V){hc, shx - 0.07f + ox, y + 0.015f, z};
        hv[2 * i + 1] = (V){hc, shx + 0.07f + ox, y + 0.015f, z};
    }
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, fv);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, wl);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, wr);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, el);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, er);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, hv);

    /* клетки-контуры */
    {
        int k0 = (int)floor((now - 0.3) / 0.2), k1 = (int)floor((now + VIS) / 0.2);
        int nc = (k1 - k0 + 1) * NLANES;
        V *cv = GMV(nc * 24), *w = cv;
        V *gq = GMV(nc * 6), *gw = gq;
        V *hq = GMV(nc * 24), *hp = hq;
        for (int k = k0; k <= k1; k++) {
            double ta = k * 0.2 + 0.025, tb = k * 0.2 + 0.175;
            float za = -(float)(ta - now) * SPEED, zb = -(float)(tb - now) * SPEED;
            float ya = hgt(ta) + 0.012f, yb = hgt(tb) + 0.012f;
            float oa = coff(ta), ob = coff(tb);
            float d = (float)((ta - now) / VIS);
            int a = d < 0 ? 255 : (int)(255 * (1 - d));
            if (a < 30) a = 30;
            u32 cc = indrop ? rainbow((float)(now * 4 + k * 0.3), 1.0f) : shade(RGB(235, 240, 255), 0.7f + 0.3f * en);
            u32 c = alpha(cc, a);
            for (int l = 0; l < NLANES; l++) {
                float x0 = (l - NLANES * 0.5f) * LW + 0.08f, x1 = x0 + LW - 0.16f;
                w = vseg(w, c, x0 + oa, x0 + ob, 0.03f, ya, za, yb, zb);
                w = vseg(w, c, x1 + oa, x1 + ob, 0.03f, ya, za, yb, zb);
                w = hseg(w, c, x0 + oa, x1 + oa, ya, za, 0.04f);
                w = hseg(w, c, x0 + ob, x1 + ob, yb, zb, 0.04f);
                {
                    u32 hc = alpha(cc, a / 5);
                    hp = vseg(hp, hc, x0 + oa, x0 + ob, 0.1f, ya, za, yb, zb);
                    hp = vseg(hp, hc, x1 + oa, x1 + ob, 0.1f, ya, za, yb, zb);
                    hp = hseg(hp, hc, x0 + oa, x1 + oa, ya, za, 0.12f);
                    hp = hseg(hp, hc, x0 + ob, x1 + ob, yb, zb, 0.12f);
                }
                if (now - glow_t[l] < 0.7 && ta - now > -0.25) {
                    float tf = 1 - (float)((now - glow_t[l]) / 0.7);
                    float df = 1 - (float)((ta - now) / 1.1);
                    if (df > 0) {
                        u32 gc = alpha(glow_c[l], (int)(210 * tf * df));
                        gw = quadv(gw, gc, (P){x0 + oa, ya + 0.006f, za}, (P){x1 + oa, ya + 0.006f, za},
                                   (P){x1 + ob, yb + 0.006f, zb}, (P){x0 + ob, yb + 0.006f, zb});
                    }
                }
            }
        }
        additive(1);
        sceGumDrawArray(GU_TRIANGLES, fl, (int)(hp - hq), 0, hq);
        additive(0);
        if (gw > gq) {
            additive(1);
            sceGumDrawArray(GU_TRIANGLES, fl, (int)(gw - gq), 0, gq);
            additive(0);
        }
        sceGumDrawArray(GU_TRIANGLES, fl, (int)(w - cv), 0, cv);
    }

    /* блоки */
    sceGuEnable(GU_DEPTH_TEST);
    int cntb = 0;
    for (int j = chk; j < nblk && blk[j].t <= now + VIS; j++)
        if (!blk[j].done && blk[j].t > now - 0.3) cntb++;
    if (cntb) {
        V *bv = GMV(cntb * 60), *w = bv;
        V *gv = GMV(cntb * 12), *g = gv;
        for (int j = chk; j < nblk && blk[j].t <= now + VIS; j++) {
            Blk *k = &blk[j];
            if (k->done || k->t <= now - 0.3) continue;
            float z = -(k->t - (float)now) * SPEED;
            float y = hgt(k->t);
            u32 c = k->gray ? GRAY : (k->bonus ? shade(GOLD, 0.85f + 0.3f * sinf((float)now * 10 + k->t)) : PAL[k->col]);
            float bx = (k->lane - LC) * LW + coff(k->t);
            w = rbox(w, bx, y, z, 0.7f, 0.5f, 0.5f, 0.16f, c);
            P ce = {bx, y + 0.3f, z + 0.5f};
            float hs = 1.2f;
            P c0 = {ce.x - hs, ce.y - hs, ce.z}, c1 = {ce.x + hs, ce.y - hs, ce.z}, c2 = {ce.x + hs, ce.y + hs, ce.z}, c3 = {ce.x - hs, ce.y + hs, ce.z};
            u32 in = alpha(c, 110), out = alpha(c, 0);
            g = triC(g, in, ce, out, c0, out, c1);
            g = triC(g, in, ce, out, c1, out, c2);
            g = triC(g, in, ce, out, c2, out, c3);
            g = triC(g, in, ce, out, c3, out, c0);
        }
        sceGumDrawArray(GU_TRIANGLES, fl, cntb * 60, 0, bv);
        additive(1);
        sceGumDrawArray(GU_TRIANGLES, fl, cntb * 12, 0, gv);
        additive(0);
    }

    /* частицы */
    {
        int np = 0;
        for (int i = 0; i < 64; i++) if (parts[i].life > 0) np++;
        if (np) {
            V *pv = GMV(np * 6), *w = pv;
            for (int i = 0; i < 64; i++) {
                Part *p = &parts[i];
                if (p->life <= 0) continue;
                float sz = 0.12f;
                w = quadv(w, p->c, (P){p->x - sz, p->y - sz, p->z}, (P){p->x + sz, p->y - sz, p->z},
                          (P){p->x + sz, p->y + sz, p->z}, (P){p->x - sz, p->y + sz, p->z});
            }
            additive(1);
            sceGumDrawArray(GU_TRIANGLES, fl, np * 6, 0, pv);
            additive(0);
        }
    }

    u32 shipc = (now < od_until) ? rainbow((float)now * 6, 1.0f)
                                 : ((now < hit_until) ? hit_col : shade(ramp(inow), 1.1f));
    draw_ship(fl, shipc, now);
    {
        const int TN = 14;
        const ShipDef *sd = &SHIPS[ship_sel];
        V *t1 = GMV(TN * 2), *t2 = GMV(TN * 2);
        for (int i = 0; i < TN; i++) {
            float tau = i * 0.018f, hx = sx;
            for (int j = hist_n - 1; j >= 0 && j > hist_n - 120; j--)
                if (hist_t[j & 127] <= now - tau) { hx = hist_x[j & 127]; break; }
            float bxp = (hx - LC) * LW + coff(now - tau), z = sd->tz + tau * SPEED, y = hgt(now - tau) + 0.3f;
            u32 c0 = alpha(shipc, 200 - i * 14);
            t1[2 * i] = (V){c0, bxp - sd->ex - 0.05f, y, z};
            t1[2 * i + 1] = (V){c0, bxp - sd->ex + 0.05f, y, z};
            t2[2 * i] = (V){c0, bxp + sd->ex - 0.05f, y, z};
            t2[2 * i + 1] = (V){c0, bxp + sd->ex + 0.05f, y, z};
        }
        additive(1);
        sceGumDrawArray(GU_TRIANGLE_STRIP, fl, TN * 2, 0, t1);
        sceGumDrawArray(GU_TRIANGLE_STRIP, fl, TN * 2, 0, t2);
        additive(0);
    }
    /* линии скорости */
    {
        float spd = inow * 0.7f + odk * 0.5f + (indrop ? 0.3f : 0.0f);
        if (spd > 0.3f) {
            V *sl2 = GMV(48), *q = sl2;
            for (int i = 0; i < 24; i++) {
                float ang = i * 0.2618f + 0.1f * (i % 3);
                float ph = fmodf((float)(now * 2.5 + i * 0.37), 1.0f);
                float r0 = 60 + ph * 260, r1 = r0 + 25 + 60 * spd;
                u32 c = alpha(0xffffff, (int)(120 * spd * (1 - ph)));
                q[0] = (V){c, 240 + cosf(ang) * r0 * 1.5f, 136 + sinf(ang) * r0 * 0.9f, 0};
                q[1] = (V){c, 240 + cosf(ang) * r1 * 1.5f, 136 + sinf(ang) * r1 * 0.9f, 0};
                q += 2;
            }
            sceGuDisable(GU_DEPTH_TEST);
            sceGuDrawArray(GU_LINES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 48, 0, sl2);
        }
    }
    draw_burst(fl, now);
    if (now < magnet_until) {
        float k2 = (float)((magnet_until - now) / MAGNET_LEN);
        int a = (int)(110 * (k2 > 0.25f ? 1.0f : k2 * 4));
        V *mv = GMV(24), *mw = mv;
        P mc = {g_shx, g_shy + 0.3f, 0.3f};
        for (int r = 0; r < 8; r++) {
            float a0 = r * 0.7854f + (float)now * 3, a1 = a0 + 0.7854f;
            mw = triC(mw, alpha(GOLD, a), mc, alpha(GOLD, 0), (P){mc.x + cosf(a0) * 1.8f, mc.y + sinf(a0) * 1.4f, mc.z},
                      alpha(GOLD, 0), (P){mc.x + cosf(a1) * 1.8f, mc.y + sinf(a1) * 1.4f, mc.z});
        }
        additive(1);
        sceGumDrawArray(GU_TRIANGLES, fl, 24, 0, mv);
        additive(0);
    }

    /* ---- 2D интерфейс ---- */
    float cs = 14, gx = SCR_W - GC * cs - 10, gy = SCR_H - 12;
    if (mode != 2) {
        rect(gx - 3, gy - GR * cs - 3, gx + GC * cs + 3, gy + 3, 0x90000000);
        for (int c = 0; c < GC; c++)
            for (int r = 0; r < gh[c]; r++)
                rect(gx + c * cs + 1, gy - (r + 1) * cs + 1, gx + (c + 1) * cs - 1, gy - r * cs - 1, PAL[grid[c][r]]);
    }
    {
        const int F2 = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
        u32 ac = ramp(inow);
        glass(4, 4, 140, 38, ac);
        glass(150, 4, 330, 38, ac);
        glass(336, 4, 476, 38, ac);
        const int NG = 78;
        float prog = (float)(now > 0 ? now / duration : 0);
        if (prog > 1) prog = 1;
        int pos = (int)(77 * prog);
        V *gv2 = (V *)sceGuGetMemory(NG * sizeof(V));
        for (int i = 0; i < NG; i++) {
            double tt = duration * i / 77.0;
            gv2[i] = (V){0xa0ffffff, 112.0f + i * 4.0f, 252 - idx_f(intA, tt) * 16, 0};
        }
        sceGuDrawArray(GU_LINE_STRIP, F2, NG, 0, gv2);
        if (pos >= 1) {
            V *g3 = (V *)sceGuGetMemory((pos + 1) * sizeof(V));
            for (int i = 0; i <= pos; i++) { g3[i] = gv2[i]; g3[i].c = ramp(idx_f(intA, duration * i / 77.0)); }
            sceGuDrawArray(GU_LINE_STRIP, F2, pos + 1, 0, g3);
        }
        rrect(112, 255, 420, 260, 2.5f, 0x70ffffff);
        rrect(112, 255, 112 + 308 * prog, 260, 2.5f, ac);
        rrect(108 + 308 * prog, 250, 116 + 308 * prog, 262, 4, ac);
    }
    rect(0, 0, SCR_W, SCR_H, ((u32)(en * en * 22) << 24) | 0x00ffffffu);
    if (opt_flash && next_drop < ndrops) {
        double tb = drops[next_drop];
        if (now > tb - 1.0 && now < tb)
            rect(0, 0, SCR_W, SCR_H, ((u32)((now - (tb - 1.0)) * 110) << 24) | 0x00ffffffu);
    }
    if (indrop && opt_flash) {
        double el2 = now - drop_start;
        if (el2 < 0.3) rect(0, 0, SCR_W, SCR_H, ((u32)((1.0 - el2 / 0.3) * 255) << 24) | 0x00ffffffu);
        double ph = now * 8;
        int kk = (int)ph;
        float fr = (float)(ph - kk);
        rect(0, 0, SCR_W, SCR_H, ((u32)((1 - fr) * 90) << 24) | (PAL[kk % 5] & 0x00ffffffu));
        float bar = 6 + 10 * (1 - fr);
        rect(0, 0, bar, SCR_H, (0xc0u << 24) | (PAL[(kk + 1) % 5] & 0x00ffffffu));
        rect(SCR_W - bar, 0, SCR_W, SCR_H, (0xc0u << 24) | (PAL[(kk + 3) % 5] & 0x00ffffffu));
    }
    if (now < flash_until) rect(0, 0, SCR_W, SCR_H, 0x500000ff);
}

/* ---------- игра ---------- */
/* ---------- настройки (сохраняются на карту) ---------- */
typedef struct {
    u32 magic;
    int sync_ms, ship, mode, diff, volume, bg, flash;
    char last_path[256], last_name[64];
} Cfg;
#define CFG_MAGIC 0x50535347u
static char cfg_path[256] = "ms0:/PSP/GAME/PSPSurf/settings.bin";
static char last_path[256], last_name[64];
static void cfg_save(void) {
    Cfg c;
    memset(&c, 0, sizeof c);
    c.magic = CFG_MAGIC; c.sync_ms = sync_ms; c.ship = ship_sel; c.mode = mode; c.diff = diff;
    c.volume = volume; c.bg = opt_bg; c.flash = opt_flash;
    strncpy(c.last_path, last_path, 255);
    strncpy(c.last_name, last_name, 63);
    SceUID f = sceIoOpen(cfg_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f >= 0) { sceIoWrite(f, &c, sizeof c); sceIoClose(f); }
}
static void cfg_load(void) {
    static Cfg c;
    SceUID f = sceIoOpen(cfg_path, PSP_O_RDONLY, 0777);
    if (f < 0) return;
    int r = sceIoRead(f, &c, sizeof c);
    sceIoClose(f);
    if (r != (int)sizeof c || c.magic != CFG_MAGIC) return;
    sync_ms = c.sync_ms < -300 ? -300 : (c.sync_ms > 300 ? 300 : c.sync_ms);
    ship_sel = (c.ship >= 0 && c.ship < 3) ? c.ship : 0;
    mode = (c.mode >= 0 && c.mode < 3) ? c.mode : 0;
    diff = (c.diff >= 0 && c.diff < 3) ? c.diff : 1;
    volume = (c.volume >= 0 && c.volume <= 100) ? c.volume : 100;
    opt_bg = c.bg ? 1 : 0;
    opt_flash = c.flash ? 1 : 0;
    c.last_path[255] = 0; c.last_name[63] = 0;
    strcpy(last_path, c.last_path);
    strcpy(last_name, c.last_name);
}

/* ---------- общие элементы интерфейса ---------- */
static void menu_bg(void) {
    float t = (float)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6f;
    float ph = fmodf(t * 0.5f, 1.0f);
    V *v = (V *)sceGuGetMemory(60 * sizeof(V)), *w = v;
    for (int k = 0; k < 12; k++) {
        float u = (k + ph) / 12.0f, y = 150 + u * u * 122;
        u32 c = alpha(RGB(40, 200, 255), 40 + (int)(u * 90));
        *w++ = (V){c, 0, y, 0};
        *w++ = (V){c, SCR_W, y, 0};
    }
    for (int j = -8; j <= 8; j++) {
        u32 c = alpha(RGB(255, 60, 200), 70);
        *w++ = (V){c, 240.0f + j * 4, 150, 0};
        *w++ = (V){c, 240.0f + j * 90, SCR_H, 0};
    }
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_LINES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, (int)(w - v), 0, v);
}

static void btn(float x0, float y0, float x1, float y1, int sel, u32 acc) {
    if (sel) {
        rring(x0 - 3, y0 - 3, x1 + 3, y1 + 3, 11, 3, alpha(acc, 0x45));
        rrect(x0, y0, x1, y1, 8, 0xc0703010);
        rrect(x0 + 1.5f, y0 + 1.5f, x1 - 1.5f, y0 + (y1 - y0) * 0.45f, 6, alpha(0xffffff, 0x1c));
        rring(x0, y0, x1, y1, 8, 2, alpha(acc, 0xff));
    } else glass(x0, y0, x1, y1, RGB(120, 80, 255));
}

static int prev_on;
static char prev_path[256], prev_name[64];

/* кольцевая визуализация, реагирует на играющую музыку (превью) */
static void draw_viz(float cx, float cy, double t) {
    float b[8];
    for (int i = 0; i < 8; i++) b[i] = prev_on ? live_band[i] : 0.25f + 0.15f * sinf((float)t * 1.7f + i);
    const int NB = 32;
    V *v = GMV(NB * 6 + 24), *w = v;
    for (int i = 0; i < NB; i++) {
        float val = bvf(b, i < NB / 2 ? i : NB - 1 - i, NB / 2);
        float a0 = i * 6.2832f / NB + (float)t * 0.15f, hw = 0.05f;
        float r0 = 34, r1 = 38 + val * 60;
        u32 c = alpha(rainbow((float)t * 0.3f + i * 0.2f, 0.95f), 220);
        w = quadv(w, c, (P){cx + cosf(a0 - hw) * r0, cy + sinf(a0 - hw) * r0, 0},
                  (P){cx + cosf(a0 + hw) * r0, cy + sinf(a0 + hw) * r0, 0},
                  (P){cx + cosf(a0 + hw) * r1, cy + sinf(a0 + hw) * r1, 0},
                  (P){cx + cosf(a0 - hw) * r1, cy + sinf(a0 - hw) * r1, 0});
    }
    float rad = 22 + b[0] * 12;
    u32 cc = alpha(rainbow((float)t * 0.3f, 0.95f), 150);
    for (int i = 0; i < 8; i++) {
        float a0 = i * 0.7854f, a1 = a0 + 0.7854f;
        w = triC(w, cc, (P){cx, cy, 0}, cc, (P){cx + cosf(a0) * rad, cy + sinf(a0) * rad, 0},
                 cc, (P){cx + cosf(a1) * rad, cy + sinf(a1) * rad, 0});
    }
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, (int)(w - v), 0, v);
}

static void show_msg(const char *m) {
    frame_begin();
    bg(0xff200608, 0xff100010);
    menu_bg();
    frame_gu_end();
    txtc(30, 16, 0xff00ffff, "%s", m);
    frame_swap();
}

static const char *GLY[5][7] = {
    {".####", "#....", "#....", ".###.", "....#", "....#", "####."}, /* S */
    {".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"}, /* A */
    {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."}, /* B */
    {".####", "#....", "#....", "#....", "#....", "#....", ".####"}, /* C */
    {"####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."}, /* D */
};
static void big_char(float x, float y, float sc, char ch, u32 c) {
    int gi = ch == 'S' ? 0 : ch == 'A' ? 1 : ch == 'B' ? 2 : ch == 'C' ? 3 : 4;
    for (int r = 0; r < 7; r++)
        for (int k = 0; k < 5; k++)
            if (GLY[gi][r][k] == '#') rect(x + k * sc, y + r * sc, x + (k + 1) * sc, y + (r + 1) * sc, c);
}

/* ---------- превью музыки ---------- */
static void preview_stop(void) {
    if (prev_on) { audio_stop(); prev_on = 0; }
    for (int b = 0; b < 8; b++) live_band[b] = 0;
    prev_path[0] = 0;
}
static void preview_start(const char *path, const char *name) {
    preview_stop();
    show_msg("LOADING...");
    if (mp3_open(path) < 0) return;
    audio_start();
    prev_on = 1;
    strncpy(prev_path, path, 255); prev_path[255] = 0;
    strncpy(prev_name, name, 63); prev_name[63] = 0;
}

static void menu_ship(double t) {
    const int fl = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D;
    sceGuEnable(GU_DEPTH_TEST);
    sceGumMatrixMode(GU_PROJECTION);
    sceGumLoadIdentity();
    sceGumPerspective(55.0f, (float)SCR_W / SCR_H, 0.5f, 50.0f);
    sceGumMatrixMode(GU_VIEW);
    sceGumLoadIdentity();
    ScePspFVector3 eye = {0.7f, 1.3f, 4.6f}, ctr = {0.7f, 0.1f, 0}, up = {0, 1, 0};
    sceGumLookAt(&eye, &ctr, &up);
    sceGumMatrixMode(GU_MODEL);
    sceGumLoadIdentity();
    g_shx = 2.6f;
    g_shy = 0.1f * sinf((float)t * 2);
    g_bank = sinf((float)t) * 0.4f;
    draw_ship(fl, ramp(fmodf((float)t * 0.15f, 1.0f)), t);
}

/* ---------- SETTINGS ---------- */
static void settings_screen(void) {
    int sel = 0, hold = 0;
    fade_a = 255;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_CIRCLE) break;
        if (pressed & PSP_CTRL_UP) sel = (sel + 3) % 4;
        if (pressed & PSP_CTRL_DOWN) sel = (sel + 1) % 4;
        int dx = 0;
        if (pressed & PSP_CTRL_RIGHT) dx = 1;
        if (pressed & PSP_CTRL_LEFT) dx = -1;
        if (pad.Buttons & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
            if (++hold > 20 && hold % 2 == 0 && sel < 2) dx = (pad.Buttons & PSP_CTRL_RIGHT) ? 1 : -1;
        } else hold = 0;
        if (dx) {
            if (sel == 0) { sync_ms += dx * 5; if (sync_ms > 300) sync_ms = 300; if (sync_ms < -300) sync_ms = -300; }
            if (sel == 1) { volume += dx * 5; if (volume > 100) volume = 100; if (volume < 0) volume = 0; }
            if (sel == 2 && (pressed & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) opt_bg = !opt_bg;
            if (sel == 3 && (pressed & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) opt_flash = !opt_flash;
        }
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        rect(16, 44, 176, 46, alpha(rainbow((float)t, 0.95f), 255));
        for (int i = 0; i < 4; i++) btn(16, 72 + 32 * i, 300, 96 + 32 * i, i == sel, RGB(80, 220, 255));
        frame_gu_end();
        txtp(16, 18, 17.0f, 0xff00ffff, "SETTINGS");
        const char *lab[4] = {"AUDIO SYNC", "VOLUME", "BACKGROUND VISUALS", "SCREEN FLASHES"};
        char val[32];
        for (int i = 0; i < 4; i++) {
            if (i == 0) snprintf(val, sizeof val, "< %+d ms >", sync_ms);
            if (i == 1) snprintf(val, sizeof val, "< %d%% >", volume);
            if (i == 2) snprintf(val, sizeof val, "< %s >", opt_bg ? "ON" : "OFF");
            if (i == 3) snprintf(val, sizeof val, "< %s >", opt_flash ? "ON" : "OFF");
            u32 col = i == sel ? 0xff00ffff : 0xffffffff;
            txtp(30, 72 + 32 * i + 7, 11.0f, col, "%s", lab[i]);
            txtp(196, 72 + 32 * i + 7, 11.0f, col, "%s", val);
        }
        if (sel == 0) {
            txtp(16, 226, 8.5f, 0xffc0c0c0, "Blocks arrive BEFORE the beat: lower the value.");
            txtp(16, 238, 8.5f, 0xffc0c0c0, "Blocks arrive AFTER the beat: raise the value.");
        }
        if (sel == 3) txtp(16, 226, 8.5f, 0xffc0c0c0, "Turn off strobing colors during drops.");
        txtp(16, 255, 7.5f, 0xff80ff80, "UP / DOWN  select      LEFT / RIGHT  change      O  back");
        frame_swap();
    }
    cfg_save();
}

static int quit_main; /* 1 = вернуться в главное меню */

static void reset_run(void) {
    memset(grid, 0, sizeof grid);
    memset(gh, 0, sizeof gh);
    score = combo = maxcombo = hits = grays = missed = colored_total = 0;
    flash_until = hit_until = 0;
    drop_start = drop_end = -100;
    burst_t0 = -100;
    od_until = perfect_until = magnet_until = -100;
    for (int i = 0; i < NLANES; i++) glow_t[i] = -100;
    for (int i = 0; i < 4; i++) pop_t[i] = -100;
    pop_i = 0;
    hist_n = 0;
    perfects = 0;
    g_bank = 0;
    next_drop = 0;
    shake = 0;
    memset(parts, 0, sizeof parts);
}

/* экран перед стартом: инфо о треке, форма волны, START RIDE */
static int ride_screen(const char *title, const char *artist, const char *fname) {
    static float wf[200];
    float emax = 1e-6f;
    for (int i = 0; i < nwin; i++) if (envA[i] > emax) emax = envA[i];
    for (int c = 0; c < 200; c++) {
        int a = (int)((long long)c * nwin / 200), b = (int)((long long)(c + 1) * nwin / 200);
        if (b <= a) b = a + 1;
        float m = 0;
        for (int i = a; i < b && i < nwin; i++) if (envA[i] > m) m = envA[i];
        wf[c] = sqrtf(m / emax);
    }
    int best = hs_get(hash_name(fname));
    fade_a = 255;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_CROSS) return 1;
        if (pressed & PSP_CTRL_CIRCLE) return 0;
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        glass(24, 16, 456, 252, RGB(80, 200, 255));
        for (int c = 0; c < 200; c++) {
            float h = 3 + wf[c] * 42;
            u32 col = ramp(idx_f(intA, duration * c / 200.0));
            rect(40 + c * 2.0f, 116 - h, 41 + c * 2.0f, 116 + h, alpha(col, 230));
        }
        btn(150, 200, 330, 224, 1, ramp(0.5f + 0.5f * sinf((float)t * 3)));
        frame_gu_end();
        txtpc(240, 24, 15.0f, 0xff00ffff, "%.40s", title);
        txtpc(240, 44, 9.0f, 0xffc0c0c0, "%.40s", artist[0] ? artist : "Unknown artist");
        int d = (int)duration;
        txtpc(240, 168, 9.5f, 0xffffffff, "TIME  %d:%02d      BPM  %d      INTENSITY  %d%%", d / 60, d % 60, song_bpm, song_int);
        txtpc(240, 183, 8.5f, 0xffc0c0c0, "MODE  %s      DIFFICULTY  %s      BEST  %d", MN[mode], DN[diff], best);
        txtpc(240, 205, 12.0f, 0xffffffff, "START RIDE   X");
        txtpc(240, 238, 8.0f, 0xff80ff80, "O  BACK");
        frame_swap();
    }
}

static void play(const char *path, const char *fname, const char *title, const char *artist) {
    preview_stop();
    reset_run();
    quit_main = 0;
    u32 th = hash_name(fname);
    int best = hs_get(th), new_best = 0;
    show_msg("LOADING TRACK...");

    int lr = load_track(path, fname);
    if (lr == -9) return;
    if (lr < 0) {
        for (;;) {
            read_pad();
            frame_begin(); bg(0xff200000, 0xff400000); frame_gu_end();
            txtc(30, 11, 0xff4040ff, "CAN'T LOAD TRACK  (error %d, open %d)", lr, open_err);
            txtc(30, 13, 0xffffffff, lr == -1 ? "Decoder can't open this file." : lr == -2 ? "Decoder stopped early or file is too short." : "Too few beats found in this track.");
            if (lr == -1) txtc(30, 14, 0xffc0c0c0, "Init code: %08x", (unsigned)mp3_init_err);
            else txtc(30, 14, 0xffc0c0c0, "Windows decoded: %d   Rate: %d Hz", dbg_n, arate);
            txtc(30, 16, 0xffffffff, "Press O to go back");
            frame_swap();
            if (pressed & PSP_CTRL_CIRCLE) return;
        }
    }
    if (!ride_screen(title, artist, fname)) return;
    for (int i = 0; i < nblk; i++) if (!blk[i].gray) colored_total++;

    if (mp3_open(path) < 0) return;
    fade_a = 255;
    a_quit = 0; a_paused = 0; a_done = 0; a_samples = 0; a_stamp = 0;
    int started = 0, paused = 0, chk = 0, finished = 0, restart = 0, leave = 0, pm_sel = 0, res_sel = 0, place = 0;
    float sx = LC;
    double lastt = -PREROLL, now = -PREROLL;
    unsigned t0 = sceKernelGetSystemTimeLow(), tprev = t0, fin_stamp = 0;

    for (;;) {
        read_pad();
        unsigned tn = sceKernelGetSystemTimeLow();
        float dt = (tn - tprev) / 1e6f;
        tprev = tn;
        if (dt > 0.05f) dt = 0.05f;

        if (restart) {
            /* перезапуск трека без повторного анализа */
            restart = 0;
            audio_stop();
            if (mp3_open(path) < 0) break;
            reset_run();
            for (int i = 0; i < nblk; i++) { blk[i].done = 0; if (!blk[i].gray) colored_total++; }
            started = 0; paused = 0; finished = 0; chk = 0; new_best = 0; pm_sel = 0; res_sel = 0; place = 0;
            sx = LC; lastt = -PREROLL; now = -PREROLL;
            a_paused = 0; a_done = 0; a_stamp = 0; a_samples = 0;
            t0 = sceKernelGetSystemTimeLow(); tprev = t0;
            fade_a = 255;
            continue;
        }

        /* меню паузы */
        if (!finished && started && !paused && (pressed & PSP_CTRL_START)) {
            paused = 1; a_paused = 1; pm_sel = 0;
        } else if (paused) {
            int act = 0;
            if (pressed & PSP_CTRL_UP) pm_sel = (pm_sel + 4) % 5;
            if (pressed & PSP_CTRL_DOWN) pm_sel = (pm_sel + 1) % 5;
            if (pressed & PSP_CTRL_START) { pm_sel = 0; act = 1; }
            if (pressed & PSP_CTRL_CROSS) act = 1;
            if (act) {
                if (pm_sel == 0) { paused = 0; a_paused = 0; a_stamp = sceKernelGetSystemTimeLow(); }
                else if (pm_sel == 1) restart = 1;
                else if (pm_sel == 2) leave = 1;
                else if (pm_sel == 3) { settings_screen(); fade_a = 0; }
                else { quit_main = 1; leave = 1; }
            }
        }
        /* меню результатов */
        if (finished) {
            if (pressed & PSP_CTRL_UP) res_sel = (res_sel + 2) % 3;
            if (pressed & PSP_CTRL_DOWN) res_sel = (res_sel + 1) % 3;
            if (pressed & PSP_CTRL_CROSS) {
                if (res_sel == 0) restart = 1;
                else if (res_sel == 1) leave = 1;
                else { quit_main = 1; leave = 1; }
            }
        }
        if (leave) break;
        if (restart) continue;

        if (!started) {
            double el = (double)(unsigned)(tn - t0) / 1e6;
            now = el - PREROLL;
            if (el >= PREROLL) {
                audio_start();
                started = 1;
            }
        } else if (!paused) {
            now = audio_time();
        }
        if (now < lastt) now = lastt;
        lastt = now;

        if (!paused && !finished) {
            hist_t[hist_n & 127] = (float)now;
            hist_x[hist_n & 127] = sx;
            hist_n++;
            /* эффекты */
            update_parts(dt);
            if (now < od_until)
                spawn((sx - LC) * LW, hgt(now) + 0.3f, 0.9f, rainbow((float)now * 6, 1.0f), 1);
            shake -= dt * 2.0f;
            if (shake < 0) shake = 0;
            if (next_drop < ndrops && now >= drops[next_drop]) {
                drop_start = now;
                drop_end = now + 6.0;
                shake = 1.0f;
                next_drop++;
            }
            /* движение */
            float mv = 0;
            if (pad.Buttons & PSP_CTRL_LEFT) mv -= SSPD;
            if (pad.Buttons & PSP_CTRL_RIGHT) mv += SSPD;
            int ax = (int)pad.Lx - 128;
            if (abs(ax) > 20) mv += ax / 128.0f * SSPD;
            sx += mv * dt;
            g_bank += (-(mv / SSPD) * 0.5f - g_bank) * (dt * 10 > 1 ? 1 : dt * 10);
            if (sx < 0) sx = 0;
            if (sx > NLANES - 1) sx = NLANES - 1;

            /* пропущенные */
            while (chk < nblk && blk[chk].t < now - 0.15) {
                if (!blk[chk].done && !blk[chk].gray) { missed++; }
                blk[chk].done = 1;
                chk++;
            }
            /* столкновения */
            for (int j = chk; j < nblk && blk[j].t <= now + 0.06; j++) {
                Blk *k = &blk[j];
                float rad = (now < magnet_until && !k->gray) ? 9.0f : SHIP_HIT[ship_sel];
                if (k->done || fabs(k->t - now) > 0.06 || fabsf(sx - k->lane) > rad) continue;
                k->done = 1;
                int sc0 = score;
                if (k->gray) {
                    grays++; combo = 0;
                    score -= 50; if (score < 0) score = 0;
                    flash_until = now + 0.2;
                    shake = 0.8f;
                    glow_t[k->lane] = now;
                    glow_c[k->lane] = RGB(255, 50, 50);
                    spawn((sx - LC) * LW, hgt(now) + 0.3f, 0, GRAY, 10);
                } else {
                    hits++; combo++;
                    if (combo > maxcombo) maxcombo = combo;
                    {
                        int od = now < od_until ? 2 : 1;
                        score += 100 * mult() * od;
                        if (fabsf(sx - k->lane) < 0.2f) {
                            perfects++;
                            perfect_until = now + 0.5;
                            score += 50 * mult() * od;
                        }
                    }
                    if (combo % 24 == 0) { od_until = now + OD_LEN; shake = 0.6f; }
                    if (mode != 2 && !k->bonus) grid_add(k->lane, k->col);
                    hit_until = now + 0.15;
                    hit_col = PAL[k->col];
                    burst_t0 = now;
                    glow_t[k->lane] = now;
                    glow_c[k->lane] = PAL[k->col];
                    burst_col = PAL[k->col];
                    spawn((sx - LC) * LW, hgt(now) + 0.3f, 0, PAL[k->col], 6);
                    if (k->bonus) {
                        score += 500 * mult();
                        magnet_until = now + MAGNET_LEN;
                        shake = 0.5f;
                        hit_col = burst_col = glow_c[k->lane] = GOLD;
                        spawn((sx - LC) * LW, hgt(now) + 0.3f, 0, GOLD, 14);
                    }
                    int g = score - sc0;
                    if (g > 0) {
                        pop_v[pop_i & 3] = g;
                        pop_t[pop_i & 3] = now;
                        pop_c[pop_i & 3] = k->bonus ? GOLD : PAL[k->col];
                        pop_i++;
                    }
                }
            }
            if (a_done && started) {
                finished = 1;
                fin_stamp = tn;
                {
                    int tt = colored_total ? colored_total : 1, pp = hits * 100 / tt;
                    char r2 = pp >= 95 ? 'S' : pp >= 85 ? 'A' : pp >= 70 ? 'B' : pp >= 50 ? 'C' : 'D';
                    place = top_add(th, score, maxcombo, r2, pp);
                }
                if (score > best) { best = score; new_best = 1; hs_set(th, score); }
            }
        }

        int tot = colored_total ? colored_total : 1;
        int pc = hits * 100 / tot;
        char rk = pc >= 95 ? 'S' : pc >= 85 ? 'A' : pc >= 70 ? 'B' : pc >= 50 ? 'C' : 'D';

        frame_begin();
        draw_game(now, sx, chk);
        if (paused) {
            rect(0, 0, SCR_W, SCR_H, 0x90000000);
            glass(160, 60, 320, 206, ramp(0.5f));
            for (int i = 0; i < 5; i++) btn(166, 80 + 24 * i, 314, 100 + 24 * i, i == pm_sel, RGB(80, 220, 255));
        }
        if (finished) {
            rect(0, 0, SCR_W, SCR_H, 0xb0000000);
            glass(60, 20, 420, 250, ramp(0.8f));
            u32 rc = rk == 'S' ? GOLD : rk == 'A' ? RGB(80, 255, 120) : rk == 'B' ? RGB(80, 220, 255) : rk == 'C' ? RGB(255, 220, 80) : RGB(200, 90, 90);
            big_char(340, 72, 8, rk, rc);
            for (int i = 0; i < 3; i++) btn(130, 168 + 24 * i, 350, 188 + 24 * i, i == res_sel, RGB(80, 220, 255));
        }
        frame_gu_end();

        /* HUD */
        float inow = idx_f(intA, now);
        if (!finished) {
            txtp(14, 7, 8.5f, 0xff00ffff, "SCORE  %d", score);
            txtp(14, 17, 8.5f, 0xff80ff80, "COMBO  %d", combo);
            txtp(14, 27, 8.5f, 0xffffffff, "MULT  x%d", mult());
            txtpc(240, 7, 9.0f, 0xffffffff, "%.22s", title);
            txtpc(240, 17, 7.5f, 0xffc0c0c0, "%.24s", artist[0] ? artist : "-");
            txtpc(240, 27, 7.5f, 0xff00ffff, "%s / %s", MN[mode], DN[diff]);
            txtp(346, 7, 8.5f, 0xffffffff, "BPM  %d", song_bpm);
            txtp(346, 17, 8.5f, 0xffc0c0c0, "INTENSITY  %d%%", (int)(inow * 100));
            txtp(346, 27, 8.5f, 0xff80ffff, "SPEED  %d%%", 100 + (int)(80 * inow));
            int cs = (int)(now > 0 ? now : 0), ds = (int)duration;
            txtp(8, 252, 8.0f, 0xffffffff, "%d:%02d / %d:%02d", cs / 60, cs % 60, ds / 60, ds % 60);
            txtp(8, 240, 7.0f, 0xff909090, "START  PAUSE");
            for (int i = 0; i < 4; i++) {
                int sl = (pop_i - 1 - i) & 3;
                if (pop_i - 1 - i >= 0 && now < pop_t[sl] + 0.9) {
                    float f = 1 - (float)((now - pop_t[sl]) / 0.9);
                    if (f < 0) f = 0;
                    txtp(176 + i * 56, 44, 12.0f, shade(pop_c[sl], f), "+%d", pop_v[sl]);
                }
            }
            if (now < perfect_until) txtpc(240, 170, 15.0f, 0xff00ffff, "PERFECT!");
            if (now < magnet_until) txtpc(240, 82, 11.0f, 0xff40d7ff, "MAGNET  %.1f", magnet_until - now);
            if (now < od_until && ((int)(now * 6) & 1)) txtpc(240, 98, 14.0f, 0xff40ffff, "OVERDRIVE  x2");
            if (!started) txtpc(240, 118, 24.0f, 0xff00ffff, "GET READY!");
        }
        if (paused) {
            txtpc(240, 65, 14.0f, 0xff00ffff, "PAUSED");
            static const char *PM[5] = {"RESUME", "RESTART", "CHANGE MUSIC", "SETTINGS", "MAIN MENU"};
            for (int i = 0; i < 5; i++) txtpc(240, 84 + 24 * i, 12.0f, i == pm_sel ? 0xff00ffff : 0xffffffff, "%s", PM[i]);
        }
        if (finished) {
            float k = (float)(tn - fin_stamp) / 1e6f / 1.2f;
            if (k > 1) k = 1;
            txtpc(240, 30, 16.0f, 0xff00ffff, "RESULTS");
            static const char *RL[6] = {"FINAL SCORE", "MAX COMBO", "COLLECTED BLOCKS", "ACCURACY", "SONG COMPLETION", "PERFECT / GRAY"};
            char rv[6][32];
            snprintf(rv[0], 32, "%d", (int)(score * k));
            snprintf(rv[1], 32, "%d", (int)(maxcombo * k));
            snprintf(rv[2], 32, "%d / %d", (int)(hits * k), colored_total);
            snprintf(rv[3], 32, "%d%%", (int)(pc * k));
            snprintf(rv[4], 32, "100%%");
            snprintf(rv[5], 32, "%d / %d", perfects, grays);
            for (int i = 0; i < 6; i++) {
                txtp(76, 58 + 17 * i, 9.0f, 0xffc0c0c0, "%s", RL[i]);
                txtp(246, 58 + 17 * i, 9.0f, 0xffffffff, "%s", rv[i]);
            }
            txtp(322, 54, 8.0f, 0xffc0c0c0, "PLAYER RANK");
            if (place) txtpc(240, 157, 9.5f, 0xff00ffff, new_best ? "NEW BEST!   LEADERBOARD #%d" : "LEADERBOARD  #%d", place);
            else if (new_best) txtpc(240, 157, 9.5f, 0xff00ffff, "NEW BEST!");
            static const char *RM[3] = {"PLAY AGAIN", "SELECT ANOTHER SONG", "MAIN MENU"};
            for (int i = 0; i < 3; i++) txtpc(240, 172 + 24 * i, 12.0f, i == res_sel ? 0xff00ffff : 0xffffffff, "%s", RM[i]);
        }
        frame_swap();
    }

    audio_stop();
}

/* ---------- меню ---------- */
#define MAXT 512
typedef struct {
    char path[256];
    char name[64];
    char title[48];
    char artist[32];
    int dur, tags_done;
} Track;
static Track *tr;
static int ntr;

static void scan(const char *dir, int depth) {
    SceUID d = sceIoDopen(dir);
    if (d < 0) return;
    SceIoDirent e;
    memset(&e, 0, sizeof e);
    while (sceIoDread(d, &e) > 0 && ntr < MAXT) {
        if (e.d_name[0] != '.') {
            char p[256];
            snprintf(p, sizeof p, "%s/%s", dir, e.d_name);
            if (FIO_S_ISDIR(e.d_stat.st_mode)) {
                if (depth < 3) scan(p, depth + 1);
            } else {
                int n = strlen(e.d_name);
                if (n > 4 && (strcasecmp(e.d_name + n - 4, ".mp3") == 0 || strcasecmp(e.d_name + n - 4, ".wav") == 0)) {
                    Track *t = &tr[ntr];
                    memset(t, 0, sizeof *t);
                    strncpy(t->path, p, 255);
                    char tmp[256];
                    strncpy(tmp, e.d_name, 255);
                    tmp[255] = 0;
                    tmp[n - 4] = 0;
                    ascii_fold(tmp, t->name, sizeof t->name);
                    t->dur = -2;
                    ntr++;
                }
            }
        }
        memset(&e, 0, sizeof e);
    }
    sceIoDclose(d);
}
static int cmpt(const void *a, const void *b) {
    return strcasecmp(((const Track *)a)->name, ((const Track *)b)->name);
}

static void fill_meta(Track *t) {
    if (t->tags_done) return;
    t->tags_done = 1;
    read_tags(t->path, t->title, sizeof t->title, t->artist, sizeof t->artist);
    if (!t->title[0]) {
        char *sep = strstr(t->name, " - ");
        if (sep) {
            int n = (int)(sep - t->name);
            if (n > 31) n = 31;
            memcpy(t->artist, t->name, n);
            t->artist[n] = 0;
            strncpy(t->title, sep + 3, sizeof t->title - 1);
        } else strncpy(t->title, t->name, sizeof t->title - 1);
    }
    t->dur = track_duration(t->path);
}

static void launch_track(Track *t) {
    fill_meta(t);
    strncpy(last_path, t->path, 255); last_path[255] = 0;
    strncpy(last_name, t->name, 63); last_name[63] = 0;
    cfg_save();
    play(t->path, t->name, t->title, t->artist);
}

static void track_select(void) {
    tr = malloc(MAXT * sizeof(Track));
    ntr = 0;
    scan("ms0:/MUSIC", 0);
    if (ntr == 0) scan("ef0:/MUSIC", 0);
    qsort(tr, ntr, sizeof(Track), cmpt);
    int sel = 0, top = 0, rep = 0, stable = 0;
    const int ROWS = 22;
    fade_a = 255;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_CIRCLE) break;
        if (prev_on && a_done) preview_stop();
        int mv = 0;
        if (pressed & PSP_CTRL_DOWN) mv = 1, rep = 0;
        if (pressed & PSP_CTRL_UP) mv = -1, rep = 0;
        if (pad.Buttons & (PSP_CTRL_UP | PSP_CTRL_DOWN)) {
            if (++rep > 20 && rep % 3 == 0) mv = (pad.Buttons & PSP_CTRL_DOWN) ? 1 : -1;
        }
        if (pressed & PSP_CTRL_RTRIGGER) mv = 10;
        if (pressed & PSP_CTRL_LTRIGGER) mv = -10;
        if (pressed & PSP_CTRL_RIGHT) diff = (diff + 1) % 3;
        if (pressed & PSP_CTRL_LEFT) diff = (diff + 2) % 3;
        if (mv) stable = 0; else if (stable < 100) stable++;
        if (ntr) {
            sel += mv;
            if (sel < 0) sel = 0;
            if (sel >= ntr) sel = ntr - 1;
            if (sel < top) top = sel;
            if (sel >= top + ROWS) top = sel - ROWS + 1;
            if (stable == 8) fill_meta(&tr[sel]);
            if (pressed & PSP_CTRL_TRIANGLE) {
                if (prev_on && strcmp(prev_path, tr[sel].path) == 0) preview_stop();
                else preview_start(tr[sel].path, tr[sel].name);
            }
            if (pressed & PSP_CTRL_CROSS) {
                launch_track(&tr[sel]);
                if (quit_main) break;
                continue;
            }
        }
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        glass(4, 22, 304, 238, RGB(120, 80, 255));
        glass(310, 22, 476, 238, RGB(80, 200, 255));
        if (ntr) rrect(8, 31 + (sel - top) * 9, 300, 41 + (sel - top) * 9, 4, 0x70ffd000);
        for (int i = 0; i < 8; i++) {
            float h = prev_on ? live_band[i] * 50 : 4 + 3 * sinf((float)t * 2 + i);
            rect(322 + i * 18.0f, 232 - h, 322 + i * 18.0f + 14, 232, alpha(rainbow((float)t * 0.3f + i * 0.4f, 0.95f), 220));
        }
        frame_gu_end();
        txtpc(240, 6, 12.0f, 0xff00ffff, "SELECT MUSIC");
        if (!ntr) {
            txtc(20, 14, 0xff4040ff, "No mp3/wav found. Put files into ms0:/MUSIC");
        } else {
            for (int i = 0; i < ROWS && top + i < ntr; i++) {
                int k = top + i;
                txtp(12, 32 + i * 9, 8.0f, k == sel ? 0xff00ffff : 0xffffffff, "%.40s", tr[k].name);
            }
            Track *c = &tr[sel];
            if (c->tags_done) {
                txt(40, 4, 0xffc0c0c0, "TITLE");
                txt(40, 5, 0xff00ffff, "%.19s", c->title);
                txt(40, 6, 0xffc0c0c0, "ARTIST");
                txt(40, 7, 0xffffffff, "%.19s", c->artist[0] ? c->artist : "-");
                txt(40, 8, 0xffc0c0c0, "DURATION");
                if (c->dur >= 0) txt(40, 9, 0xffffffff, "%d:%02d", c->dur / 60, c->dur % 60);
                else txt(40, 9, 0xffffffff, "?");
            } else {
                txt(40, 4, 0xffc0c0c0, "TITLE");
                txt(40, 5, 0xff00ffff, "%.19s", c->name);
            }
            static int cs = -1, cd = -1, cm = -1, cb = 0, ctn = 0;
            static TE ctop[10];
            if (cs != sel || cd != diff || cm != mode) { cs = sel; cd = diff; cm = mode; cb = hs_get(hash_name(c->name)); ctn = top_get(hash_name(c->name), ctop); }
            txt(40, 11, 0xffc0c0c0, "DIFFICULTY  <LEFT/RIGHT>");
            txt(40, 12, 0xff80ff80, "< %s >", DN[diff]);
            txt(40, 14, 0xffc0c0c0, "MODE  %s", MN[mode]);
            txt(40, 15, 0xffc0c0c0, "BEST  %d", cb);
            txt(40, 16, 0xffc0c0c0, "TOP 3");
            for (int i = 0; i < 3; i++) {
                if (i < ctn) txt(40, 17 + i, 0xffffffff, "%d. %d  %c", i + 1, ctop[i].score, ctop[i].rank);
                else txt(40, 17 + i, 0xff606060, "%d. ---", i + 1);
            }
            if (prev_on && strcmp(prev_path, c->path) == 0) txt(40, 21, 0xff40d7ff, "* PREVIEW PLAYING *");
        }
        txtp(8, 242, 7.5f, 0xff80ff80, "UP / DOWN  browse     L / R  page     LEFT / RIGHT  difficulty");
        txtp(8, 254, 7.5f, 0xff80ff80, "TRIANGLE  preview     X  start     O  back");
        frame_swap();
    }
    cfg_save();
    free(tr);
    tr = NULL;
}

/* ---------- GAME MODES ---------- */
static void modes_screen(void) {
    static const char *MD[3] = {"Collect colors, match 3+ in the grid. Avoid gray blocks.",
                                "No gray blocks. Relax and ride the music.",
                                "One color only. Pure combo chase, no grid."};
    static const char *SD[3] = {"Balanced all-rounder.", "Fast and thin. Small hitbox.", "Slow and wide. Big hitbox."};
    static const char *DD[3] = {"Fewer blocks, relaxed.", "Standard block density.", "Dense blocks, fast reactions."};
    int sel = 0;
    fade_a = 255;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_CIRCLE) break;
        if (pressed & PSP_CTRL_UP) sel = (sel + 2) % 3;
        if (pressed & PSP_CTRL_DOWN) sel = (sel + 1) % 3;
        int dx = 0;
        if (pressed & PSP_CTRL_RIGHT) dx = 1;
        if (pressed & PSP_CTRL_LEFT) dx = -1;
        if (dx) {
            if (sel == 0) mode = (mode + dx + 3) % 3;
            if (sel == 1) ship_sel = (ship_sel + dx + 3) % 3;
            if (sel == 2) diff = (diff + dx + 3) % 3;
        }
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        rect(16, 44, 176, 46, alpha(rainbow((float)t, 0.95f), 255));
        for (int i = 0; i < 3; i++) btn(16, 72 + 32 * i, 300, 96 + 32 * i, i == sel, RGB(80, 220, 255));
        menu_ship(t);
        frame_gu_end();
        txtp(16, 18, 17.0f, 0xff00ffff, "GAME MODES");
        const char *lab[3] = {"MODE", "SHIP", "DIFFICULTY"};
        const char *val[3] = {MN[mode], SN[ship_sel], DN[diff]};
        for (int i = 0; i < 3; i++) {
            u32 col = i == sel ? 0xff00ffff : 0xffffffff;
            txtp(30, 72 + 32 * i + 7, 11.0f, col, "%s", lab[i]);
            txtp(150, 72 + 32 * i + 7, 11.0f, col, "< %s >", val[i]);
        }
        txtp(16, 190, 8.5f, 0xffc0c0c0, "%s", sel == 0 ? MD[mode] : sel == 1 ? SD[ship_sel] : DD[diff]);
        txtp(16, 255, 7.5f, 0xff80ff80, "UP / DOWN  select      LEFT / RIGHT  change      O  back");
        frame_swap();
    }
    cfg_save();
}

/* ---------- ГЛАВНОЕ МЕНЮ ---------- */
static void main_menu(void) {
    static const char *LB[5] = {"PLAY", "SELECT MUSIC", "GAME MODES", "SETTINGS", "EXIT"};
    int sel = 0;
    fade_a = 255;
    for (;;) {
        read_pad();
        if (prev_on && a_done) preview_stop();
        if (pressed & PSP_CTRL_UP) sel = (sel + 4) % 5;
        if (pressed & PSP_CTRL_DOWN) sel = (sel + 1) % 5;
        if (pressed & PSP_CTRL_CROSS) {
            if (sel == 0) {
                SceUID f = last_path[0] ? sceIoOpen(last_path, PSP_O_RDONLY, 0777) : -1;
                if (f >= 0) {
                    sceIoClose(f);
                    static Track lt;
                    memset(&lt, 0, sizeof lt);
                    strcpy(lt.path, last_path);
                    strcpy(lt.name, last_name);
                    launch_track(&lt);
                    quit_main = 0;
                } else { track_select(); quit_main = 0; }
            } else if (sel == 1) { track_select(); quit_main = 0; }
            else if (sel == 2) modes_screen();
            else if (sel == 3) settings_screen();
            else { preview_stop(); cfg_save(); sceKernelExitGame(); }
            fade_a = 255;
            continue;
        }
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        draw_viz(340, 130, t);
        for (int i = 0; i < 5; i++) btn(16, 72 + 32 * i, 176, 96 + 32 * i, i == sel, RGB(80, 220, 255));
        {
            V *wv = GMV(41);
            float amp = 3 + (prev_on ? live_band[0] : 0.3f) * 7;
            for (int i = 0; i <= 40; i++)
                wv[i] = (V){alpha(rainbow((float)t + i * 0.1f, 0.95f), 230), 16.0f + i * 4, 56 + sinf(i * 0.5f + (float)t * 3) * amp, 0};
            sceGuDrawArray(GU_LINE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 41, 0, wv);
        }
        frame_gu_end();
        txtp(18, 12, 22.0f, 0xff00ffff, "PSPSURF");
        txtp(20, 41, 7.5f, 0xff909090, "NEON  MUSIC  RUNNER");
        for (int i = 0; i < 5; i++) txtp(34, 72 + 32 * i + 7, 12.0f, i == sel ? 0xff00ffff : 0xffffffff, "%s", LB[i]);
        if (prev_on) txtpc(240, 242, 8.5f, 0xff40d7ff, "NOW PLAYING   %.34s", prev_name);
        else if (last_name[0]) txtpc(240, 242, 8.5f, 0xff909090, "LAST   %.40s", last_name);
        txtpc(240, 256, 7.5f, 0xff80ff80, "UP / DOWN  select        X  confirm");
        frame_swap();
    }
}

int main(int argc, char **argv) {
    if (argc > 0 && argv && argv[0]) {
        strncpy(hs_path, argv[0], 230);
        hs_path[230] = 0;
        char *sl = strrchr(hs_path, '/');
        if (sl) strcpy(sl + 1, "scores.bin");
        else strcpy(hs_path, "scores.bin");
    }
    strcpy(cfg_path, hs_path);
    {
        char *q = strrchr(cfg_path, '/');
        if (q) strcpy(q + 1, "settings.bin");
        else strcpy(cfg_path, "settings.bin");
    }
    strcpy(top_path, hs_path);
    {
        char *q2 = strrchr(top_path, '/');
        if (q2) strcpy(q2 + 1, "top10.bin");
        else strcpy(top_path, "top10.bin");
    }
    strcpy(cache_dir, hs_path);
    {
        char *q3 = strrchr(cache_dir, '/');
        if (q3) strcpy(q3 + 1, "cache");
        else strcpy(cache_dir, "cache");
    }
    setup_cb();
    scePowerSetClockFrequency(333, 333, 166);
    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    sceMp3InitResource();
    pspDebugScreenInit();
    pspDebugScreenEnableBackColor(0);
    gu_setup();
    font_init();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    cfg_load();
    main_menu();
    return 0;
}
