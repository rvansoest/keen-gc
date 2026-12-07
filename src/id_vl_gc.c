#include "id_sd.h"
#include "id_us.h"
#include "id_vl.h"
#include "id_vl_private.h"

#include "ck_cross.h"
#include "id_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gccore.h>
#include <ogc/lwp_watchdog.h>

/* GameCube video: the 8-bit paletted EGA surfaces live in main RAM; Present()
 * expands a 320x200 window of the screen surface into a 640x480 YUY2 XFB
 * (pixel-doubled, 40 border lines at top/bottom). One 32-bit XFB word holds two
 * identical pixels (Y U Y V), so the inner loop is a table lookup + one store. */
#define GC_XFB_W 640
#define GC_XFB_H 480
#define GC_TOP ((GC_XFB_H - 2 * VL_EGAVGA_GFX_HEIGHT) / 2)

extern void *gc_xfb[2];			/* allocated by gc_main.c */
static int gc_fb = 0;
static uint32_t gc_pal[16];		/* palette entry -> YUY2 word */
static uint32_t gc_border;

/* Display options (Options menu): smoothing = bilinear scaling, scanlines = darker last line of
 * each source row, softPal = slightly desaturated palette. Loaded lazily from the config. */
bool gc_optSmooth, gc_optScanlines, gc_optSoftPal, gc_optCrt, gc_optPixelScroll = true;
static bool gc_optLoaded;
static uint8_t gc_py[16], gc_pu[16], gc_pv[16];	/* per-entry Y, U, V */
static void VL_GC_RefreshPaletteAndBorderColor(void *screen);

static void GC_LoadOptions(void)
{
	gc_optLoaded = true;
	gc_optSmooth = CFG_GetConfigBool("gc_smooth", false);
	gc_optScanlines = CFG_GetConfigBool("gc_scanlines", false);
	gc_optSoftPal = CFG_GetConfigBool("gc_softpal", false);
	gc_optCrt = CFG_GetConfigBool("gc_crt", false);
	gc_optPixelScroll = CFG_GetConfigBool("gc_pxscroll", true);
	VL_GC_RefreshPaletteAndBorderColor(NULL);
}

/* Called by the Options menu after a toggle. */
void GC_OptionsChanged(void)
{
	CFG_SetConfigBool("gc_smooth", gc_optSmooth);
	CFG_SetConfigBool("gc_scanlines", gc_optScanlines);
	CFG_SetConfigBool("gc_softpal", gc_optSoftPal);
	CFG_SetConfigBool("gc_crt", gc_optCrt);
	CFG_SetConfigBool("gc_pxscroll", gc_optPixelScroll);
	VL_GC_RefreshPaletteAndBorderColor(NULL);
	/* The config is otherwise only written on a clean exit; a GameCube is usually just switched off. */
	CFG_SaveConfig("OMNISPK.CFG");
}

static int vl_gc_screenWidth;
static int vl_gc_screenHeight;

/* TODO (Overscan border):
 * - If a texture is used for offscreen rendering with scaling applied later,
 * it's better to have the borders within the texture itself.
 */

typedef struct VL_GC_Surface
{
	VL_SurfaceUsage use;
	int w, h;
	void *data;
} VL_GC_Surface;

#ifdef DEBUG_HEAP
extern int dbg_heap_check_ptr(const void *payload, const char *what);
static void VL_GC_CheckDst(VL_GC_Surface *surf, const char *op, int unused)
{
	(void)unused;
	if (!dbg_heap_check_ptr(surf->data, op))
		return;
}
#endif

static void VL_GC_SetVideoMode(int mode)
{
	if (mode == 0xD)
	{
		vl_gc_screenWidth = VL_EGAVGA_GFX_WIDTH;
		vl_gc_screenHeight = VL_EGAVGA_GFX_HEIGHT;
	}
	else
	{
	}
}

static void VL_GC_SurfaceRect(void *dst_surface, int x, int y, int w, int h, int colour);
static void *VL_GC_CreateSurface(int w, int h, VL_SurfaceUsage usage)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)malloc(sizeof(VL_GC_Surface));
	surf->w = w;
	surf->h = h;
	surf->data = malloc(w * h); // 8-bit pal for now
	return surf;
}

