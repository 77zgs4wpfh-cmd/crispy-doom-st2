// The automatic comparison: the same pictures (the IWAD's own demos, every STEPth tic) drawn with each setting.
#ifdef N3DS_TIMING
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "../perf.h"
#include "../n3ds.h"
#include "crispy.h"
#include "d_loop.h"
#include "doomstat.h"
#include "g_game.h"
#include "am_map.h"
#include "i_system.h"
#include "m_argv.h"
#include "i_video.h"
#include "m_menu.h"
#include "p_local.h"
#include "f_wipe.h"
#include "doomkeys.h"
#include "am_map.h"
#include "m_menu.h"
#include "d_event.h"
#include "r_local.h"
#include "r_gpu.h"
#include "s_sound.h"
#include "v_video.h"

extern boolean D_Display(void); extern gamestate_t wipegamestate; extern int setblocks, setdetail; extern boolean setsizeneeded;
extern void AM_LevelInit(boolean);
extern void I_ReInitGraphics(int); extern void EnableLoadingDisk(void);

typedef struct { const char *label; float stereo; int detail, hires, wide, nodraw, nomusic, core, gpu, aa, large, bits16, bias, nearmip; } config_t;   // gpu: 1 smooth, 2 sharp; aa: anti-aliasing; large: enlarged textures
static const config_t configs[] = {
    { "2D no music",                0.0f, 0, 0, 1, 0, 1, 0 },
    { "3D no music",                0.6f, 0, 0, 1, 0, 1, 0 },
    { "2D no music, again",         0.0f, 0, 0, 1, 0, 1, 0 },
    { "2D low detail, no music",    0.0f, 1, 0, 1, 0, 1, 0 },
    { "3D low detail, no music",    0.6f, 1, 0, 1, 0, 1, 0 },
    { "2D 320 columns, no music",   0.0f, 0, 0, 0, 0, 1, 0 },
    { "3D 320 columns, no music",   0.6f, 0, 0, 0, 0, 1, 0 },
    { "2D without drawing pixels, no music", 0.0f, 0, 0, 1, 1, 1, 0 },
    { "3D without drawing pixels, no music", 0.6f, 0, 0, 1, 1, 1, 0 },
    { "2D palette on core 1, no music", 0.0f, 0, 0, 1, 0, 1, 1 },
    { "3D palette on core 1, no music", 0.6f, 0, 0, 1, 0, 1, 1 },
    { "2D as it is",                0.0f, 0, 0, 1, 0, 0, 0 },
    { "3D as it is",                0.6f, 0, 0, 1, 0, 0, 0 },
    { "2D 800x400, no music",       0.0f, 0, 1, 1, 0, 1, 0 },
    { "3D 800x400, no music",       0.6f, 0, 1, 1, 0, 1, 0 },
    { "GPU 2D smooth, no music",    0.0f, 0, 0, 1, 0, 1, 1, 1 },    // 15
    { "GPU 3D smooth, no music",    1.0f, 0, 0, 1, 0, 1, 1, 1 },
    { "GPU 2D sharp, no music",     0.0f, 0, 0, 1, 0, 1, 1, 2 },
    { "GPU 3D sharp, no music",     1.0f, 0, 0, 1, 0, 1, 1, 2 },
    { "software 2D, no music",      0.0f, 0, 0, 1, 0, 1, 1 },
    { "software 3D, no music",      1.0f, 0, 0, 1, 0, 1, 1 },
    { "GPU 2D smooth",              0.0f, 0, 0, 1, 0, 0, 1, 1 },
    { "GPU 3D smooth",              1.0f, 0, 0, 1, 0, 0, 1, 1 },
    { "GPU 2D plain",               0.0f, 0, 0, 1, 0, 1, 1, 1, 0, 0 },  // 23
    { "GPU 3D plain",               1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 0 },
    { "GPU 2D, AA 2x",              0.0f, 0, 0, 1, 0, 1, 1, 1, 1, 0 },
    { "GPU 3D, AA 2x",              1.0f, 0, 0, 1, 0, 1, 1, 1, 1, 0 },
    { "GPU 3D, AA 2x, enlarged",    1.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 0, -3 },
    { "GPU 2D, AA 2x, enlarged",    0.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 0, -3 },
    { "GPU 2D, AA 4x, enlarged",    0.0f, 0, 0, 1, 0, 1, 1, 1, 2, 1, 0, -3 },
    { "GPU 3D, no AA, enlarged, 32 bits, bias -0.75", 1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 1, 0, -3 }, // 30: as in the build before
    { "GPU 3D, no AA, enlarged, 16 bits, bias -0.75", 1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, -3 },
    { "GPU 3D, no AA, enlarged, 16 bits, bias 0",     1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 0 },
    { "GPU 3D, no AA, enlarged, 16 bits, bias 0, sizes not blended", 1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 0, 1 },
    { "GPU 3D, AA 2x, enlarged, 16 bits, bias 0",     1.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0 },
    { "GPU 2D, AA 2x, enlarged, 16 bits, bias 0",     0.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0 },
    { "GPU 2D, AA 4x, enlarged, 16 bits, bias 0",     0.0f, 0, 0, 1, 0, 1, 1, 1, 2, 1, 1, 0 },
    { "GPU 3D, no AA, original, 16 bits",             1.0f, 0, 0, 1, 0, 1, 1, 1, 0, 0, 2, 0 },
    { "GPU 3D, AA 2x, enlarged, sizes not blended",   1.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1 },   // 38: as in the game
    { "GPU 2D, AA 2x, enlarged, sizes not blended",   0.0f, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1 },
    { "GPU 2D, AA 4x, enlarged, sizes not blended",   0.0f, 0, 0, 1, 0, 1, 1, 1, 2, 1, 1, 0, 1 },
};
typedef struct { const char *label, *demo; int from, step, pictures; } scene_t;
static const scene_t scenes[] = {
    { "E1M1 start, standing", NULL, 20, 5, 20 },
    { "E1M5 demo1",           "demo1", 70, 12, 40 },
    { "E4M2 demo4",           "demo4", 70, 12, 40 },
};

