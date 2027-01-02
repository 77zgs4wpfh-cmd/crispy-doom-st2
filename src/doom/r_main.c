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
//	Rendering main loop and setup functions,
//	 utility functions (BSP, geometry, trigonometry).
//	See tables.c, too.
//





#include <stdlib.h>
#include <math.h>


#include "../perf.h"
#include "doomdef.h"
#include "doomstat.h" // [AM] leveltime, paused, menuactive
#include "d_loop.h"

#include "m_bbox.h"
#include "m_menu.h"

#include "i_system.h" // [crispy] I_Realloc()
#include "p_local.h" // [crispy] MLOOKUNIT
#include "r_local.h"
#include "r_gpu.h"
#include "r_sky.h"
#include "st_stuff.h" // [crispy] ST_refreshBackground()
#include "a11y.h" // [crispy] A11Y

#include "p_mapformat.h" // [crispy] support extended node formats

#ifdef __3DS__
#include <string.h> // memcpy
#include "i_video.h" // I_VideoBuffer
#include "n3ds.h"

// [3DS] Stereoscopic 3D (N3DS_StereoStrength), as in PrBoom-Plus-3DS: the
// eyes look in parallel from side by side, and each one's projection center
// is moved so that they see the same at STEREO_CONVERGENCE (screen depth).
// Everything farther is behind the screen; the weapon is on it.

#define STEREO_HALF_DISTANCE 3.5 // map units, at full strength
#define STEREO_CONVERGENCE 19.0  // map units: screen depth

static int stereo_eye = 0;       // 1 right, -1 left, 0 no stereo
static fixed_t stereo_half_distance;
fixed_t r_stereo_psprite_shift;  // keeps the weapon in place, fixed point
#endif




// Fineangles in the SCREENWIDTH wide window.
#define FIELDOFVIEW		2048	



int			viewangleoffset;

// increment every time a check is made
int			validcount = 1;		


lighttable_t*		fixedcolormap;

int			centerx;
int			centery;

fixed_t			centerxfrac;
fixed_t			centeryfrac;
fixed_t			projection;

// just for profiling purposes
int			framecount;	

int			sscount;
int			linecount;
int			loopcount;

fixed_t			viewx;
fixed_t			viewy;
fixed_t			viewz;

angle_t			viewangle;
localview_t		localview; // [crispy]

fixed_t			viewcos;
fixed_t			viewsin;

player_t*		viewplayer;

// 0 = high, 1 = low
int			detailshift;	

//
// precalculated math tables
//
angle_t			clipangle;

// The viewangletox[viewangle + FINEANGLES/4] lookup
// maps the visible view angles to screen X coordinates,
// flattening the arc to a flat projection plane.
// There will be many angles mapped to the same X. 
int			viewangletox[FINEANGLES/2];

// The xtoviewangleangle[] table maps a screen pixel
// to the lowest viewangle that maps back to x ranges
// from clipangle to -clipangle.
angle_t			xtoviewangle[MAXWIDTH+1];

// [crispy] parameterized for smooth diminishing lighting
lighttable_t***		scalelight = NULL;
lighttable_t**		scalelightfixed = NULL;
lighttable_t***		zlight = NULL;

// bumped light from gun blasts
int			extralight;			

// [crispy] parameterized for smooth diminishing lighting
int NUMCOLORMAPS;
int LIGHTLEVELS;
int LIGHTSEGSHIFT;
int LIGHTBRIGHT;
int MAXLIGHTSCALE;
int LIGHTSCALESHIFT;
int MAXLIGHTZ;
int LIGHTZSHIFT;


void (*colfunc) (void);
void (*basecolfunc) (void);
void (*fuzzcolfunc) (void);
void (*transcolfunc) (void);
void (*tlcolfunc) (void);
void (*spanfunc) (void);



//
// R_AddPointToBox
// Expand a given bbox
// so that it encloses a given point.
//
void
R_AddPointToBox
( int		x,
  int		y,
  fixed_t*	box )
{
    if (x< box[BOXLEFT])
	box[BOXLEFT] = x;
    if (x> box[BOXRIGHT])
	box[BOXRIGHT] = x;
    if (y< box[BOXBOTTOM])
	box[BOXBOTTOM] = y;
    if (y> box[BOXTOP])
	box[BOXTOP] = y;
}


//
// R_PointOnSide
// Traverse BSP (sub) tree,
//  check point against partition plane.
// Returns side 0 (front) or 1 (back).
//
int
R_PointOnSide
( fixed_t	x,
  fixed_t	y,
  node_t*	node )
{
    fixed_t	dx;
    fixed_t	dy;
    fixed_t	left;
    fixed_t	right;
	
    if (!node->dx)
    {
	if (x <= node->x)
	    return node->dy > 0;
	
	return node->dy < 0;
    }
    if (!node->dy)
    {
	if (y <= node->y)
	    return node->dx < 0;
	
	return node->dx > 0;
    }
	
    dx = (x - node->x);
    dy = (y - node->y);
	
    // Try to quickly decide by looking at sign bits.
    if ( (node->dy ^ node->dx ^ dx ^ dy)&0x80000000 )
    {
	if  ( (node->dy ^ dx) & 0x80000000 )
	{
	    // (left is negative)
	    return 1;
	}
	return 0;
    }

    left = FixedMul ( node->dy>>FRACBITS , dx );
    right = FixedMul ( dy , node->dx>>FRACBITS );
	
    if (right < left)
    {
	// front side
	return 0;
    }
    // back side
    return 1;			
}