static void VL_GC_DestroySurface(void *surface)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	if (surf->data)
		free(surf->data);
	free(surf);
}

static long VL_GC_GetSurfaceMemUse(void *surface)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	return surf->w * surf->h;
}

static void VL_GC_GetSurfaceDimensions(void *surface, int *w, int *h)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	if (w)
		*w = surf->w;
	if (h)
		*h = surf->h;
}

static uint32_t VL_GC_Yuy2(const uint8_t *rgb)
{
	int r = rgb[0], g = rgb[1], b = rgb[2];
	if (gc_optSoftPal)
	{
		/* 15% towards grey: less harsh than raw EGA primaries */
		int l = (77 * r + 150 * g + 29 * b) >> 8; /* full-range luma, white stays white */
		r = l + (r - l) * 85 / 100;
		g = l + (g - l) * 85 / 100;
		b = l + (b - l) * 85 / 100;
	}
	int y = (66 * r + 129 * g + 25 * b + 128) / 256 + 16;
	int u = (-38 * r - 74 * g + 112 * b + 128) / 256 + 128;
	int v = (112 * r - 94 * g - 18 * b + 128) / 256 + 128;
	return ((uint32_t)y << 24) | ((uint32_t)u << 16) | ((uint32_t)y << 8) | (uint32_t)v;
}

static void VL_GC_RefreshPaletteAndBorderColor(void *screen)
{
	(void)screen;
	for (int i = 0; i < 16; ++i)
	{
		uint32_t w = VL_GC_Yuy2(VL_EGARGBColorTable[vl_emuegavgaadapter.palette[i] & 15]);
		gc_pal[i] = w;
		gc_py[i] = w >> 24;
		gc_pu[i] = (w >> 16) & 255;
		gc_pv[i] = w & 255;
	}
	gc_border = VL_GC_Yuy2(VL_EGARGBColorTable[vl_emuegavgaadapter.bordercolor & 15]);
}

static int VL_GC_SurfacePGet(void *surface, int x, int y)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	return ((uint8_t *)surf->data)[y * surf->w + x];
}

static void VL_GC_SurfaceRect(void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	for (int _y = y; _y < y + h; ++_y)
	{
		memset(((uint8_t *)surf->data) + _y * surf->w + x, colour, w);
	}
#ifdef DEBUG_HEAP
	{
		char what[160];
		snprintf(what, sizeof what, "SurfaceRect x%d y%d w%d h%d c%d (surf %dx%d) from %p %p", x, y, w, h, colour, surf->w, surf->h, __builtin_return_address(0), __builtin_frame_address(1) ? *(void **)((char *)__builtin_frame_address(1) + 4) : 0);
		VL_GC_CheckDst(surf, what, 0);
	}
#endif
}

static void VL_GC_SurfaceRect_PM(void *dst_surface, int x, int y, int w, int h, int colour, int mapmask)
{
	mapmask &= 0xF;
	colour &= mapmask;

	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	for (int _y = y; _y < y + h; ++_y)
	{
		for (int _x = x; _x < x + w; ++_x)
		{
			uint8_t *p = ((uint8_t *)surf->data) + _y * surf->w + _x;
			*p &= ~mapmask;
			*p |= colour;
		}
	}
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "SurfaceRect_PM", 0);
#endif
}

static void VL_GC_SurfaceToSurface(void *src_surface, void *dst_surface, int x, int y, int sx, int sy, int sw, int sh)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)src_surface;
	VL_GC_Surface *dest = (VL_GC_Surface *)dst_surface;
	for (int _y = sy; _y < sy + sh; ++_y)
	{
		memcpy(((uint8_t *)dest->data) + (_y - sy + y) * dest->w + x, ((uint8_t *)surf->data) + _y * surf->w + sx, sw);
	}
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(dest, "SurfaceToSurface", 0);
#endif
}

static void VL_GC_SurfaceToSelf(void *surface, int x, int y, int sx, int sy, int sw, int sh)
{
	VL_GC_Surface *srf = (VL_GC_Surface *)surface;
	bool directionX = sx > x;
	bool directionY = sy > y;

	if (directionY)
	{
		for (int yi = 0; yi < sh; ++yi)
		{
			memmove(((uint8_t *)srf->data) + ((yi + y) * srf->w + x), ((uint8_t *)srf->data) + ((sy + yi) * srf->w + sx), sw);
		}
	}
	else
	{
		for (int yi = sh - 1; yi >= 0; --yi)
		{
			memmove(((uint8_t *)srf->data) + ((yi + y) * srf->w + x), ((uint8_t *)srf->data) + ((sy + yi) * srf->w + sx), sw);
		}
	}
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(srf, "SurfaceToSelf", 0);
#endif
}

