// Doom's 3D view drawn by the 3DS's GPU (citro3d), with smooth textures. The status bar, menus, messages and
// the automap are still drawn by the game into its 8-bit screen: where that screen holds GR_KEY the 3D view shows.
#ifndef R_GPU_H
#define R_GPU_H
extern int v_view_key;                  // v_video.c: the color that shows the GPU's view, or -1
#ifdef __3DS__
#include "../doomtype.h"
#include "d_player.h"
#include "SDL.h"
#define GR_KEY 255                      // no graphic of the game uses this color
extern int gr_16bit, gr_bias, gr_nearmip;  // how the enlarged textures are kept and read (r_gpu.c)
boolean GR_On(void);                    // the GPU draws (and not the software renderer)
void GR_RenderPlayerView(player_t *player);
void GR_NewLevel(void);                 // after the level's nodes are loaded
void GR_Precache(void);
void GR_Present(const pixel_t *buffer, int width, int height, const SDL_Color *palette, boolean changed);
void GR_WipeStart(void);                // keeps the picture on the screen
void GR_WipeColumns(const int *y, int columns); // that picture's columns moved down (NULL: the wipe is over)
void GR_Shutdown(void);
#ifdef N3DS_TIMING
void GR_Report(void);                   // to the log: pictures, textures, GPU time
void GR_Shot(const char *name);         // the last picture, both eyes, as .bmp
#endif
#endif
#endif