int
R_PointOnSegSide
( fixed_t	x,
  fixed_t	y,
  seg_t*	line )
{
    fixed_t	lx;
    fixed_t	ly;
    fixed_t	ldx;
    fixed_t	ldy;
    fixed_t	dx;
    fixed_t	dy;
    fixed_t	left;
    fixed_t	right;
	
    lx = line->v1->x;
    ly = line->v1->y;
	
    ldx = line->v2->x - lx;
    ldy = line->v2->y - ly;
	
    if (!ldx)
    {
	if (x <= lx)
	    return ldy > 0;
	
	return ldy < 0;
    }
    if (!ldy)
    {
	if (y <= ly)
	    return ldx < 0;
	
	return ldx > 0;
    }
	
    dx = (x - lx);
    dy = (y - ly);
	
    // Try to quickly decide by looking at sign bits.
    if ( (ldy ^ ldx ^ dx ^ dy)&0x80000000 )
    {
	if  ( (ldy ^ dx) & 0x80000000 )
	{
	    // (left is negative)
	    return 1;
	}
	return 0;
    }

    left = FixedMul ( ldy>>FRACBITS , dx );
    right = FixedMul ( dy , ldx>>FRACBITS );
	
    if (right < left)
    {
	// front side
	return 0;
    }
    // back side
    return 1;			
}


//
// R_PointToAngle
// To get a global angle from cartesian coordinates,
//  the coordinates are flipped until they are in
//  the first octant of the coordinate system, then
//  the y (<=x) is scaled and divided by x to get a
//  tangent (slope) value which is looked up in the
//  tantoangle[] table.

//




// [crispy] turned into a general R_PointToAngle() flavor
// called with either slope_div = SlopeDivCrispy() from R_PointToAngleCrispy()
// or slope_div = SlopeDiv() else
angle_t
R_PointToAngleSlope
( fixed_t	x,
  fixed_t	y,
  int (*slope_div) (unsigned int num, unsigned int den))
{	
    x -= viewx;
    y -= viewy;
    
    if ( (!x) && (!y) )
	return 0;

    if (x>= 0)
    {
	// x >=0
	if (y>= 0)
	{
	    // y>= 0

	    if (x>y)
	    {
		// octant 0
		return tantoangle[slope_div(y,x)];
	    }
	    else
	    {
		// octant 1
		return ANG90-1-tantoangle[slope_div(x,y)];
	    }
	}
	else
	{
	    // y<0
	    y = -y;

	    if (x>y)
	    {
		// octant 8
		return -tantoangle[slope_div(y,x)];
	    }
	    else
	    {
		// octant 7
		return ANG270+tantoangle[slope_div(x,y)];
	    }
	}
    }
    else
    {
	// x<0
	x = -x;

	if (y>= 0)
	{
	    // y>= 0
	    if (x>y)
	    {
		// octant 3
		return ANG180-1-tantoangle[slope_div(y,x)];
	    }
	    else
	    {
		// octant 2
		return ANG90+ tantoangle[slope_div(x,y)];
	    }
	}
	else
	{
	    // y<0
	    y = -y;

	    if (x>y)
	    {
		// octant 4
		return ANG180+tantoangle[slope_div(y,x)];
	    }
	    else
	    {
		 // octant 5
		return ANG270-1-tantoangle[slope_div(x,y)];
	    }
	}
    }
    return 0;
}

angle_t
R_PointToAngle
( fixed_t	x,
  fixed_t	y )
{
    return R_PointToAngleSlope (x, y, SlopeDiv);
}

// [crispy] overflow-safe R_PointToAngle() flavor
// called only from R_CheckBBox(), R_AddLine() and P_SegLengths()
angle_t
R_PointToAngleCrispy
( fixed_t	x,
  fixed_t	y )
{
    // [crispy] fix overflows for very long distances
    int64_t y_viewy = (int64_t)y - viewy;
    int64_t x_viewx = (int64_t)x - viewx;

    // [crispy] the worst that could happen is e.g. INT_MIN-INT_MAX = 2*INT_MIN
    if (x_viewx < INT_MIN || x_viewx > INT_MAX ||
        y_viewy < INT_MIN || y_viewy > INT_MAX)
    {
	// [crispy] preserving the angle by halfing the distance in both directions
	x = x_viewx / 2 + viewx;
	y = y_viewy / 2 + viewy;
    }

    return R_PointToAngleSlope (x, y, SlopeDivCrispy);
}

angle_t
R_PointToAngle2
( fixed_t	x1,
  fixed_t	y1,
  fixed_t	x2,
  fixed_t	y2 )
{	
    viewx = x1;
    viewy = y1;
    
    // [crispy] R_PointToAngle2() is never called during rendering
    return R_PointToAngleSlope (x2, y2, SlopeDiv);
}


fixed_t
R_PointToDist
( fixed_t	x,
  fixed_t	y )
{
    int		angle;
    fixed_t	dx;
    fixed_t	dy;
    fixed_t	temp;
    fixed_t	dist;
    fixed_t     frac;
	
    dx = abs(x - viewx);
    dy = abs(y - viewy);
	
    if (dy>dx)
    {
	temp = dx;
	dx = dy;
	dy = temp;
    }

    // Fix crashes in udm1.wad

    if (dx != 0)
    {
        frac = FixedDiv(dy, dx);
    }
    else
    {
	frac = 0;
    }
	
    angle = (tantoangle[frac>>DBITS]+ANG90) >> ANGLETOFINESHIFT;

    // use as cosine
    dist = FixedDiv (dx, finesine[angle] );	
	
    return dist;
}