static void VL_GC_UnmaskedToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_UnmaskedToPAL8(src, surf->data, x, y, surf->w, w, h);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "UnmaskedToSurface", 0);
#endif
}

static void VL_GC_UnmaskedToSurface_PM(void *src, void *dst_surface, int x, int y, int w, int h, int mapmask)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_UnmaskedToPAL8_PM(src, surf->data, x, y, surf->w, w, h, mapmask);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "UnmaskedToSurface_PM", 0);
#endif
}

static void VL_GC_MaskedToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_MaskedToPAL8(src, surf->data, x, y, surf->w, w, h);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "MaskedToSurface", 0);
#endif
}

static void VL_GC_MaskedBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_MaskedBlitClipToPAL8(src, surf->data, x, y, surf->w, w, h, surf->w, surf->h);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "MaskedBlitToSurface", 0);
#endif
}

static void VL_GC_BitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_1bppToPAL8(src, surf->data, x, y, surf->w, w, h, colour);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "BitToSurface", 0);
#endif
}

static void VL_GC_BitToSurface_PM(void *src, void *dst_surface, int x, int y, int w, int h, int colour, int mapmask)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_1bppToPAL8_PM(src, surf->data, x, y, surf->w, w, h, colour, mapmask);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "BitToSurface_PM", 0);
#endif
}

static void VL_GC_BitXorWithSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_1bppXorWithPAL8(src, surf->data, x, y, surf->w, w, h, colour);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "BitXorWithSurface", 0);
#endif
}

static void VL_GC_BitBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_1bppBlitToPAL8(src, surf->data, x, y, surf->w, w, h, colour);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "BitBlitToSurface", 0);
#endif
}

static void VL_GC_BitInvBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)dst_surface;
	VL_1bppInvBlitClipToPAL8(src, surf->data, x, y, surf->w, w, h, surf->w, surf->h, colour);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "BitInvBlitToSurface", 0);
#endif
}

static int VL_GC_GetActiveBufferId(void *surface)
{
	(void)surface;
	return 0;
}

static int VL_GC_GetNumBuffers(void *surface)
{
	(void)surface;
	return 1;
}

static void VL_GC_SyncBuffers(void *surface)
{
	(void)surface;
}

static void VL_GC_UpdateRect(void *surface, int x, int y, int w, int h)
{
	(void)surface;
	(void)x;
	(void)y;
	(void)w;
	(void)h;
}


static void VL_GC_ScrollSurface(void *surface, int x, int y)
{
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	int dx = 0, dy = 0, sx = 0, sy = 0;
	int w = surf->w - CK_Cross_max(x, -x), h = surf->h - CK_Cross_max(y, -y);
	if (x > 0)
	{
		dx = 0;
		sx = x;
	}
	else
	{
		dx = -x;
		sx = 0;
	}
	if (y > 0)
	{
		dy = 0;
		sy = y;
	}
	else
	{
		dy = -y;
		sy = 0;
	}
	VL_GC_SurfaceToSelf(surface, dx, dy, sx, sy, w, h);
#ifdef DEBUG_HEAP
	VL_GC_CheckDst(surf, "ScrollSurface", 0);
#endif
}

extern void GC_UpdateTimeCount(void);
#define VL_GC_UpdateTime GC_UpdateTimeCount