static void Apply(const config_t *c)
{
    perf_stereo = c->stereo; perf_nodraw = c->nodraw; perf_nomusic = c->nomusic;
    N3DS_SetComposeCore(c->core); n3ds_renderer = c->gpu != 0; n3ds_filter = c->gpu != 2; n3ds_antialias = c->aa; n3ds_sharper = c->large; gr_16bit = c->bits16; gr_bias = c->bias; gr_nearmip = c->nearmip;
    if (crispy->hires != c->hires || (crispy->widescreen != 0) != c->wide)
    {
        crispy->hires = c->hires; crispy->widescreen = c->wide;
        I_ReInitGraphics(REINIT_FRAMEBUFFERS | REINIT_TEXTURES | REINIT_ASPECTRATIO);
        EnableLoadingDisk();
    }
    screenblocks = setblocks = 11; detailLevel = setdetail = c->detail; setsizeneeded = true;
}
static void OneTic(void)
{
    const int old = gametic;
    crispy->uncapped = 0; Perf_Begin(P_TICWAIT); while (gametic == old) TryRunTics(); Perf_End(); crispy->uncapped = 1; // (capped: a tic at once, without waiting for the clock)
    Perf_Begin(P_SNDPOS); S_UpdateSounds(players[displayplayer].mo); Perf_End();
}
static void OnePicture(void) { I_StartFrame(); wipegamestate = gamestate; D_Display(); I_FinishUpdate(); }

