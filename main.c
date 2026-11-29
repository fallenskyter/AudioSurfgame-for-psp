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
static void frame_gu_end(void) {
    sceGuFinish();
    sceGuSync(0, 0);
    pspDebugScreenSetOffset(draw_off);
}
static void frame_swap(void) {
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
    draw_off = draw_off ? 0 : FRAME_SIZE;
}

static void txt(int x, int y, u32 col, const char *fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    pspDebugScreenSetXY(x, y);
    pspDebugScreenSetTextColor(col);
    pspDebugScreenPuts(b);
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
    /* весь файл в память: никаких задержек карты памяти при игре */
    if (!(cmem && csize == mp3size && strcmp(cpath, path) == 0)) {
        free(cmem);
        cmem = (unsigned char *)malloc(mp3size);
        if (cmem) {
            int got = 0;
            while (got < mp3size) {
                int want = mp3size - got > 262144 ? 262144 : mp3size - got;
                int r = sceIoRead(mp3fd, cmem + got, want);
                if (r <= 0) break;
                got += r;
            }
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

    SceMp3InitArg a;
    memset(&a, 0, sizeof a);
    a.mp3StreamStart = start;
    a.mp3StreamEnd = mp3size;
    a.mp3Buf = mp3buf;
    a.mp3BufSize = sizeof mp3buf;
    a.pcmBuf = pcmbuf;
    a.pcmBufSize = sizeof pcmbuf;
    mp3h = sceMp3ReserveMp3Handle(&a);
    if (mp3h < 0) { sceIoClose(mp3fd); mp3fd = -1; return -2; }
    mp3_fill();
    if (sceMp3Init(mp3h) < 0) {
        sceMp3ReleaseMp3Handle(mp3h); mp3h = -1;
        sceIoClose(mp3fd); mp3fd = -1;
        return -3;
    }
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
}
/* возвращает число сэмпл-фреймов, 0 = конец */
static int mp3_decode(short **out) {
    if (sceMp3CheckStreamDataNeeded(mp3h) > 0) mp3_fill();
    int bytes = sceMp3Decode(mp3h, out);
    if (bytes <= 0) return 0;
    return bytes / (2 * mp3ch);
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
static float *bandA;      /* 8 полос эквалайзера на окно */
static int theme;         /* фон конкретной песни */
static float theme_h, curve_ph1, curve_ph2;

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
    return -HILL * idx_f(intA, t) + 4.5f * sinf((float)t * 0.55f + curve_ph2) + 1.8f * sinf((float)t * 1.1f + curve_ph1);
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
    txt(22, 10, 0xff00ffff, "ANALYZING TRACK...");
    txt(5, 13, 0xffffffff, "%.50s", title);
    txt(27, 20, 0xffffffff, "%d%%", pct);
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

static int load_track(const char *path, const char *title) {
    if (mp3_open(path) < 0) return -1;
    int cap = 8192, n = 0;
    float *e = malloc(cap * 4), *l = malloc(cap * 4), *h = malloc(cap * 4);
    double aE = 0, aL = 0, aH = 0;
    int cnt = 0, lastpct = -1, calls = 0;
    float lp = 0, prev = 0;
    arate = mp3rate;
    float *bn = malloc(cap * 8 * 4);
    float bk[7], blp[7] = {0}, bacc[8] = {0}, dsum = 0;
    {
        static const float fcs[7] = {50, 110, 230, 450, 900, 1800, 3600};
        for (int b = 0; b < 7; b++) bk[b] = 1.0f - expf(-6.2832f * fcs[b] / (arate / 4.0f));
    }
    draw_progress(title, 0);
    for (;;) {
        short *p;
        int fr = mp3_decode(&p);
        if (fr <= 0) break;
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
            if (pct != lastpct) { lastpct = pct; draw_progress(title, pct); }
        }
    }
    mp3_close();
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
    free(l); free(h); free(fl); free(fh); free(f);
    if (nblk < 8) return -3;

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
        r_r = rr + n;
        unsigned before = tot;
        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, out);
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
    d_done = 0; a_done = 0; a_quit = 0; a_samples = 0; a_first = 0;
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

static void draw_game(double now, float sx, int chk) {
    const int fl = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D;
    int indrop = (now >= drop_start && now < drop_end);
    float en = idx_f(envN, now);
    float inow = idx_f(intA, now);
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
    if (indrop) {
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
        int a = 80 + (int)(100 * (0.5f + 0.5f * sinf((float)now * 2 + i)));
        rect(x, y, x + 2, y + 2, alpha(RGB(255, 255, 255), a));
    }
    draw_theme(now, indrop);

    sceGumMatrixMode(GU_PROJECTION);
    sceGumLoadIdentity();
    sceGumPerspective(60.0f + 8.0f * odk, (float)SCR_W / SCR_H, 0.5f, 90.0f);
    sceGumMatrixMode(GU_VIEW);
    sceGumLoadIdentity();
    ScePspFVector3 eye = {shx * 0.5f + sinf((float)now * 70) * 0.08f * shake, hgt(now) + 2.4f + cosf((float)now * 83) * 0.06f * shake, 4.5f};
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
        rc = shade(rc, 0.65f + 0.5f * eb);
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
    rect(4, 4, 168, 38, 0x90000000);
    rect(4, 38, 236, 76, 0x90000000);
    {
        const int NG = 76;
        V *gv2 = (V *)sceGuGetMemory(NG * sizeof(V));
        int pos = (int)(75 * (now > 0 ? now / duration : 0));
        if (pos > 75) pos = 75;
        for (int i = 0; i < NG; i++) {
            double tt = duration * i / 75.0;
            gv2[i] = (V){0xa0ffffff, 8.0f + i * 2.0f, 34 - idx_f(intA, tt) * 24, 0};
        }
        sceGuDrawArray(GU_LINE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, NG, 0, gv2);
        if (pos >= 1) {
            V *g3 = (V *)sceGuGetMemory((pos + 1) * sizeof(V));
            for (int i = 0; i <= pos; i++) { g3[i] = gv2[i]; g3[i].c = ramp(idx_f(intA, duration * i / 75.0)); }
            sceGuDrawArray(GU_LINE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, pos + 1, 0, g3);
        }
        rect(8.0f + pos * 2.0f, 5, 10.0f + pos * 2.0f, 37, ramp(inow));
    }
    rect(0, 0, SCR_W, SCR_H, ((u32)(en * en * 22) << 24) | 0x00ffffffu);
    if (next_drop < ndrops) {
        double tb = drops[next_drop];
        if (now > tb - 1.0 && now < tb)
            rect(0, 0, SCR_W, SCR_H, ((u32)((now - (tb - 1.0)) * 110) << 24) | 0x00ffffffu);
    }
    if (indrop) {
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
static void reset_run(void) {
    memset(grid, 0, sizeof grid);
    memset(gh, 0, sizeof gh);
    score = combo = maxcombo = hits = grays = missed = colored_total = 0;
    flash_until = hit_until = 0;
    drop_start = drop_end = -100;
    burst_t0 = -100;
    od_until = perfect_until = magnet_until = -100;
    for (int i = 0; i < NLANES; i++) glow_t[i] = -100;
    perfects = 0;
    g_bank = 0;
    next_drop = 0;
    shake = 0;
    memset(parts, 0, sizeof parts);
}

static void play(const char *path, const char *title) {
    reset_run();
    u32 th = hash_name(title);
    int best = hs_get(th), new_best = 0;

    if (load_track(path, title) < 0) {
        for (;;) {
            read_pad();
            frame_begin(); bg(0xff200000, 0xff400000); frame_gu_end();
            txt(10, 14, 0xff4040ff, "CAN'T LOAD TRACK (bad/short mp3?)");
            txt(10, 16, 0xffffffff, "Press O to go back");
            frame_swap();
            if (pressed & PSP_CTRL_CIRCLE) return;
        }
    }
    for (int i = 0; i < nblk; i++) if (!blk[i].gray) colored_total++;

    if (mp3_open(path) < 0) return;
    a_quit = 0; a_paused = 0; a_done = 0; a_samples = 0; a_stamp = 0;
    int started = 0, paused = 0, chk = 0, finished = 0;
    float sx = LC;
    double lastt = -PREROLL, now = -PREROLL;
    unsigned t0 = sceKernelGetSystemTimeLow(), tprev = t0;

    for (;;) {
        read_pad();
        unsigned tn = sceKernelGetSystemTimeLow();
        float dt = (tn - tprev) / 1e6f;
        tprev = tn;
        if (dt > 0.05f) dt = 0.05f;

        if (!finished && started && (pressed & PSP_CTRL_START)) {
            paused = !paused;
            a_paused = paused;
            if (!paused) a_stamp = sceKernelGetSystemTimeLow();
        }
        if (paused && (pressed & PSP_CTRL_SQUARE)) {
            /* рестарт трека без повторного анализа */
            audio_stop();
            if (mp3_open(path) < 0) break;
            reset_run();
            for (int i = 0; i < nblk; i++) { blk[i].done = 0; if (!blk[i].gray) colored_total++; }
            started = 0; paused = 0; finished = 0; chk = 0; new_best = 0;
            sx = LC; lastt = -PREROLL; now = -PREROLL;
            a_paused = 0; a_done = 0; a_stamp = 0; a_samples = 0;
            t0 = sceKernelGetSystemTimeLow(); tprev = t0;
            continue;
        }
        if (paused && (pressed & PSP_CTRL_CIRCLE)) break;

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
                }
            }
            if (a_done && started) {
                finished = 1;
                if (score > best) { best = score; new_best = 1; hs_set(th, score); }
            }
        }

        frame_begin();
        draw_game(now, sx, chk);
        if (finished) rect(0, 0, SCR_W, SCR_H, 0xa0000000);
        frame_gu_end();

        txt(1, 5, 0xffffffff, "%.28s", title);
        txt(1, 6, 0xff00ffff, "SCORE %d", score);
        txt(1, 7, 0xff80ff80, "x%d  COMBO %d", mult(), combo);
        txt(1, 8, 0xffc0c0c0, "BEST %d [%s/%s]", best, DN[diff], MN[mode]);
        if (now < perfect_until) txt(26, 22, 0xff00ffff, "PERFECT!");
        if (now < magnet_until) txt(25, 10, 0xff40d7ff, "MAGNET %.1f", magnet_until - now);
        if (now < od_until && ((int)(now * 6) & 1)) txt(20, 12, 0xff40ffff, "** OVERDRIVE x2 **");
        if (!started) txt(24, 15, 0xff00ffff, "GET READY!");
        if (paused) {
            txt(26, 14, 0xff00ffff, "PAUSED");
            txt(14, 16, 0xffffffff, "START: resume   SQUARE: restart   O: quit");
        }
        if (finished) {
            int tot = colored_total ? colored_total : 1;
            txt(16, 10, 0xff00ffff, "TRACK COMPLETE!");
            txt(16, 12, 0xffffffff, "Score:      %d", score);
            txt(16, 13, 0xffffffff, "Collected:  %d / %d (%d%%)", hits, colored_total, hits * 100 / tot);
            txt(16, 14, 0xffffffff, "Max combo:  %d", maxcombo);
            txt(16, 15, 0xffffffff, "Gray: %d   Perfect: %d", grays, perfects);
            {
                int pc = hits * 100 / tot;
                char rk = pc >= 95 ? 'S' : pc >= 85 ? 'A' : pc >= 70 ? 'B' : pc >= 50 ? 'C' : 'D';
                txt(16, 17, 0xff80ffff, "RANK: %c", rk);
            }
            if (new_best) txt(16, 16, 0xff00ffff, "*** NEW BEST! ***");
            txt(16, 18, 0xff80ff80, "Press X to continue");
            if (pressed & PSP_CTRL_CROSS) break;
        }
        frame_swap();
    }

    audio_stop();
}

/* ---------- меню ---------- */
#define MAXT 512
typedef struct { char path[256]; char name[64]; } Track;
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
                if (n > 4 && strcasecmp(e.d_name + n - 4, ".mp3") == 0) {
                    strncpy(tr[ntr].path, p, 255);
                    tr[ntr].path[255] = 0;
                    strncpy(tr[ntr].name, e.d_name, 63);
                    tr[ntr].name[63] = 0;
                    tr[ntr].name[n - 4 < 63 ? n - 4 : 63] = 0;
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

/* ---------- настройки ---------- */
typedef struct { u32 magic; int sync_ms, ship, mode, diff; } Cfg;
#define CFG_MAGIC 0x50535346u
static char cfg_path[256] = "ms0:/PSP/GAME/PSPSurf/settings.bin";
static void cfg_save(void) {
    Cfg c = {CFG_MAGIC, sync_ms, ship_sel, mode, diff};
    SceUID f = sceIoOpen(cfg_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f >= 0) { sceIoWrite(f, &c, sizeof c); sceIoClose(f); }
}
static void cfg_load(void) {
    Cfg c;
    SceUID f = sceIoOpen(cfg_path, PSP_O_RDONLY, 0777);
    if (f < 0) return;
    int r = sceIoRead(f, &c, sizeof c);
    sceIoClose(f);
    if (r != (int)sizeof c || c.magic != CFG_MAGIC) return;
    sync_ms = c.sync_ms < -300 ? -300 : (c.sync_ms > 300 ? 300 : c.sync_ms);
    ship_sel = (c.ship >= 0 && c.ship < 3) ? c.ship : 0;
    mode = (c.mode >= 0 && c.mode < 3) ? c.mode : 0;
    diff = (c.diff >= 0 && c.diff < 3) ? c.diff : 1;
}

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

static void track_select(void) {
    tr = malloc(MAXT * sizeof(Track));
    ntr = 0;
    scan("ms0:/MUSIC", 0);
    if (ntr == 0) scan("ef0:/MUSIC", 0);
    qsort(tr, ntr, sizeof(Track), cmpt);
    int sel = 0, top = 0, rep = 0;
    const int ROWS = 20;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_CIRCLE) break;
        int mv = 0;
        if (pressed & PSP_CTRL_DOWN) mv = 1, rep = 0;
        if (pressed & PSP_CTRL_UP) mv = -1, rep = 0;
        if (pad.Buttons & (PSP_CTRL_UP | PSP_CTRL_DOWN)) {
            if (++rep > 20 && rep % 3 == 0) mv = (pad.Buttons & PSP_CTRL_DOWN) ? 1 : -1;
        }
        if (pressed & PSP_CTRL_RTRIGGER) mv = 10;
        if (pressed & PSP_CTRL_LTRIGGER) mv = -10;
        if (ntr) {
            sel += mv;
            if (sel < 0) sel = 0;
            if (sel >= ntr) sel = ntr - 1;
            if (sel < top) top = sel;
            if (sel >= top + ROWS) top = sel - ROWS + 1;
            if (pressed & PSP_CTRL_CROSS) {
                play(tr[sel].path, tr[sel].name);
                prevb = pad.Buttons;
                continue;
            }
        }
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        frame_gu_end();
        txt(22, 1, 0xff00ffff, "SELECT TRACK");
        txt(2, 2, 0xffc0c0c0, "Mode: %s   Difficulty: %s", MN[mode], DN[diff]);
        if (!ntr) {
            txt(8, 12, 0xff4040ff, "No mp3 found. Put files into ms0:/MUSIC");
        } else {
            for (int i = 0; i < ROWS && top + i < ntr; i++) {
                int k = top + i;
                int sl = (k == sel);
                txt(2, 4 + i, sl ? 0xff00ffff : 0xffffffff, "%s %.52s", sl ? ">" : " ", tr[k].name);
            }
            static int cs = -1, cd = -1, cm = -1, cb = 0;
            if (cs != sel || cd != diff || cm != mode) { cs = sel; cd = diff; cm = mode; cb = hs_get(hash_name(tr[sel].name)); }
            txt(2, 27, 0xffc0c0c0, "Best: %d", cb);
        }
        txt(1, 32, 0xff80ff80, "UP/DOWN L/R: select   X: play   O: back");
        frame_swap();
    }
    free(tr);
    tr = NULL;
}

