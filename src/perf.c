// See perf.h.
#ifdef N3DS_TIMING
#include <unistd.h>
#include <3ds.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "perf.h"
#include "n3ds.h"

#define MS(t) ((double) (t) / (SYSCLOCK_ARM11 / 1000.0))
#ifndef PERF_BUILD
#define PERF_BUILD __DATE__ " " __TIME__
#endif
#define LOGFILE "sdmc:/3ds/crispy-doom/perf.txt"
static const char *const names[P_COUNT] = { "other", "logic", "sound pos", "walls", "flats", "sprites", "walls 2nd", "flats 2nd",
    "sprites 2nd", "hud", "bottom draw", "copy", "eye save+merge", "palette+scale", "palette 2nd", "bottom put", "vblank", "wait compose", "wait for tic", "GPU geometry", "make textures", "2D layer", "GPU commands", "wait for GPU" };
void (*perf_report)(void);
volatile int perf_music_late;

volatile boolean perf_nomusic; boolean perf_wad_on_card; char perf_shot[32]; boolean perf_bench; float perf_stereo = -1.0f; boolean perf_nodraw; int perf_compose_core; int perf_choice;
static void *main_tls; static u64 t0, last_phase;
static LightLock lock; static char buf[32768]; static size_t len;
static int stack[16], depth; static u64 mark, cur[P_COUNT];
typedef struct { u32 n, tics; u64 total, worst, part[P_COUNT]; } sums_t;
static sums_t sums[2]; static u64 frame_start; static u32 tics;
static volatile u64 audio_ticks; static volatile u32 audio_calls, audio_rate, audio_bytes;
extern char *fake_heap_start, *fake_heap_end;
static u64 sums_start, audio0; static u32 bytes0;

void Perf_Log(const char *f, ...)
{
    char b[600]; int n = snprintf(b, sizeof b, "[%8.2f] ", MS(svcGetSystemTick() - t0) / 1000.0);
    va_list a; va_start(a, f); vsnprintf(b + n, sizeof b - n, f, a); va_end(a);
    n = strlen(b); LightLock_Lock(&lock); if (len + n < sizeof buf) memcpy(buf + len, b, n), len += n; LightLock_Unlock(&lock);
}
void Perf_Flush(void)
{
    static LightLock fl; static boolean made; static char out[sizeof buf]; size_t n; FILE *f;
    if (!made) { LightLock_Init(&fl); made = true; }
    LightLock_Lock(&fl); LightLock_Lock(&lock); n = len; memcpy(out, buf, n); len = 0; LightLock_Unlock(&lock);
    if (n && (f = fopen(LOGFILE, "a"))) { fwrite(out, 1, n, f); fclose(f); }
    LightLock_Unlock(&fl);
}
static void Writer(void *a) { (void) a; for (;;) { svcSleepThread(2000000000LL); Perf_Flush(); } }

void Perf_Init(void)
{
    LightLock_Init(&lock); main_tls = getThreadLocalStorage(); t0 = last_phase = mark = svcGetSystemTick();
    {
        bool isnew = false; APT_CheckNew3DS(&isnew);
        void *l = linearAlloc(16); linearFree(l);
        Perf_Log("\n==== Crispy Doom timing build %s, %s ====\n", PERF_BUILD, isnew ? "New 3DS" : "Old 3DS");
        Perf_Log("memory: heap %lu K, linear free %lu K, free %lu K\n", (unsigned long) ((fake_heap_end - fake_heap_start) >> 10), (unsigned long) (linearSpaceFree() >> 10), (unsigned long) (osGetMemRegionFree(MEMREGION_APPLICATION) >> 10));
    }
    threadCreate(Writer, NULL, 8192, 0x3F, 0, true);
}
void Perf_Phase(const char *name)
{
    u64 now = svcGetSystemTick(); Perf_Log("start-up: %-28s %8.0f ms\n", name, MS(now - last_phase)); last_phase = now;
}
void Perf_Begin(int id)
{
    u64 now;
    if (getThreadLocalStorage() != main_tls) return;
    now = svcGetSystemTick(); cur[stack[depth]] += now - mark; mark = now; if (depth < 15) stack[++depth] = id;
}
void Perf_End(void)
{
    u64 now;
    if (getThreadLocalStorage() != main_tls) return;
    now = svcGetSystemTick(); cur[stack[depth]] += now - mark; mark = now; if (depth > 0) --depth;
}
// Which run to make: sdmc:/3ds/crispy-doom/perf-auto.txt (emulator), or a menu.
int Perf_Menu(void)
{
    static const char *const items[] = { "Automatic comparison (hands off)", "Play as the game is now", "Play without music" };
    int at = 0, i; FILE *f = fopen("sdmc:/3ds/crispy-doom/perf-auto.txt", "r");
    if (f) { if (fscanf(f, "%d", &perf_choice) != 1) perf_choice = 1; fclose(f); }
    else if ((hidScanInput(), hidKeysHeld() & KEY_L) == 0 && access("sdmc:/3ds/crispy-doom/perf-menutest.txt", F_OK) != 0) { perf_choice = 0; perf_wad_on_card = false; Perf_Log("playing\n"); return -1; }
    else
    {
        FILE *mt = fopen("sdmc:/3ds/crispy-doom/perf-menutest.txt", "r"); const boolean menutest = mt != NULL; int frames = 0; PrintConsole *c; boolean draw = true; if (mt) fclose(mt); gfxInitDefault(); c = consoleInit(GFX_BOTTOM, NULL); (void) c;
        for (; aptMainLoop(); gspWaitForVBlank())
        {
            u32 k;
            if (draw)
            {
                N3DS_ConsolePrintf("\x1b[2J\x1b[1;1H\n CRISPY DOOM: TIMING RUNS\n %s\n\n", PERF_BUILD);
                for (i = 0; i < 3; ++i) N3DS_ConsolePrintf(" %s %d %s\n\n", i == at ? ">" : " ", i + 1, items[i]);
                N3DS_ConsolePrintf("\n Run 1 closes the game when finished.\n\n A: start    START: leave\n\n Results: /3ds/crispy-doom/perf.txt\n");
                draw = false;
            }
            hidScanInput(); k = hidKeysDown();
            if (menutest && ++frames == 60)   // emulator only: the menu's picture is saved, then A on the third run
            {
                FILE *m = fopen("sdmc:/3ds/crispy-doom/menu.raw", "wb"); if (m) { fwrite(gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL), 2, 240 * 320, m); fclose(m); }
                at = 2; k = KEY_A;
            }
            if (k & KEY_DOWN) at = (at + 1) % 3, draw = true;
            if (k & KEY_UP) at = (at + 2) % 3, draw = true;
            if (k & KEY_START) { gfxExit(); return 0; }
            if (k & KEY_A) { perf_choice = at + 1; break; }
        }
        gfxExit();
    }
    // 5 (emulator only): the comparison with 800x400 too; 6: the comparison with the WAD left on the card.
    perf_bench = perf_choice == 1 || perf_choice >= 5; perf_wad_on_card = perf_choice == 2 || perf_choice == 6; perf_nomusic = perf_choice == 3;
    Perf_Log("RUN %d%s%s%s\n", perf_choice, perf_bench ? " automatic comparison" : " play", perf_wad_on_card ? ", WAD on the card" : ", WAD in memory", perf_nomusic ? ", no music" : "");
    Perf_Phase("menu"); return perf_choice;
}
void Perf_Tic(void) { tics++; }
void Perf_Audio(uint64_t t, int bytes, int rate) { audio_ticks += t; audio_calls++; audio_bytes += bytes; audio_rate = rate; }

