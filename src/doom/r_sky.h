//
// Copyright(C) 1993-1996 Id Software, Inc.
// Copyright(C) 2005-2014 Simon Howard
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// DESCRIPTION:
//	Sky rendering.
//


#ifndef __R_SKY__
#define __R_SKY__



// SKY, store the number for name.
#define			SKYFLATNAME  "F_SKY1"

// The sky map is 256*128*4 maps.
#define ANGLETOSKYSHIFT		22

// [crispy] stretch sky
#define SKYSTRETCH_HEIGHT 228

extern  int		skytexture;
extern int		skytexturemid;

// Called whenever the view size changes.
void R_InitSkyMap (void);

#ifdef __3DS__
// [3DS] The PlayStation's fire, as the sky of Doom 1's episode 3. Its
// picture is FIRE_SIZE square, stored by columns, and drawn unstretched
// with row FIRE_MID at the middle of the view.
#include "doomtype.h"
#define FIRE_SIZE 256
#define FIRE_MID 100

boolean R_FireSky (void);          // is it on, here and now?
int R_UpdateFireSky (void);        // once a frame; a new number when it moved
byte *R_FireColumn (int x);
#endif

#endif