static void main_menu(void) {
    static const char *MD[3] = {"Collect colors, match 3+ in the grid. Avoid gray blocks.",
                                "No gray blocks. Relax and ride the music.",
                                "One color only. Pure combo chase, no grid."};
    static const char *SD[3] = {"Balanced all-rounder.", "Fast and thin. Small hitbox.", "Slow and wide. Big hitbox."};
    int sel = 0, hold = 0, dirty = 0;
    for (;;) {
        read_pad();
        if (pressed & PSP_CTRL_UP) sel = (sel + 5) % 6;
        if (pressed & PSP_CTRL_DOWN) sel = (sel + 1) % 6;
        int dx = 0;
        if (pressed & PSP_CTRL_RIGHT) dx = 1;
        if (pressed & PSP_CTRL_LEFT) dx = -1;
        if (pad.Buttons & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
            if (++hold > 20 && hold % 2 == 0 && sel == 4) dx = (pad.Buttons & PSP_CTRL_RIGHT) ? 1 : -1;
        } else hold = 0;
        if (dx) {
            if (sel == 1) mode = (mode + dx + 3) % 3;
            if (sel == 2) ship_sel = (ship_sel + dx + 3) % 3;
            if (sel == 3) diff = (diff + dx + 3) % 3;
            if (sel == 4) { sync_ms += dx * 5; if (sync_ms > 300) sync_ms = 300; if (sync_ms < -300) sync_ms = -300; }
            dirty = 1;
        }
        if (dirty && !(pad.Buttons & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) { cfg_save(); dirty = 0; }
        if (pressed & PSP_CTRL_CROSS) {
            if (sel == 0) { track_select(); prevb = pad.Buttons; continue; }
            if (sel == 5) { cfg_save(); sceKernelExitGame(); }
        }
        double t = (double)(sceKernelGetSystemTimeLow() & 0xffffff) / 1e6;
        frame_begin();
        bg(0xff200608, 0xff100010);
        menu_bg();
        menu_ship(t);
        frame_gu_end();
        txt(4, 2, 0xff00ffff, "P S P S U R F");
        txt(4, 3, 0xff808080, "neon music runner");
        char val[48];
        for (int i = 0; i < 6; i++) {
            const char *lab = i == 0 ? "PLAY" : i == 1 ? "MODE" : i == 2 ? "SHIP" : i == 3 ? "DIFFICULTY" : i == 4 ? "AUDIO SYNC" : "QUIT";
            val[0] = 0;
            if (i == 1) snprintf(val, sizeof val, "< %s >", MN[mode]);
            if (i == 2) snprintf(val, sizeof val, "< %s >", SN[ship_sel]);
            if (i == 3) snprintf(val, sizeof val, "< %s >", DN[diff]);
            if (i == 4) snprintf(val, sizeof val, "< %+d ms >", sync_ms);
            txt(4, 8 + i * 2, i == sel ? 0xff00ffff : 0xffffffff, "%s %-11s %s", i == sel ? ">" : " ", lab, val);
        }
        if (sel == 1) txt(4, 22, 0xffc0c0c0, "%s", MD[mode]);
        if (sel == 2) txt(4, 22, 0xffc0c0c0, "%s", SD[ship_sel]);
        if (sel == 4) {
            txt(4, 22, 0xffc0c0c0, "Blocks arrive BEFORE the beat: lower.");
            txt(4, 23, 0xffc0c0c0, "Blocks arrive AFTER the beat: raise.");
        }
        txt(1, 32, 0xff80ff80, "UP/DOWN: select   LEFT/RIGHT: change   X: confirm");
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
    setup_cb();
    scePowerSetClockFrequency(333, 333, 166);
    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    sceMp3InitResource();
    pspDebugScreenInit();
    pspDebugScreenEnableBackColor(0);
    gu_setup();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    cfg_load();
    main_menu();
    return 0;
}
