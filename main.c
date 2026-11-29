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

#define BUF_W 512
#define SCR_W 480
#define SCR_H 272
#define FRAME_SIZE (BUF_W * SCR_H * 4)

/* ---------- настройки геймплея ---------- */
#define WIN        1024     /* окно анализа в сэмплах */
#define SPEED      14.0f    /* юниты/сек */
#define LW         1.2f     /* ширина полосы */
#define NLANES     5
#define VIS        5.0f     /* сколько секунд трассы видно вперёд */
#define HILL       6.0f     /* высота горок */
#define SHIP_SPD   8.0f     /* полос/сек */
#define PREROLL    2.5      /* секунд перед стартом музыки */
#define SYNC_OFFSET 0.0     /* подкрути, если блоки не попадают в бит (сек) */
#define GC 5
#define GR 7

typedef unsigned int u32;
typedef unsigned char u8;
typedef struct { u32 c; float x, y, z; } V;
typedef struct { float x, y, z; } P;
typedef struct { float t; float r; u8 col, lane, gray, done; } Blk;

#define RGB(r,g,b) (0xff000000u | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
static const u32 PAL[5] = {
    RGB(255, 50, 60), RGB(255, 170, 30), RGB(80, 230, 80), RGB(50, 200, 255), RGB(190, 80, 255)
};
#define GRAY RGB(130, 130, 130)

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

static int mp3_fill(void) {
    unsigned char *dst;
    int towrite, srcpos;
    if (sceMp3GetInfoToAddStreamData(mp3h, &dst, &towrite, &srcpos) < 0) return -1;
    sceIoLseek32(mp3fd, srcpos, PSP_SEEK_SET);
    int r = sceIoRead(mp3fd, dst, towrite);
    if (r < 0) return -1;
    sceMp3NotifyAddStreamData(mp3h, r);
    return r;
}

static int mp3_open(const char *path) {
    mp3fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (mp3fd < 0) return -1;
    mp3size = sceIoLseek32(mp3fd, 0, PSP_SEEK_END);
    sceIoLseek32(mp3fd, 0, PSP_SEEK_SET);
    unsigned char h[10];
    int start = 0;
    if (sceIoRead(mp3fd, h, 10) == 10 && h[0] == 'I' && h[1] == 'D' && h[2] == '3')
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
static float hgt(double t) { return -HILL * idx_f(intA, t); }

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
            if (++cnt == WIN) {
                if (n >= cap) {
                    cap *= 2;
                    e = realloc(e, cap * 4); l = realloc(l, cap * 4); h = realloc(h, cap * 4);
                }
                e[n] = sqrtf(aE / WIN); l[n] = sqrtf(aL / WIN); h[n] = sqrtf(aH / WIN);
                n++; cnt = 0; aE = aL = aH = 0;
            }
        }
        if ((++calls & 31) == 0 && mp3size > 0) {
            int pct = (int)((long long)sceIoLseek32(mp3fd, 0, PSP_SEEK_CUR) * 100 / mp3size);
            if (pct > 99) pct = 99;
            if (pct != lastpct) { lastpct = pct; draw_progress(title, pct); }
        }
    }
    mp3_close();
    if (n < 128) { free(e); free(l); free(h); return -2; }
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
    int lane = 2;
    float lastt = 0;
    for (int i = 0; i < nblk; i++) {
        Blk *k = &blk[i];
        int c = 0;
        for (int j = 0; j < 4; j++) if (k->r > q[j]) c = j + 1;
        k->col = c;
        float I = idx_f(intA, k->t);
        if (k->t > 4.0f && I > 0.45f && (int)(rnd() % 100) < (int)((I - 0.4f) * 60)) k->gray = 1;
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
    return 0;
}

/* ---------- аудио-поток ---------- */
static volatile int a_quit, a_paused, a_done;
static volatile unsigned a_samples, a_stamp;
static SceUID a_thid = -1;

static int audio_thread(SceSize args, void *argp) {
    static short out[1152 * 2 * 2] __attribute__((aligned(64)));
    int maxs = sceMp3GetMaxOutputSample(mp3h);
    if (maxs > 1152) maxs = 1152;
    int ch = sceAudioSRCChReserve(maxs, mp3rate, 2);
    if (ch < 0) { a_done = 1; return 0; }
    while (!a_quit) {
        if (a_paused) { sceKernelDelayThread(10000); continue; }
        short *p;
        int fr = mp3_decode(&p);
        if (fr <= 0) break;
        if (fr > maxs) fr = maxs;
        memset(out, 0, sizeof out);
        if (mp3ch == 2) memcpy(out, p, fr * 4);
        else for (int i = 0; i < fr; i++) out[2 * i] = out[2 * i + 1] = p[i];
        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, out);
        a_samples += fr;
        a_stamp = sceKernelGetSystemTimeLow();
    }
    sceAudioSRCChRelease();
    a_done = 1;
    return 0;
}

