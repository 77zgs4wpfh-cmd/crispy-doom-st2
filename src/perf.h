// Timing build (cmake -DN3DS_TIMING=ON, 3DS only): exclusive time per part of a picture, kept in memory and written
// to sdmc:/3ds/crispy-doom/perf.txt by a thread of the lowest priority. Holding L at the start opens a menu with
// an automatic comparison of settings (doom/perf_bench.c). In every other build all of this is nothing.
#ifndef PERF_H
#define PERF_H
#ifdef N3DS_TIMING
#include "doomtype.h"
enum { P_OTHER, P_LOGIC, P_SNDPOS, P_WALLS, P_FLATS, P_SPRITES, P_WALLS2, P_FLATS2, P_SPRITES2, P_HUD, P_BOTTOMDRAW,
       P_COPY, P_MERGE, P_PALETTE, P_PALETTE2, P_BOTTOMPUT, P_VBLANK, P_WAITPRESENT, P_TICWAIT, P_GEOMETRY, P_TEXMAKE, P_LAYER, P_RECORD, P_GPUWAIT, P_COUNT };
void Perf_Init(void);               // program start
void Perf_Phase(const char *name);  // start-up: time since the last phase
void Perf_Begin(int id);            // only the game's thread is counted
void Perf_End(void);
void Perf_Tic(void);                // one game tic was run
void Perf_Picture(boolean stereo);  // a picture is finished
void Perf_Audio(uint64_t ticks, int bytes, int rate);
void Perf_Log(const char *f, ...) __attribute__((format(printf, 1, 2)));
void Perf_Flush(void);
extern boolean perf_bench;          // the automatic comparison (perf_bench.c)
extern float perf_stereo;           // <0: the slider; else this strength
extern boolean perf_nodraw;         // columns and spans are not written: geometry only
extern int perf_compose_core;       // 1: palette and scaling on core 1
extern volatile boolean perf_nomusic; // the OPL chip is not calculated
extern boolean perf_wad_on_card;       // the WAD is read lump by lump, as the Old 3DS does now
extern char perf_shot[32];             // the next picture is saved under this name
void N3DS_SetComposeCore(int on);
void Perf_ResetSums(void);
void Perf_Sums(const char *label);
void Bench_Run(void);
int  Perf_Menu(void);
extern int perf_choice;
extern volatile int perf_music_late;     // times the mixer had to wait for music that was not made yet
extern void (*perf_report)(void);       // more lines after the sums (the GPU's)
#else
#define Perf_Init() ((void) 0)
#define Perf_Phase(name) ((void) 0)
#define Perf_Begin(id) ((void) 0)
#define Perf_End() ((void) 0)
#define Perf_Tic() ((void) 0)
#define Perf_Picture(stereo) ((void) 0)
#define Perf_Audio(ticks, bytes, rate) ((void) 0)
#define Perf_Log(...) ((void) 0)
#define Perf_Flush() ((void) 0)
#define Perf_ResetSums() ((void) 0)
#define perf_bench false
#define perf_nodraw false
#define perf_nomusic false
#define perf_wad_on_card false
#define perf_compose_core 0
#define perf_choice 0
#endif
#endif