/* One output row (320 words = 640 pixels) from one source row. */
static void GC_BuildRow(uint32_t *d, const uint8_t *src)
{
	if (gc_optCrt)
	{
		/* CRT look: 3-tap Gauss (sigma 0.5, weights 14/100/14 of 128, like the MiSTer's GS_Sharpness_050) over the
		 * 640 output pixels. Each source pixel is two output pixels, so only the outer neighbours differ. */
		for (int x = 0; x < VL_EGAVGA_GFX_WIDTH; ++x)
		{
			int a = src[x] & 15, l = src[x - (x > 0)] & 15, r = src[x + (x < VL_EGAVGA_GFX_WIDTH - 1)] & 15;
			int y0 = (114 * gc_py[a] + 14 * gc_py[l]) >> 7, y1 = (114 * gc_py[a] + 14 * gc_py[r]) >> 7;
			int u = (114 * gc_pu[a] + 7 * (gc_pu[l] + gc_pu[r])) >> 7, v = (114 * gc_pv[a] + 7 * (gc_pv[l] + gc_pv[r])) >> 7;
			d[x] = ((uint32_t)y0 << 24) | ((uint32_t)u << 16) | ((uint32_t)y1 << 8) | (uint32_t)v;
		}
		return;
	}
	if (!gc_optSmooth)
	{
		for (int x = 0; x < VL_EGAVGA_GFX_WIDTH; ++x)
			d[x] = gc_pal[src[x] & 15];
		return;
	}
	for (int x = 0; x < VL_EGAVGA_GFX_WIDTH; ++x)
	{
		int a = src[x] & 15, b = src[x + (x < VL_EGAVGA_GFX_WIDTH - 1)] & 15;
		/* left pixel = source pixel, right pixel = halfway to the next one; chroma is shared */
		d[x] = ((uint32_t)gc_py[a] << 24) | ((uint32_t)((gc_pu[a] * 3 + gc_pu[b]) >> 2) << 16) |
		       ((uint32_t)((gc_py[a] + gc_py[b]) >> 1) << 8) | (uint32_t)((gc_pv[a] * 3 + gc_pv[b]) >> 2);
	}
}

static inline uint32_t GC_Avg(uint32_t a, uint32_t b)
{
	return ((a >> 1) & 0x7F7F7F7F) + ((b >> 1) & 0x7F7F7F7F) + (a & b & 0x01010101);
}

static inline uint32_t GC_Dim(uint32_t w)
{
	uint32_t y0 = (((w >> 24) - 16) * 5 >> 3) + 16, y1 = ((((w >> 8) & 255) - 16) * 5 >> 3) + 16;
	return (y0 << 24) | (w & 0x00FF00FF) | (y1 << 8);
}

/* Adaptive scanline: the gap is 40% darker for dark pixels, but bright pixels bloom into it (down to 20%),
 * roughly what the MiSTer's SLA_Dk_040 filter does. */
static inline uint32_t GC_DimAdaptive(uint32_t w)
{
	uint32_t y0 = (w >> 24) - 16, y1 = ((w >> 8) & 255) - 16;
	uint32_t k0 = 256 - (102 - (y0 * 51) / 219), k1 = 256 - (102 - (y1 * 51) / 219);
	return (((y0 * k0 >> 8) + 16) << 24) | (w & 0x00FF00FF) | (((y1 * k1 >> 8) + 16) << 8);
}

static void VL_GC_Present(void *surface, int scrlX, int scrlY, bool singleBuffered)
{
	(void)singleBuffered;
	VL_GC_Surface *surf = (VL_GC_Surface *)surface;
	uint32_t *fb = (uint32_t *)gc_xfb[gc_fb];
	const uint32_t rowwords = GC_XFB_W / 2;
	static uint32_t rowbuf[2][VL_EGAVGA_GFX_WIDTH];

	if (!gc_optLoaded)
		GC_LoadOptions();

	GC_BuildRow(rowbuf[0], (const uint8_t *)surf->data + scrlY * surf->w + scrlX);
	for (int y = 0; y < VL_EGAVGA_GFX_HEIGHT; ++y)
	{
		uint32_t *cur = rowbuf[y & 1], *nxt = rowbuf[(y & 1) ^ 1];
		if (gc_optSmooth)
		{
			int ny = (y < VL_EGAVGA_GFX_HEIGHT - 1) ? y + 1 : y;
			GC_BuildRow(nxt, (const uint8_t *)surf->data + (scrlY + ny) * surf->w + scrlX);
		}
		/* 200 source rows -> 480 lines (x2.4: alternately 2 and 3 lines), which gives the 4:3 picture of a VGA monitor */
		int first = y * 12 / 5, last = (y + 1) * 12 / 5;
		for (int l = first; l < last; ++l)
		{
			uint32_t *d = fb + l * rowwords;
			/* Scanlines are tied to the output line, not to the source row: the XFB is interlaced, so a pattern of
			 * dark line pairs (2 of every 4 lines) shows the same in both fields instead of crawling/flickering. */
			bool dim = (gc_optScanlines || gc_optCrt) && (l & 2);
			bool blend = gc_optSmooth && !gc_optCrt && l == last - 1;
			if (!dim && !blend)
			{
				memcpy(d, cur, rowwords * 4);
				continue;
			}
			/* written once (the XFB is uncached, so never read it back) */
			for (int x = 0; x < (int)rowwords; ++x)
			{
				uint32_t v = blend ? GC_Avg(cur[x], nxt[x]) : cur[x];
				d[x] = dim ? (gc_optCrt ? GC_DimAdaptive(v) : GC_Dim(v)) : v;
			}
		}
		if (!gc_optSmooth && y < VL_EGAVGA_GFX_HEIGHT - 1)
			GC_BuildRow(nxt, (const uint8_t *)surf->data + (scrlY + y + 1) * surf->w + scrlX);
	}

#ifdef DEBUG_HEAP
	{
		extern void dbg_heap_check(const char *);
		dbg_heap_check("present");
	}
#endif
	DCFlushRange(fb, GC_XFB_W * GC_XFB_H * 2);
	VIDEO_SetNextFramebuffer(fb);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	gc_fb ^= 1;
	VL_GC_UpdateTime();
}