static double audio_time(void) {
    double t = (double)a_samples / mp3rate;
    if (a_samples > 0 && !a_paused) {
        double e = (double)(unsigned)(sceKernelGetSystemTimeLow() - a_stamp) / 1e6;
        if (e > 0.03) e = 0.03;
        t += e;
    }
    return t + SYNC_OFFSET;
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
    return h ^ ((u32)diff * 0x9e3779b9u);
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

static int mult(void) { int m = 1 + combo / 8; return m > 8 ? 8 : m; }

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

static void draw_game(double now, float sx, int chk) {
    float shx = (sx - 2) * LW;
    float shy = hgt(now) + 0.25f;

    int indrop = (now >= drop_start && now < drop_end);
    float en = idx_f(envN, now);
    u32 bt, bb;
    if (indrop) {
        int kk = (int)(now * 8);
        bt = shade(PAL[kk % 5], 0.35f);
        bb = shade(PAL[(kk + 2) % 5], 0.2f);
    } else {
        bt = RGB(10 + (int)(40 * en), 26, 58 + (int)(60 * en));
        bb = RGB(48 + (int)(40 * en), 20, 40 + (int)(30 * en));
    }
    bg(bt, bb);
    sceGuEnable(GU_DEPTH_TEST);
    sceGumMatrixMode(GU_PROJECTION);
    sceGumLoadIdentity();
    sceGumPerspective(60.0f, (float)SCR_W / SCR_H, 0.5f, 90.0f);
    sceGumMatrixMode(GU_VIEW);
    sceGumLoadIdentity();
    ScePspFVector3 eye = {shx * 0.5f + sinf((float)now * 70) * 0.08f * shake, hgt(now) + 2.4f + cosf((float)now * 83) * 0.06f * shake, 4.5f};
    ScePspFVector3 ctr = {shx * 0.4f, hgt(now + 12.0 / SPEED) + 0.2f, -12.0f};
    ScePspFVector3 up = {0, 1, 0};
    sceGumLookAt(&eye, &ctr, &up);
    sceGumMatrixMode(GU_MODEL);
    sceGumLoadIdentity();

    const int fl = GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D;

    /* трасса */
    const int NS = 57;
    double base = floor(now * 10) / 10 - 0.3;
    V *v = (V *)sceGuGetMemory(NS * 2 * sizeof(V));
    V *sl = (V *)sceGuGetMemory(NS * 2 * sizeof(V));
    V *sr = (V *)sceGuGetMemory(NS * 2 * sizeof(V));
    float hw = NLANES * LW * 0.5f;
    for (int i = 0; i < NS; i++) {
        double t = base + i * 0.1;
        float z = -(float)(t - now) * SPEED, y = hgt(t);
        float eb = idx_f(envN, t);
        u32 c = indrop ? rainbow((float)(now * 3.0 + t * 0.8), 0.6f + 0.4f * eb)
                       : tcol(idx_f(intA, t), eb);
        long kk = (long)floor(t * 10 + 0.5);
        if (kk % 5 == 0) c = shade(c, 1.6f);
        v[2 * i] = (V){c, -hw, y, z};
        v[2 * i + 1] = (V){c, hw, y, z};
        sl[2 * i] = (V){shade(c, 0.2f), -hw - 10, y - 1.5f, z};
        sl[2 * i + 1] = (V){shade(c, 0.6f), -hw, y, z};
        sr[2 * i] = (V){shade(c, 0.6f), hw, y, z};
        sr[2 * i + 1] = (V){shade(c, 0.2f), hw + 10, y - 1.5f, z};
    }
    sceGuDisable(GU_DEPTH_TEST);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, sl);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, sr);
    sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, v);

    /* линии полос */
    V *lv = (V *)sceGuGetMemory(NS * 2 * sizeof(V));
    for (int b = 0; b <= NLANES; b++) {
        float x = (b - NLANES * 0.5f) * LW;
        for (int i = 0; i < NS; i++) {
            double t = base + i * 0.1;
            float z = -(float)(t - now) * SPEED, y = hgt(t) + 0.02f;
            u32 c = 0xc0ffd0d0;
            lv[2 * i] = (V){c, x - 0.03f, y, z};
            lv[2 * i + 1] = (V){c, x + 0.03f, y, z};
        }
        sceGumDrawArray(GU_TRIANGLE_STRIP, fl, NS * 2, 0, lv);
    }

    /* блоки */
    sceGuEnable(GU_DEPTH_TEST);
    int cntb = 0;
    for (int j = chk; j < nblk && blk[j].t <= now + VIS; j++)
        if (!blk[j].done && blk[j].t > now - 0.3) cntb++;
    if (cntb) {
        V *bv = (V *)sceGuGetMemory(cntb * 30 * sizeof(V)), *w = bv;
        for (int j = chk; j < nblk && blk[j].t <= now + VIS; j++) {
            Blk *k = &blk[j];
            if (k->done || k->t <= now - 0.3) continue;
            float z = -(k->t - (float)now) * SPEED;
            float y = hgt(k->t);
            u32 c = k->gray ? GRAY : PAL[k->col];
            w = cube(w, (k->lane - 2) * LW, y, z, 0.45f, 0.5f, 0.45f, c);
        }
        sceGumDrawArray(GU_TRIANGLES, fl, cntb * 30, 0, bv);
    }

    /* частицы */
    {
        int np = 0;
        for (int i = 0; i < 64; i++) if (parts[i].life > 0) np++;
        if (np) {
            V *pv = (V *)sceGuGetMemory(np * 6 * sizeof(V)), *w = pv;
            for (int i = 0; i < 64; i++) {
                Part *p = &parts[i];
                if (p->life <= 0) continue;
                float s = 0.12f;
                w = quadv(w, p->c, (P){p->x - s, p->y - s, p->z}, (P){p->x + s, p->y - s, p->z},
                          (P){p->x + s, p->y + s, p->z}, (P){p->x - s, p->y + s, p->z});
            }
            sceGumDrawArray(GU_TRIANGLES, fl, np * 6, 0, pv);
        }
    }

    /* корабль */
    {
        V *sv = (V *)sceGuGetMemory(9 * sizeof(V)), *w = sv;
        u32 c = (now < hit_until) ? hit_col : RGB(230, 240, 255);
        P N = {shx, shy + 0.2f, -0.9f}, BL = {shx - 0.5f, shy, 0.5f}, BR = {shx + 0.5f, shy, 0.5f}, T = {shx, shy + 0.5f, 0.4f};
        w = tri(w, shade(c, .6f), N, BL, T);
        w = tri(w, shade(c, .85f), N, T, BR);
        w = tri(w, shade(c, .5f), BL, BR, T);
        sceGumDrawArray(GU_TRIANGLES, fl, 9, 0, sv);
    }

    /* 2D: сетка совпадений */
    float cs = 14, gx = SCR_W - GC * cs - 10, gy = SCR_H - 12;
    rect(gx - 3, gy - GR * cs - 3, gx + GC * cs + 3, gy + 3, 0x80000000);
    for (int c = 0; c < GC; c++)
        for (int r = 0; r < gh[c]; r++)
            rect(gx + c * cs + 1, gy - (r + 1) * cs + 1, gx + (c + 1) * cs - 1, gy - r * cs - 1, PAL[grid[c][r]]);
    /* прогресс песни */
    rect(0, 0, SCR_W, 4, 0x80000000);
    rect(0, 0, SCR_W * (float)(now > 0 ? now / duration : 0), 4, RGB(80, 230, 255));
    /* пульс на бит */
    rect(0, 0, SCR_W, SCR_H, ((u32)(en * en * 22) << 24) | 0x00ffffffu);
    /* нарастание перед дропом */
    if (next_drop < ndrops) {
        double tb = drops[next_drop];
        if (now > tb - 1.0 && now < tb)
            rect(0, 0, SCR_W, SCR_H, ((u32)((now - (tb - 1.0)) * 110) << 24) | 0x00ffffffu);
    }
    /* сам дроп: белая вспышка + мигание цветами палитры в ритм */
    if (indrop) {
        double el = now - drop_start;
        if (el < 0.3) rect(0, 0, SCR_W, SCR_H, ((u32)((1.0 - el / 0.3) * 255) << 24) | 0x00ffffffu);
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
static void play(const char *path, const char *title) {
    memset(grid, 0, sizeof grid);
    memset(gh, 0, sizeof gh);
    score = combo = maxcombo = hits = grays = missed = colored_total = 0;
    flash_until = hit_until = 0;
    drop_start = drop_end = -100;
    next_drop = 0;
    shake = 0;
    memset(parts, 0, sizeof parts);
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
    float sx = 2.0f;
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
        if (paused && (pressed & PSP_CTRL_CIRCLE)) break;

        if (!started) {
            double el = (double)(unsigned)(tn - t0) / 1e6;
            now = el - PREROLL;
            if (el >= PREROLL) {
                a_thid = sceKernelCreateThread("audio", audio_thread, 0x12, 0x10000, PSP_THREAD_ATTR_USER, NULL);
                if (a_thid >= 0) sceKernelStartThread(a_thid, 0, NULL);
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
            if (pad.Buttons & PSP_CTRL_LEFT) mv -= SHIP_SPD;
            if (pad.Buttons & PSP_CTRL_RIGHT) mv += SHIP_SPD;
            int ax = (int)pad.Lx - 128;
            if (abs(ax) > 20) mv += ax / 128.0f * SHIP_SPD;
            sx += mv * dt;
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
                if (k->done || fabs(k->t - now) > 0.06 || fabsf(sx - k->lane) > 0.65f) continue;
                k->done = 1;
                if (k->gray) {
                    grays++; combo = 0;
                    score -= 50; if (score < 0) score = 0;
                    flash_until = now + 0.2;
                    shake = 0.8f;
                    spawn((sx - 2) * LW, hgt(now) + 0.3f, 0, GRAY, 10);
                } else {
                    hits++; combo++;
                    if (combo > maxcombo) maxcombo = combo;
                    score += 100 * mult();
                    grid_add(k->lane, k->col);
                    hit_until = now + 0.15;
                    hit_col = PAL[k->col];
                    spawn((sx - 2) * LW, hgt(now) + 0.3f, 0, PAL[k->col], 6);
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

        txt(1, 1, 0xffffffff, "%.45s", title);
        txt(1, 2, 0xff00ffff, "SCORE %d", score);
        txt(1, 3, 0xff80ff80, "x%d  COMBO %d", mult(), combo);
        txt(1, 4, 0xffc0c0c0, "BEST %d  [%s]", best, DN[diff]);
        if (!started) txt(24, 15, 0xff00ffff, "GET READY!");
        if (paused) {
            txt(26, 14, 0xff00ffff, "PAUSED");
            txt(20, 16, 0xffffffff, "START: resume   O: quit");
        }
        if (finished) {
            int tot = colored_total ? colored_total : 1;
            txt(16, 10, 0xff00ffff, "TRACK COMPLETE!");
            txt(16, 12, 0xffffffff, "Score:      %d", score);
            txt(16, 13, 0xffffffff, "Collected:  %d / %d (%d%%)", hits, colored_total, hits * 100 / tot);
            txt(16, 14, 0xffffffff, "Max combo:  %d", maxcombo);
            txt(16, 15, 0xffffffff, "Gray hits:  %d", grays);
            if (new_best) txt(16, 16, 0xff00ffff, "*** NEW BEST! ***");
            txt(16, 18, 0xff80ff80, "Press X to continue");
            if (pressed & PSP_CTRL_CROSS) break;
        }
        frame_swap();
    }

    a_quit = 1;
    if (a_thid >= 0) {
        sceKernelWaitThreadEnd(a_thid, NULL);
        sceKernelDeleteThread(a_thid);
        a_thid = -1;
    }
    mp3_close();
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

static void menu(void) {
    tr = malloc(MAXT * sizeof(Track));
    ntr = 0;
    scan("ms0:/MUSIC", 0);
    if (ntr == 0) scan("ef0:/MUSIC", 0);
    qsort(tr, ntr, sizeof(Track), cmpt);
    int sel = 0, top = 0, rep = 0;
    const int ROWS = 20;
    for (;;) {
        read_pad();
        int mv = 0;
        if (pressed & PSP_CTRL_DOWN) mv = 1, rep = 0;
        if (pressed & PSP_CTRL_UP) mv = -1, rep = 0;
        if (pad.Buttons & (PSP_CTRL_UP | PSP_CTRL_DOWN)) {
            if (++rep > 20 && rep % 3 == 0) mv = (pad.Buttons & PSP_CTRL_DOWN) ? 1 : -1;
        }
        if (pressed & PSP_CTRL_RTRIGGER) mv = 10;
        if (pressed & PSP_CTRL_LTRIGGER) mv = -10;
        if (pressed & PSP_CTRL_SELECT) diff = (diff + 1) % 3;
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
        bg(0xff3a1a0a, 0xff601830);
        frame_gu_end();
        txt(22, 1, 0xff00ffff, "== P S P S U R F ==");
        if (!ntr) {
            txt(8, 12, 0xff4040ff, "No mp3 found. Put files into ms0:/MUSIC");
        } else {
            for (int i = 0; i < ROWS && top + i < ntr; i++) {
                int k = top + i;
                int s = (k == sel);
                txt(2, 4 + i, s ? 0xff00ffff : 0xffffffff, "%s %.52s", s ? ">" : " ", tr[k].name);
            }
        }
        if (ntr) {
            static int cs = -1, cd = -1, cb = 0;
            if (cs != sel || cd != diff) { cs = sel; cd = diff; cb = hs_get(hash_name(tr[sel].name)); }
            txt(2, 27, 0xffc0c0c0, "Best: %d", cb);
        }
        txt(2, 28, 0xff00ffff, "Difficulty: %s  (SELECT to change)", DN[diff]);
        txt(1, 32, 0xff80ff80, "UP/DOWN L/R: select   X: play   (in game) START: pause");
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
    menu();
    return 0;
}