//
// R_InitPointToAngle
//
void R_InitPointToAngle (void)
{
    // UNUSED - now getting from tables.c
#if 0
    int	i;
    long	t;
    float	f;
//
// slope (tangent) to angle lookup
//
    for (i=0 ; i<=SLOPERANGE ; i++)
    {
	f = atan( (float)i/SLOPERANGE )/(3.141592657*2);
	t = 0xffffffff*f;
	tantoangle[i] = t;
    }
#endif
}


// [crispy] WiggleFix: move R_ScaleFromGlobalAngle function to r_segs.c,
// above R_StoreWallRange
#if 0
//
// R_ScaleFromGlobalAngle
// Returns the texture mapping scale
//  for the current line (horizontal span)
//  at the given angle.
// rw_distance must be calculated first.
//
fixed_t R_ScaleFromGlobalAngle (angle_t visangle)
{
    fixed_t		scale;
    angle_t		anglea;
    angle_t		angleb;
    int			sinea;
    int			sineb;
    fixed_t		num;
    int			den;

    // UNUSED
#if 0
{
    fixed_t		dist;
    fixed_t		z;
    fixed_t		sinv;
    fixed_t		cosv;
	
    sinv = finesine[(visangle-rw_normalangle)>>ANGLETOFINESHIFT];	
    dist = FixedDiv (rw_distance, sinv);
    cosv = finecosine[(viewangle-visangle)>>ANGLETOFINESHIFT];
    z = abs(FixedMul (dist, cosv));
    scale = FixedDiv(projection, z);
    return scale;
}
#endif

    anglea = ANG90 + (visangle-viewangle);
    angleb = ANG90 + (visangle-rw_normalangle);

    // both sines are allways positive
    sinea = finesine[anglea>>ANGLETOFINESHIFT];	
    sineb = finesine[angleb>>ANGLETOFINESHIFT];
    num = FixedMul(projection,sineb)<<detailshift;
    den = FixedMul(rw_distance,sinea);

    if (den > num>>FRACBITS)
    {
	scale = FixedDiv (num, den);

	if (scale > 64*FRACUNIT)
	    scale = 64*FRACUNIT;
	else if (scale < 256)
	    scale = 256;
    }
    else
	scale = 64*FRACUNIT;
	
    return scale;
}
#endif


//
// R_InitTables
//
void R_InitTables (void)
{
    // UNUSED: now getting from tables.c
#if 0
    int		i;
    float	a;
    float	fv;
    int		t;
    
    // viewangle tangent table
    for (i=0 ; i<FINEANGLES/2 ; i++)
    {
	a = (i-FINEANGLES/4+0.5)*PI*2/FINEANGLES;
	fv = FRACUNIT*tan (a);
	t = fv;
	finetangent[i] = t;
    }
    
    // finesine table
    for (i=0 ; i<5*FINEANGLES/4 ; i++)
    {
	// OPTIMIZE: mirror...
	a = (i+0.5)*PI*2/FINEANGLES;
	t = FRACUNIT*sin (a);
	finesine[i] = t;
    }
#endif

}



// [crispy] in widescreen mode, make sure the same number of horizontal
// pixels shows the same part of the game scene as in regular rendering mode
static int scaledviewwidth_nonwide, viewwidth_nonwide;
static fixed_t centerxfrac_nonwide;

//
// R_InitTextureMapping
//
void R_InitTextureMapping (void)
{
    int			i;
    int			x;
    int			t;
    fixed_t		focallength;
    
    // Use tangent table to generate viewangletox:
    //  viewangletox will give the next greatest x
    //  after the view angle.
    //
    // Calc focallength
    //  so FIELDOFVIEW angles covers SCREENWIDTH.
    focallength = FixedDiv (centerxfrac_nonwide,
			    finetangent[FINEANGLES/4+FIELDOFVIEW/2] );
	
    for (i=0 ; i<FINEANGLES/2 ; i++)
    {
	if (finetangent[i] > FRACUNIT*2)
	    t = -1;
	else if (finetangent[i] < -FRACUNIT*2)
	    t = viewwidth+1;
	else
	{
	    t = FixedMul (finetangent[i], focallength);
	    t = (centerxfrac - t+FRACUNIT-1)>>FRACBITS;

	    if (t < -1)
		t = -1;
	    else if (t>viewwidth+1)
		t = viewwidth+1;
	}
	viewangletox[i] = t;
    }
    
    // Scan viewangletox[] to generate xtoviewangle[]:
    //  xtoviewangle will give the smallest view angle
    //  that maps to x.	
    for (x=0;x<=viewwidth;x++)
    {
	i = 0;
	while (viewangletox[i]>x)
	    i++;
	xtoviewangle[x] = (i<<ANGLETOFINESHIFT)-ANG90;
    }
    
    // Take out the fencepost cases from viewangletox.
    for (i=0 ; i<FINEANGLES/2 ; i++)
    {
	t = FixedMul (finetangent[i], focallength);
	t = centerx - t;
	
	if (viewangletox[i] == -1)
	    viewangletox[i] = 0;
	else if (viewangletox[i] == viewwidth+1)
	    viewangletox[i]  = viewwidth;
    }
	
    clipangle = xtoviewangle[0];
}



