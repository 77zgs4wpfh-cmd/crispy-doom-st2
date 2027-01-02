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
//  Sky rendering. The DOOM sky is a texture map like any
//  wall, wrapping around. A 1024 columns equal 360 degrees.
//  The default sky map is 256 columns and repeats 4 times
//  on a 320 screen?
//  
//



// Needed for FRACUNIT.
#include "m_fixed.h"

// Needed for Flat retrieval.
#include "r_data.h"


#include <string.h>
#include "r_sky.h"
#ifdef __3DS__
#include "doomstat.h"
#include "n3ds.h"
#endif

//
// sky mapping
//
int			skyflatnum;
int			skytexture = -1; // [crispy] initialize
int			skytexturemid;



//
// R_InitSkyMap
// Called whenever the view size changes.
//
void R_InitSkyMap (void)
{
    int skyheight;

    // [crispy] stretch short skies
    if (skytexture == -1)
    {
        return;
    }

    crispy->stretchsky = crispy->freelook || crispy->mouselook || crispy->pitch;
    skyheight = textureheight[skytexture] >> FRACBITS;

    if (crispy->stretchsky && skyheight < 200)
        skytexturemid = -28*FRACUNIT;
    else if (skyheight >= 200)
        skytexturemid = 200*FRACUNIT;
    else
    skytexturemid = ORIGHEIGHT/2*FRACUNIT;
}


#ifdef __3DS__
// [3DS] Rows of flame, then a solid base below the horizon, then black
// (which is what shows when looking up wraps around).
#define FLAME_ROWS 128
#define BASE_ROWS 144
#define HOTTEST 36

static byte heat[FLAME_ROWS][FIRE_SIZE];
static byte fire[FIRE_SIZE][FIRE_SIZE]; // [x][y], palette colors

// from black through red, orange and yellow to white
static const byte fire_colors[HOTTEST + 1] = { 0, 8, 2, 2, 239, 239, 44, 40, 38, 235, 234, 233, 223, 222, 222, 221, 220, 220, 219, 219, 218, 218, 218, 218, 164, 164, 163, 163, 163, 163, 163, 163, 163, 162, 162, 210, 4 };

boolean R_FireSky (void)
{
    return n3ds_fire_sky && gamemode != commercial && gameepisode == 3;
}

byte *R_FireColumn (int x)
{
    return fire[x & (FIRE_SIZE - 1)];
}

// Each dot takes the heat of the one below, a bit cooler and blown sideways.
// The random numbers are its own: the game's are left alone.
static void SpreadFire (void)
{
    static unsigned int seed = 2463534242u;
    int x, y;

    for (x = 0; x < FIRE_SIZE; x++)
    {
        for (y = 1; y < FLAME_ROWS; y++)
        {
            const int hot = heat[y][x];
            int r;

            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            r = seed & 3;

            heat[y - 1][(x - r + 1) & (FIRE_SIZE - 1)] = hot ? hot - (r & 1) : 0;
        }
    }
}

int R_UpdateFireSky (void)
{
    static int last_step = -1, frame = 0;
    const int step = leveltime / 2; // every other tic, and not when paused
    int i, x, y;

    if (last_step < 0) // light it, and let the flames rise
    {
        memset(heat[FLAME_ROWS - 1], HOTTEST, FIRE_SIZE);

        for (i = 0; i < FLAME_ROWS; i++)
        {
            SpreadFire();
        }
    }
    else if (step == last_step)
    {
        return frame;
    }

    last_step = step;
    SpreadFire();

    for (x = 0; x < FIRE_SIZE; x++)
    {
        for (y = 0; y < FIRE_SIZE; y++)
        {
            fire[x][y] = fire_colors[y < FLAME_ROWS ? heat[y][x]
                                     : y < BASE_ROWS ? HOTTEST - 8 : 0];
        }
    }

    return ++frame;
}
#endif