static int first_config;
static void Run(const scene_t *s, int scene, const config_t *c, int config)
{
    char label[100]; int t; u64 start = svcGetSystemTick();
    Apply(c);
    demoplayback = false;
    if (s->demo) G_DeferedPlayDemo(s->demo); else G_DeferedInitNew(sk_medium, 1, 1);
    singletics = true; paused = false; menuactive = false;
    do OneTic(); while (gamestate != GS_LEVEL);
    if (config == first_config) Perf_Log("%s: level loaded in %.0f ms\n", s->label, (double) (svcGetSystemTick() - start) / (SYSCLOCK_ARM11 / 1000.0));
    AM_LevelInit(true);
    while (leveltime < s->from) { OneTic(); if (leveltime == 5 || leveltime == 10) OnePicture(); }   // (two pictures not counted)
    Perf_ResetSums();
    for (t = 0; t < s->step * (c->nomusic ? s->pictures : s->pictures / 3); ++t) { OneTic(); if ((t + 1) % s->step == 0) OnePicture(); }
    snprintf(label, sizeof label, "%s | %s", s->label, c->label); Perf_Sums(label);
    snprintf(perf_shot, sizeof perf_shot, "s%d-c%02d", scene, config); OnePicture(); OnePicture(); perf_shot[0] = 0;
}
// -tour <episode or 0> <map> <last map>: the same places drawn by the GPU (sharp, then smooth) and by the game, to compare.
extern void P_UnsetThingPosition(mobj_t *); extern void P_SetThingPosition(mobj_t *);
static void Tour(int ep, int from, int to, int places)
{
    int m, k, c; static const char *const kinds[] = { "g", "s", "o", "f", "3", "b" }; static const config_t looks[] = { { "", 0, 0, 0, 1, 0, 1, 1, 2 }, { "", 0, 0, 0, 1, 0, 1, 1, 0 }, { "", 0, 0, 0, 1, 0, 1, 1, 1 }, { "", 0, 0, 0, 1, 0, 1, 1, 1, 2, 1, 1, 0, 1 }, { "", 1, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1 }, { "", 0, 0, 0, 1, 0, 1, 1, 1, 2, 1, 1, 0, 0 } };
    for (m = from; m <= to; ++m)
    {
        thinker_t *th; player_t *p = &players[0]; int things = 0, n;
        Apply(&looks[0]); demoplayback = false; G_DeferedInitNew(sk_hard, ep ? ep : 1, m); singletics = true; paused = false; menuactive = false; do OneTic(); while (gamestate != GS_LEVEL || leveltime < 3); AM_LevelInit(true);
        for (th = thinkercap.next; th != &thinkercap; th = th->next) if (th->function.acp1 == (actionf_p1) P_MobjThinker) things++;
        for (c = 0; c < arrlen(looks); ++c) for (k = 0; k < places; ++k)
        {
            mobj_t *at = NULL, *mo = p->mo; int want = things * (2 * k + 1) / (2 * places); n = 0;
            for (th = thinkercap.next; th != &thinkercap; th = th->next) if (th->function.acp1 == (actionf_p1) P_MobjThinker && n++ == want) at = (mobj_t *) th;
            if (at && at != mo) { P_UnsetThingPosition(mo); mo->x = at->x; mo->y = at->y; P_SetThingPosition(mo); mo->z = mo->floorz = mo->subsector->sector->floorheight; mo->angle = ANG45 * (k * 3) + ANG45 / 3 * (k % 3); mo->interp = false; p->viewz = mo->z + 41 * FRACUNIT; }
            p->powers[pw_invulnerability] = k % 10 == 5 ? 9999 : 0; p->powers[pw_infrared] = k % 10 == 6 ? 9999 : 0; p->powers[pw_invisibility] = k % 10 == 7 ? 9999 : 0; p->fixedcolormap = k % 10 == 5 ? 32 : k % 10 == 6 ? 1 : 0;
            p->damagecount = k % 10 == 8 ? 30 : 0; p->bonuscount = k % 10 == 9 ? 20 : 0; p->extralight = k % 10 == 4 ? 2 : 0;
            {
                Apply(&looks[c]); screenblocks = setblocks = k % 10 == 3 ? 10 : k % 10 == 2 ? 7 : 11; OnePicture(); OnePicture();
                snprintf(perf_shot, sizeof perf_shot, "t%d%02d-%02d%s", ep, m, k, kinds[c]); OnePicture(); perf_shot[0] = 0;
            }
        }
        p->powers[pw_invulnerability] = p->powers[pw_infrared] = p->powers[pw_invisibility] = p->fixedcolormap = 0;
    }
}
static void Snap(const char *name) { snprintf(perf_shot, sizeof perf_shot, "%s", name); OnePicture(); perf_shot[0] = 0; }
static void ShotScreens(void)   // what the game draws over (or instead of) the 3D view
{
    static const char *const kinds[] = { "f", "3", "s" }; static const config_t looks[] = { { "", 0, 0, 0, 1, 0, 1, 1, 1, 2, 1, 1, 0, 1 }, { "", 1, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1 }, { "", 0, 0, 0, 1, 0, 1, 1, 0 } }; int c, i; char n[32];
    event_t down = { ev_keydown, KEY_ESCAPE, 0, 0 }, tab = { ev_keydown, KEY_TAB, 0, 0 };
    for (c = 0; c < 3; ++c)
    {
#define SNAP(x) do { snprintf(n, sizeof n, "x-%s-%s", x, kinds[c]); Snap(n); } while (0)
        Apply(&looks[c]); demoplayback = false; G_DeferedInitNew(sk_medium, 1, 1); singletics = true; paused = menuactive = automapactive = false; do OneTic(); while (gamestate != GS_LEVEL || leveltime < 40);
        OnePicture(); SNAP("start");
        for (i = 0; i < 2; ++i)
        {
            // the wipe: from this picture to one of another place
            if (i) { players[0].mo->angle += ANG90; OneTic(); }
            wipe_StartScreen(0, 0, SCREENWIDTH, SCREENHEIGHT); I_StartFrame(); D_Display(); wipe_EndScreen(0, 0, SCREENWIDTH, SCREENHEIGHT);
            { int t; for (t = 0; t < 80 && !wipe_ScreenWipe(wipe_Melt, 0, 0, SCREENWIDTH, SCREENHEIGHT, 1); ++t) { if (i && t == 18) snprintf(perf_shot, sizeof perf_shot, "x-wipe-%s", kinds[c]); I_FinishUpdate(); perf_shot[0] = 0; } }
            I_FinishUpdate();
        }
        SNAP("after");
        M_Responder(&down); OnePicture(); SNAP("menu"); menuactive = false;
        AM_Responder(&tab); OneTic(); OnePicture(); SNAP("map"); crispy->automapoverlay = 1; OnePicture(); SNAP("overlay"); crispy->automapoverlay = 0; AM_Responder(&tab);
        G_ExitLevel(); do OneTic(); while (gamestate != GS_INTERMISSION); for (i = 0; i < 60; ++i) OneTic(); OnePicture(); SNAP("inter");
    }
}
static void Key(int k) { event_t e = { ev_keydown, k, k < 128 ? k : 0, k < 128 ? k : 0 }; M_Responder(&e); e.type = ev_keyup; M_Responder(&e); OneTic(); OnePicture(); OnePicture(); }
static void ShotMenu(void)  // the Graphics choice on the Nintendo 3DS page, changed while playing
{
    static const config_t look = { "", 0, 0, 0, 1, 0, 1, 1, 1 }; int i; char n[32];
    Apply(&look); demoplayback = false; G_DeferedInitNew(sk_medium, 1, 1); singletics = true; paused = menuactive = automapactive = false; do OneTic(); while (gamestate != GS_LEVEL || leveltime < 40);
    OnePicture(); Key(KEY_ESCAPE); Key('o'); Key(KEY_ENTER); Key('c'); Key(KEY_ENTER);
    for (i = 0; i < 9; ++i) { extern const char *M_PageName(void); if (!strcmp(M_PageName(), "n3ds")) break; Key('n'); Key(KEY_ENTER); }
    Key('s'); Key('s');
    for (i = 0; i < 8; ++i) { snprintf(n, sizeof n, "m-%d", i); Snap(n); Key(KEY_RIGHTARROW); }
    Key('a'); for (i = 0; i < 4; ++i) { snprintf(n, sizeof n, "m-a%d", i); Snap(n); Key(KEY_RIGHTARROW); }
    Key('x'); for (i = 0; i < 3; ++i) { snprintf(n, sizeof n, "m-x%d", i); Snap(n); Key(KEY_RIGHTARROW); }
}
void Bench_Run(void)
{
    if (M_CheckParm("-shotmenu")) { ShotMenu(); Perf_Log("COMPARISON FINISHED\n"); Perf_Flush(); I_Quit(); }
    int s, c, first = 0, last = arrlen(configs) - 1; static const byte chosen[] = { 33, 38, 39, 40 }; boolean range = false; int scene = -1, p;
    if ((p = M_CheckParmWithArgs("-perfscene", 1)) > 0) scene = atoi(myargv[p + 1]);
    if ((p = M_CheckParmWithArgs("-perfconfigs", 2)) > 0) first = atoi(myargv[p + 1]), last = atoi(myargv[p + 2]), range = true;
    if (!range) last = arrlen(chosen) - 1;
    if (M_CheckParm("-shotscreens")) { ShotScreens(); Perf_Log("COMPARISON FINISHED\n"); Perf_Flush(); I_Quit(); }
    if ((p = M_CheckParmWithArgs("-tour", 4)) > 0) { Tour(atoi(myargv[p + 1]), atoi(myargv[p + 2]), atoi(myargv[p + 3]), atoi(myargv[p + 4])); Perf_Log("COMPARISON FINISHED\n"); Perf_Flush(); I_Quit(); }
    Perf_Log("COMPARISON: every picture is the same for each setting\n");
    first_config = range ? first : chosen[0];
    for (s = 0; s < arrlen(scenes); ++s) for (c = first; c <= last; ++c)
    {
        if (N3DS_IsClosing()) break;
        if (scene >= 0 && s != scene) continue;
        Run(&scenes[s], s, &configs[range ? c : chosen[c]], range ? c : chosen[c]);
    }
    Perf_Log("end\n"); Perf_Flush(); Apply(&configs[0]); Perf_Log("COMPARISON FINISHED\n"); Perf_Flush(); I_Quit();
}
#endif