//
// R_InitLightTables
// Only inits the zlight table,
//  because the scalelight table changes with view size.
//
#define DISTMAP		2

void R_InitLightTables (void)
{
    int		i;
    int		j;
    int		level;
    int		startmap; 	
    int		scale;
    
    if (scalelight)
    {
	for (i = 0; i < LIGHTLEVELS; i++)
	{
		free(scalelight[i]);
	}
	free(scalelight);
    }

    if (scalelightfixed)
    {
	free(scalelightfixed);
    }

    if (zlight)
    {
	for (i = 0; i < LIGHTLEVELS; i++)
	{
		free(zlight[i]);
	}
	free(zlight);
    }

   // [crispy] smooth diminishing lighting
    if (crispy->smoothlight)
    {
#ifdef CRISPY_TRUECOLOR
    if (crispy->truecolor)
    {
	    // [crispy] if in TrueColor mode, use smoothest diminished lighting
	    LIGHTLEVELS =      16 << 4;
	    LIGHTSEGSHIFT =     4 -  4;
	    LIGHTBRIGHT =       1 << 4;
	    MAXLIGHTSCALE =    48 << 3;
	    LIGHTSCALESHIFT =  12 -  3;
	    MAXLIGHTZ =       128 << 6;
	    LIGHTZSHIFT =      20 -  6;
    }
    else
#endif
    {
	    // [crispy] else, use paletted approach
	    LIGHTLEVELS =      16 << 1;
	    LIGHTSEGSHIFT =     4 -  1;
	    LIGHTBRIGHT =       1 << 1;
	    MAXLIGHTSCALE =    48 << 0;
	    LIGHTSCALESHIFT =  12 -  0;
	    MAXLIGHTZ =       128 << 3;
	    LIGHTZSHIFT =      20 -  3;
    }
    }
    else
    {
	LIGHTLEVELS =      16;
	LIGHTSEGSHIFT =     4;
	LIGHTBRIGHT =       1;
	MAXLIGHTSCALE =    48;
	LIGHTSCALESHIFT =  12;
	MAXLIGHTZ =       128;
	LIGHTZSHIFT =      20;
    }

    scalelight = malloc(LIGHTLEVELS * sizeof(*scalelight));
    scalelightfixed = malloc(MAXLIGHTSCALE * sizeof(*scalelightfixed));
    zlight = malloc(LIGHTLEVELS * sizeof(*zlight));

    // Calculate the light levels to use
    //  for each level / distance combination.
    for (i=0 ; i< LIGHTLEVELS ; i++)
    {
	scalelight[i] = malloc(MAXLIGHTSCALE * sizeof(**scalelight));
	zlight[i] = malloc(MAXLIGHTZ * sizeof(**zlight));

	startmap = ((LIGHTLEVELS-LIGHTBRIGHT-i)*2)*NUMCOLORMAPS/LIGHTLEVELS;
	for (j=0 ; j<MAXLIGHTZ ; j++)
	{
	    scale = FixedDiv ((ORIGWIDTH/2*FRACUNIT), (j+1)<<LIGHTZSHIFT);
	    scale >>= LIGHTSCALESHIFT;
	    level = startmap - scale/DISTMAP;
	    
	    if (level < 0)
		level = 0;

	    if (level >= NUMCOLORMAPS)
		level = NUMCOLORMAPS-1;

	    zlight[i][j] = colormaps + level*256;
	}
    }
}



//
// R_SetViewSize
// Do not really change anything here,
//  because it might be in the middle of a refresh.
// The change will take effect next refresh.
//
boolean		setsizeneeded;
int		setblocks;
int		setdetail;

// [crispy] lookup table for horizontal screen coordinates
int		flipscreenwidth[MAXWIDTH];
int		*flipviewwidth;

void
R_SetViewSize
( int		blocks,
  int		detail )
{
    setsizeneeded = true;
    setblocks = blocks;
    setdetail = detail;
}


//
// R_ExecuteSetViewSize
//
static void R_DrawNothing (void) {}