void VL_GC_FlushParams()
{
}

void VL_GC_WaitVBLs(int vbls)
{
	VL_GC_UpdateTime();
	uint32_t target = SD_GetTimeCount() + CK_Cross_max(vbls, 1);
	while (SD_GetTimeCount() < target)
	{
		VIDEO_WaitVSync();
		VL_GC_UpdateTime();
	}
}

// Unfortunately, we can't take advantage of designated initializers in C++.
VL_Backend vl_gc_backend =
	{
		/*.setVideoMode =*/&VL_GC_SetVideoMode,
		/*.createSurface =*/&VL_GC_CreateSurface,
		/*.destroySurface =*/&VL_GC_DestroySurface,
		/*.getSurfaceMemUse =*/&VL_GC_GetSurfaceMemUse,
		/*.getSurfaceDimensions =*/&VL_GC_GetSurfaceDimensions,
		/*.refreshPaletteAndBorderColor =*/&VL_GC_RefreshPaletteAndBorderColor,
		/*.surfacePGet =*/&VL_GC_SurfacePGet,
		/*.surfaceRect =*/&VL_GC_SurfaceRect,
		/*.surfaceRect_PM =*/&VL_GC_SurfaceRect_PM,
		/*.surfaceToSurface =*/&VL_GC_SurfaceToSurface,
		/*.surfaceToSelf =*/&VL_GC_SurfaceToSelf,
		/*.unmaskedToSurface =*/&VL_GC_UnmaskedToSurface,
		/*.unmaskedToSurface_PM =*/&VL_GC_UnmaskedToSurface_PM,
		/*.maskedToSurface =*/&VL_GC_MaskedToSurface,
		/*.maskedBlitToSurface =*/&VL_GC_MaskedBlitToSurface,
		/*.bitToSurface =*/&VL_GC_BitToSurface,
		/*.bitToSurface_PM =*/&VL_GC_BitToSurface_PM,
		/*.bitXorWithSurface =*/&VL_GC_BitXorWithSurface,
		/*.bitBlitToSurface =*/&VL_GC_BitBlitToSurface,
		/*.bitInvBlitToSurface =*/&VL_GC_BitInvBlitToSurface,
		/*.scrollSurface =*/&VL_GC_ScrollSurface,
		/*.present =*/&VL_GC_Present,
		/*.getActiveBufferId =*/&VL_GC_GetActiveBufferId,
		/*.getNumBuffers =*/&VL_GC_GetNumBuffers,
		/*.syncBuffers =*/&VL_GC_SyncBuffers,
		/*.updateRect =*/&VL_GC_UpdateRect,
		/*.flushParams =*/&VL_GC_FlushParams,
		/*.waitVBLs =*/&VL_GC_WaitVBLs};

VL_Backend *VL_Impl_GetBackend()
{
	return &vl_gc_backend;
}