void Perf_ResetSums(void)
{
    u64 now = svcGetSystemTick();
    memset(sums, 0, sizeof sums); memset(cur, 0, sizeof cur); mark = frame_start = sums_start = now; tics = 0; audio0 = audio_ticks; bytes0 = audio_bytes;
}
void Perf_Sums(const char *label)
{
    int k, i; double wall = MS(svcGetSystemTick() - sums_start);
    for (k = 0; k < 2; ++k)
    {
        const sums_t *s = &sums[k]; double all, work, logic; char line[520]; int n = 0;
        if (!s->n) continue;
        all = MS(s->total) / s->n; work = all - MS(s->part[P_VBLANK] + s->part[P_TICWAIT] + s->part[P_LOGIC] + s->part[P_SNDPOS] + s->part[P_GPUWAIT]) / s->n;
        logic = s->tics ? MS(s->part[P_LOGIC] + s->part[P_SNDPOS]) / s->tics : 0.0;   /* 35 tics a second, whatever the picture rate */
        Perf_Log("%s | %s | drawing %.1f ms a picture, logic %.2f ms a tic: %s%.1f pictures/s | measured %lu pictures, %.1f a second, worst %.0f ms, %lu tics\n", label, k ? "3D" : "2D",
                 work, logic, logic >= 28.5 ? "the game logic alone is too slow: " : "room for ", logic >= 28.5 ? 0.0 : (1000.0 - 35.0 * logic) / work, (unsigned long) s->n, 1000.0 / all, MS(s->worst), (unsigned long) s->tics);
        for (i = 0; i < P_COUNT; ++i) if (s->part[i]) n += snprintf(line + n, sizeof line - n, " %s %.2f;", names[i], MS(s->part[i]) / s->n);
        Perf_Log("    ms:%s\n", line);
    }
    if (perf_report) perf_report();
    if (perf_music_late) { Perf_Log("    music came late %d times\n", perf_music_late); perf_music_late = 0; }
    if (audio_rate) Perf_Log("    sound thread: in the music chip %.0f %% of the time; %.2f s of sound made in %.2f s\n",
                 100.0 * MS(audio_ticks - audio0) / wall, (audio_bytes - bytes0) / 4.0 / audio_rate, wall / 1000.0);
}
void Perf_Picture(boolean stereo)
{
    u64 now = svcGetSystemTick(); sums_t *s = &sums[stereo ? 1 : 0]; int i; static u64 window;
    cur[stack[depth]] += now - mark; mark = now;
    s->n++; s->tics += tics; tics = 0; s->total += now - frame_start; if (now - frame_start > s->worst) s->worst = now - frame_start;
    for (i = 0; i < P_COUNT; ++i) s->part[i] += cur[i];
    memset(cur, 0, sizeof cur); frame_start = now;
    if (!perf_bench && now - window > 10ULL * SYSCLOCK_ARM11)
    {
        char l[48];
        if (window) { snprintf(l, sizeof l, "play, slider %.2f", osGet3DSliderState()); Perf_Sums(l);
            Perf_Log("    free: heap %lu K, linear %lu K\n", (unsigned long) (((u32) (fake_heap_end - fake_heap_start) - mallinfo().uordblks) >> 10), (unsigned long) (linearSpaceFree() >> 10)); }
        Perf_ResetSums(); window = now;
    }
}
#endif