void R_ExecuteSetViewSize (void)
{
    fixed_t	cosadj;
    fixed_t	dy;
    int		i;
    int		j;
    int		level;
    int		startmap; 	

    setsizeneeded = false;

    if (setblocks >= 11) // [crispy] Crispy HUD
    {
	scaledviewwidth_nonwide = NONWIDEWIDTH;
	scaledviewwidth = SCREENWIDTH;
	viewheight = SCREENHEIGHT;
    }
    // [crispy] hard-code to SCREENWIDTH and SCREENHEIGHT minus status bar height
    else if (setblocks == 10)
    {
	scaledviewwidth_nonwide = NONWIDEWIDTH;
	scaledviewwidth = SCREENWIDTH;
	viewheight = SCREENHEIGHT-(ST_HEIGHT<<crispy->hires);
    }
    else
    {
	scaledviewwidth_nonwide = (setblocks*32)<<crispy->hires;
	viewheight = ((setblocks*168/10)&~7)<<crispy->hires;

	// [crispy] regular viewwidth in non-widescreen mode
	if (crispy->widescreen)
	{
		const int widescreen_edge_aligner = (8 << crispy->hires) - 1;

		scaledviewwidth = viewheight*SCREENWIDTH/(SCREENHEIGHT-(ST_HEIGHT<<crispy->hires));
		// [crispy] make sure scaledviewwidth is an integer multiple of the bezel patch width
		scaledviewwidth = (scaledviewwidth + widescreen_edge_aligner) & (int)~widescreen_edge_aligner;
		scaledviewwidth = MIN(scaledviewwidth, SCREENWIDTH);
	}
	else
	{
		scaledviewwidth = scaledviewwidth_nonwide;
	}
    }
    
    detailshift = setdetail;
    viewwidth = scaledviewwidth>>detailshift;
    viewwidth_nonwide = scaledviewwidth_nonwide>>detailshift;
	
    centery = viewheight/2;
    centerx = viewwidth/2;
    centerxfrac = centerx<<FRACBITS;
    centeryfrac = centery<<FRACBITS;
    centerxfrac_nonwide = (viewwidth_nonwide/2)<<FRACBITS;
    projection = centerxfrac_nonwide;

    if (!detailshift)
    {
	colfunc = basecolfunc = R_DrawColumn;
	fuzzcolfunc = R_DrawFuzzColumn;
	transcolfunc = R_DrawTranslatedColumn;
	tlcolfunc = R_DrawTLColumn;
	spanfunc = goobers_mode ? R_DrawSpanSolid : R_DrawSpan;
    }
    else
    {
	colfunc = basecolfunc = R_DrawColumnLow;
	fuzzcolfunc = R_DrawFuzzColumnLow;
	transcolfunc = R_DrawTranslatedColumnLow;
	tlcolfunc = R_DrawTLColumnLow;
	spanfunc = goobers_mode ? R_DrawSpanSolidLow : R_DrawSpanLow;
    }

    if (perf_nodraw) // timing: everything but writing the pixels of columns and spans
    {
	colfunc = basecolfunc = fuzzcolfunc = transcolfunc = tlcolfunc = spanfunc = R_DrawNothing;
    }

    R_InitBuffer (scaledviewwidth, viewheight);
	
    R_InitTextureMapping ();
    
    // psprite scales
    pspritescale = FRACUNIT*viewwidth_nonwide/ORIGWIDTH;
    pspriteiscale = FRACUNIT*ORIGWIDTH/viewwidth_nonwide;
    
    // thing clipping
    for (i=0 ; i<viewwidth ; i++)
	screenheightarray[i] = viewheight;
    
    // planes
    for (i=0 ; i<viewheight ; i++)
    {
	// [crispy] re-generate lookup-table for yslope[] (free look)
	// whenever "detailshift" or "screenblocks" change
	const fixed_t num = (viewwidth_nonwide<<detailshift)/2*FRACUNIT;
	for (j = 0; j < LOOKDIRS; j++)
	{
	dy = ((i-(viewheight/2 + ((j-LOOKDIRMIN) * (1 << crispy->hires)) * (screenblocks < 11 ? screenblocks : 11) / 10))<<FRACBITS)+FRACUNIT/2;
	dy = abs(dy);
	yslopes[j][i] = FixedDiv (num, dy);
	}
    }
    yslope = yslopes[LOOKDIRMIN];
	
    for (i=0 ; i<viewwidth ; i++)
    {
	cosadj = abs(finecosine[xtoviewangle[i]>>ANGLETOFINESHIFT]);
	distscale[i] = FixedDiv (FRACUNIT,cosadj);
    }
    
    // Calculate the light levels to use
    //  for each level / scale combination.
    for (i=0 ; i< LIGHTLEVELS ; i++)
    {

	startmap = ((LIGHTLEVELS-LIGHTBRIGHT-i)*2)*NUMCOLORMAPS/LIGHTLEVELS;
	for (j=0 ; j<MAXLIGHTSCALE ; j++)
	{
	    level = startmap - j*NONWIDEWIDTH/(viewwidth_nonwide<<detailshift)/DISTMAP;
	    
	    if (level < 0)
		level = 0;

	    if (level >= NUMCOLORMAPS)
		level = NUMCOLORMAPS-1;

	    scalelight[i][j] = colormaps + level*256;
	}
    }

    // [crispy] lookup table for horizontal screen coordinates
    for (i = 0, j = SCREENWIDTH - 1; i < SCREENWIDTH; i++, j--)
    {
	flipscreenwidth[i] = crispy->fliplevels ? j : i;
    }

    flipviewwidth = flipscreenwidth + (crispy->fliplevels ? (SCREENWIDTH - scaledviewwidth) : 0);

    // [crispy] forcefully initialize the status bar backing screen
    ST_refreshBackground(true);

    pspr_interp = false; // interpolate weapon bobbing
}

boolean goobers_mode = false;

void R_SetGoobers (boolean mode)
{
    if (goobers_mode != mode)
    {
        goobers_mode = mode;
        R_ExecuteSetViewSize();
    }
}


//
// R_Init
//



void R_Init (void)
{
    R_InitData ();
    printf (".");
    R_InitPointToAngle ();
    printf (".");
    R_InitTables ();
    // viewwidth / viewheight / detailLevel are set by the defaults
    printf (".");

    R_SetViewSize (screenblocks, detailLevel);
    R_InitPlanes ();
    printf (".");
    R_InitLightTables ();
    printf (".");
    R_InitSkyMap ();
    R_InitTranslationTables ();
    printf (".");
	
    framecount = 0;
}


//
// R_PointInSubsector
//
subsector_t*
R_PointInSubsector
( fixed_t	x,
  fixed_t	y )
{
    node_t*	node;
    int		side;
    int		nodenum;

    // single subsector is a special case
    if (!numnodes)				
	return subsectors;
		
    nodenum = numnodes-1;

    while (! (nodenum & NF_SUBSECTOR) )
    {
	node = &nodes[nodenum];
	side = R_PointOnSide (x, y, node);
	nodenum = node->children[side];
    }
	
    return &subsectors[nodenum & ~NF_SUBSECTOR];
}


// [crispy]
static inline boolean CheckLocalView(const player_t *player)
{
  return (
    // Don't use localview if the player is spying.
    player == &players[consoleplayer] &&
    // Don't use localview if the player is dead.
    player->playerstate != PST_DEAD &&
    // Don't use localview if the player just teleported.
    !player->mo->reactiontime &&
    // Don't use localview if a demo is playing.
    !demoplayback &&
    // Don't use localview during a netgame (single-player only).
    !netgame
  );
}


#ifdef __3DS__
// [3DS] Screen shake, as the RetroShake mod's A_QuakeEx(3, 3, 3, tics, 0,
// 768, "", QF_SCALEDOWN): each frame the view jumps by up to 3 map units on
// each axis, fading out, within 768 units. Quakes don't add up, and no
// damage or thrust. Only the view moves, and the game's random numbers
// are left alone.
#define QUAKE_MAX 16
#define QUAKE_INTENSITY (3 * FRACUNIT)
#define QUAKE_RADIUS (768 * FRACUNIT)

static struct
{
    fixed_t x, y;
    int start, tics;
} quakes[QUAKE_MAX];

static fixed_t quake_x, quake_y, quake_z; // this frame's offset

void R_ClearQuakes (void)
{
    memset(quakes, 0, sizeof(quakes));
}

void R_AddQuake (const struct mobj_s *mo, int tics)
{
    int i, oldest = 0;

    for (i = 1; i < QUAKE_MAX; i++)
    {
        if (quakes[i].start + quakes[i].tics
            < quakes[oldest].start + quakes[oldest].tics)
        {
            oldest = i;
        }
    }

    quakes[oldest].x = mo->x;
    quakes[oldest].y = mo->y;
    quakes[oldest].start = leveltime;
    quakes[oldest].tics = tics;
}

static fixed_t R_QuakeJitter (fixed_t intensity)
{
    return intensity ? rand() % (2 * intensity + 1) - intensity : 0;
}

// The shaking view must stay inside the room, or the map's holes show
// (flashes of wrong colors). QUAKE_MARGIN leaves room for the 3D eyes and
// the graphics chip's near plane.
#define QUAKE_MARGIN 10.0

static double R_LineDistance (const line_t *line, double x, double y)
{
    const double x1 = line->v1->x, y1 = line->v1->y;
    const double dx = line->dx, dy = line->dy;
    const double len = dx * dx + dy * dy;
    double t = len > 0 ? ((x - x1) * dx + (y - y1) * dy) / len : 0;

    t = BETWEEN(0.0, 1.0, t);

    return hypot(x - x1 - t * dx, y - y1 - t * dy) / FRACUNIT;
}

// Would the view be too near something it can't see over, and nearer than
// without the shake?
static boolean R_QuakeBlocked (const player_t *player, fixed_t dx, fixed_t dy)
{
    const double x = player->mo->x, y = player->mo->y;
    const fixed_t z = player->viewz;
    int i;

    for (i = 0; i < numlines; i++)
    {
        const line_t *line = &lines[i];
        double distance;

        if (line->backsector
         && line->frontsector->floorheight < z - 4 * FRACUNIT
         && line->backsector->floorheight < z - 4 * FRACUNIT
         && line->frontsector->ceilingheight > z + 4 * FRACUNIT
         && line->backsector->ceilingheight > z + 4 * FRACUNIT)
        {
            continue;
        }

        distance = R_LineDistance(line, x + dx, y + dy);

        if (distance < QUAKE_MARGIN && distance < R_LineDistance(line, x, y))
        {
            return true;
        }
    }

    return false;
}

static void R_KeepQuakeInside (const player_t *player)
{
    const sector_t *sector;
    fixed_t low, high;
    int tries;

    for (tries = 0; (quake_x || quake_y)
                    && R_QuakeBlocked(player, quake_x, quake_y); tries++)
    {
        quake_x = tries < 2 ? quake_x / 2 : 0;
        quake_y = tries < 2 ? quake_y / 2 : 0;
    }

    sector = R_PointInSubsector(player->mo->x + quake_x,
                                player->mo->y + quake_y)->sector;
    low = sector->floorheight + 6 * FRACUNIT - player->viewz;
    high = sector->ceilingheight - 6 * FRACUNIT - player->viewz;
    quake_z = BETWEEN(MIN(low, 0), MAX(high, 0), quake_z);
}

// Once a frame, so that both eyes see the same.
static void R_UpdateQuake (const player_t *player)
{
    fixed_t strongest = 0;
    int i;

    quake_x = quake_y = quake_z = 0;

    if (!n3ds_shake_strength || paused || (menuactive && !netgame))
    {
        return;
    }

    for (i = 0; i < QUAKE_MAX; i++)
    {
        const int left = quakes[i].start + quakes[i].tics - leveltime;
        fixed_t intensity;

        if (left <= 0 || left > quakes[i].tics
         || P_AproxDistance(player->mo->x - quakes[i].x,
                            player->mo->y - quakes[i].y) > QUAKE_RADIUS)
        {
            continue;
        }

        intensity = QUAKE_INTENSITY * BETWEEN(0, 4, n3ds_shake_strength)
                  / quakes[i].tics * left;

        if (intensity > strongest)
        {
            strongest = intensity;
        }
    }

    quake_x = R_QuakeJitter(strongest);
    quake_y = R_QuakeJitter(strongest);
    quake_z = R_QuakeJitter(strongest);

    if (strongest)
    {
        R_KeepQuakeInside(player);
    }
}
#endif

//
// R_SetupFrame
//
void R_SetupFrame (player_t* player)
{		
    int		i;
    int		tempCentery;
    int		pitch;
    
    viewplayer = player;

    // [AM] Interpolate the player camera if the feature is enabled.
    if (crispy->uncapped &&
        // Don't interpolate on the first tic of a level,
        // otherwise oldviewz might be garbage.
        leveltime > 1 &&
        // Don't interpolate if the player did something
        // that would necessitate turning it off for a tic.
        player->mo->interp == true &&
        // Don't interpolate during a paused state
        leveltime > oldleveltime)
    {
        const boolean use_localview = CheckLocalView(player);

        // Interpolate player camera from their old position to their current one.
        viewx = LerpFixed(player->mo->oldx, player->mo->x);
        viewy = LerpFixed(player->mo->oldy, player->mo->y);
        viewz = LerpFixed(player->oldviewz, player->viewz);
        if (use_localview)
        {
            viewangle = (player->mo->angle + localview.angle -
                        localview.ticangle + LerpAngle(localview.oldticangle,
                                                       localview.ticangle)) + viewangleoffset;
        }
        else
        {
            viewangle = LerpAngle(player->mo->oldangle, player->mo->angle) + viewangleoffset;
        }

        pitch = LerpInt(player->oldlookdir, player->lookdir) / MLOOKUNIT
                + LerpFixed(player->oldrecoilpitch, player->recoilpitch);
    }
    else
    {
        viewx = player->mo->x;
        viewy = player->mo->y;
        viewz = player->viewz;
        viewangle = player->mo->angle + viewangleoffset;

        // [crispy] pitch is actual lookdir and weapon pitch
        pitch = player->lookdir / MLOOKUNIT + player->recoilpitch;
    }

#ifdef __3DS__
    // [3DS] Stereoscopic 3D: this eye's place and direction.
    if (stereo_eye != 0)
    {
        const unsigned int right = (viewangle - ANG90) >> ANGLETOFINESHIFT;
        const fixed_t side = stereo_eye * stereo_half_distance;

        viewx += FixedMul(side, finecosine[right]);
        viewy += FixedMul(side, finesine[right]);
    }
#endif

#ifdef __3DS__
    viewx += quake_x;
    viewy += quake_y;
    viewz += quake_z;
#endif

    // [crispy] A11Y
    if (a11y_weapon_flash)
    {
    extralight = player->extralight;
    }
    else
        extralight = 0;
    // [crispy] A11Y
    extralight += a11y_extra_lighting;

    if (pitch > LOOKDIRMAX)
	pitch = LOOKDIRMAX;
    else
    if (pitch < -LOOKDIRMIN)
	pitch = -LOOKDIRMIN;

    // apply new yslope[] whenever "lookdir", "detailshift" or "screenblocks" change
    tempCentery = viewheight/2 + (pitch * (1 << crispy->hires)) * (screenblocks < 11 ? screenblocks : 11) / 10;
    if (centery != tempCentery)
    {
        centery = tempCentery;
        centeryfrac = centery << FRACBITS;
        yslope = yslopes[LOOKDIRMIN + pitch];
    }
    
    viewsin = finesine[viewangle>>ANGLETOFINESHIFT];
    viewcos = finecosine[viewangle>>ANGLETOFINESHIFT];
	
    sscount = 0;
	
    if (player->fixedcolormap)
    {
	fixedcolormap =
	    colormaps
	    + player->fixedcolormap*(NUMCOLORMAPS / 32)*256; // [crispy] smooth diminishing lighting
	
	walllights = scalelightfixed;

	for (i=0 ; i<MAXLIGHTSCALE ; i++)
	    scalelightfixed[i] = fixedcolormap;
    }
    else
	fixedcolormap = 0;
		
    framecount++;
    validcount++;
}



//
// R_RenderView
//
static int perf_second; // the second eye is timed apart
static void R_RenderEyeView (player_t* player)
{	
    extern void V_DrawFilledBox (int x, int y, int w, int h, int c);

    R_SetupFrame (player);

    // Clear buffers.
    R_ClearClipSegs ();
    R_ClearDrawSegs ();
    R_ClearPlanes ();
    R_ClearSprites ();
    if (automapactive && !crispy->automapoverlay)
    {
        R_RenderBSPNode (numnodes-1);
        return;
    }
    
    // [crispy] flashing HOM indicator
    if (crispy->flashinghom)
    {
        V_DrawFilledBox(viewwindowx, viewwindowy,
            scaledviewwidth, viewheight,
#ifndef CRISPY_TRUECOLOR
            176 + (gametic % 16));
#else
            pal_color[176 + (gametic % 16)]);
#endif
    }

    // check for new console commands.
    NetUpdate ();

    // [crispy] smooth texture scrolling
    R_InterpolateTextureOffsets();
    // The head node is the last node output.
    Perf_Begin(perf_second ? P_WALLS2 : P_WALLS);
    R_RenderBSPNode (numnodes-1);
    Perf_End();
    
    // Check for new console commands.
    NetUpdate ();
    
    Perf_Begin(perf_second ? P_FLATS2 : P_FLATS);
    R_DrawPlanes ();
    Perf_End();
    
    // Check for new console commands.
    NetUpdate ();
    
    // [crispy] draw fuzz effect independent of rendering frame rate
    R_SetFuzzPosDraw();
    Perf_Begin(perf_second ? P_SPRITES2 : P_SPRITES);
    R_DrawMasked ();
    Perf_End();

    // Check for new console commands.
    NetUpdate ();				
}

#ifdef __3DS__
// [3DS] The column/angle tables of the left eye, the right eye and the
// middle. Building them is slow, so they are kept until something changes.
typedef struct
{
    fixed_t centerxfrac;
    angle_t clipangle;
    int viewangletox[FINEANGLES/2];
    angle_t xtoviewangle[MAXWIDTH+1];
} stereo_view_t;

static stereo_view_t stereo_view[3];

static void R_UseStereoView (const stereo_view_t *view)
{
    centerxfrac = view->centerxfrac;
    centerx = centerxfrac >> FRACBITS;
    clipangle = view->clipangle;
    memcpy(viewangletox, view->viewangletox, sizeof(viewangletox));
    memcpy(xtoviewangle, view->xtoviewangle, sizeof(xtoviewangle));
}

static void R_UpdateStereoViews (fixed_t shift)
{
    static fixed_t old_shift, old_center, old_focal;
    static int old_width;
    int i;

    if (shift == old_shift && centerxfrac == old_center
     && centerxfrac_nonwide == old_focal && viewwidth == old_width)
    {
        return;
    }

    old_shift = shift;
    old_center = centerxfrac;
    old_focal = centerxfrac_nonwide;
    old_width = viewwidth;

    for (i = 0; i < 3; i++)
    {
        const int eye = i == 2 ? 0 : (i == 1 ? 1 : -1);
        angle_t other;

        centerxfrac = old_center + eye * shift;
        centerx = centerxfrac >> FRACBITS;
        R_InitTextureMapping();

        // The view is lopsided: clip to its wider side.
        other = 0 - xtoviewangle[viewwidth];
        if (other > clipangle)
        {
            clipangle = other;
        }

        stereo_view[i].centerxfrac = centerxfrac;
        stereo_view[i].clipangle = clipangle;
        memcpy(stereo_view[i].viewangletox, viewangletox, sizeof(viewangletox));
        memcpy(stereo_view[i].xtoviewangle, xtoviewangle, sizeof(xtoviewangle));
    }

    R_UseStereoView(&stereo_view[2]);
}
#endif

void R_RenderPlayerView (player_t* player)
{
#ifdef __3DS__
    R_UpdateQuake(player);
    if (R_FireSky())
    {
        R_UpdateFireSky();
    }
#endif

#ifdef __3DS__
    if (GR_On())
    {
        v_view_key = GR_KEY;
        GR_RenderPlayerView(player);

        if (GR_On()) // (it could not start: from now on the game draws)
        {
            return;
        }
    }

    v_view_key = -1;

    // [3DS] Stereoscopic 3D: the right eye, then the left one (the frame
    // goes on drawn over it). Not with the full automap, which only marks
    // what is seen.
    const float strength = N3DS_StereoStrength();

    r_stereo_psprite_shift = 0;

    if (strength > 0.0f && !(automapactive && !crispy->automapoverlay))
    {
        const double half = STEREO_HALF_DISTANCE * strength;
        const double focal = (double) projection / FRACUNIT;
        const fixed_t shift = (fixed_t) (half * focal / STEREO_CONVERGENCE
                                         * FRACUNIT);

        stereo_half_distance = (fixed_t) (half * FRACUNIT);
        R_UpdateStereoViews(shift);

        stereo_eye = 1;
        R_UseStereoView(&stereo_view[1]);
        r_stereo_psprite_shift = -shift;
        R_RenderEyeView(player);
        Perf_Begin(P_MERGE);
        N3DS_StereoSaveEye(1, I_VideoBuffer, SCREENWIDTH, SCREENHEIGHT);
        Perf_End();
        perf_second = 1;

        stereo_eye = -1;
        R_UseStereoView(&stereo_view[0]);
        r_stereo_psprite_shift = shift;
        R_RenderEyeView(player);
        perf_second = 0;
        Perf_Begin(P_MERGE);
        N3DS_StereoSaveEye(-1, I_VideoBuffer, SCREENWIDTH, SCREENHEIGHT);
        Perf_End();

        // The view as the rest of the game sees it (the automap overlay)
        // is again in between both eyes.
        stereo_eye = 0;
        R_UseStereoView(&stereo_view[2]);
        r_stereo_psprite_shift = 0;
        R_SetupFrame(player);
        return;
    }
#endif

    R_RenderEyeView(player);
}
