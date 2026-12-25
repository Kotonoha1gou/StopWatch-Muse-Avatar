/* StopWatch 64x64 palette renderer. The generic sprites are generated
 * by tools/robot.py via tools/customize.py. Supply your own PNG with tools/customize.py.
 * Framebuffer palette layout:
 *   0..15   reserved: background glow ramp, halo, sparkle colours
 *   16..127 the current sprite frame's palette (<= 112 colours, offset 16)
 *
 * Two independent look tweaks, each removable on its own:
 *   DIM_FACTOR (below): grid-edge dimming of the scaled output. Was
 *     0.72, which muted the character on the real LCD; now 0.85.
 *     Set it back to 0.72f to restore the old scanline feel.
 *   SAT_BOOST (below): saturation lift applied to sprite colours as
 *     their palette is converted to RGB565. 1.22 = +22%. Set it to
 *     1.0f to disable; background colours are never boosted.
 */

#include "muse_pixel.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sakuramochi_sprites.h"



#define W MUSE_PX_W
#define H MUSE_PX_H
#define TAU 6.2831853f

/* ---------------------------------------------------------------------------
 * Palette
 * ------------------------------------------------------------------------- */

enum {
    C_BGG0 = 0,   /* background glow ramp: centre glow ... */
    C_BGG_LAST = 9, /* ... to deep indigo edge (10 steps) */
    C_HALO_D = 10,  /* halo dot, dim */
    C_HALO_M,       /* halo dot, mid */
    C_SPKD,         /* sparkle dim */
    C_SPKM,         /* sparkle mid */
    C_SPKB,         /* sparkle bright core */
    C_WHITE,
    C_RESERVED = 16,
};

#define BG_STEPS (C_BGG_LAST - C_BGG0 + 1)

/* Grid-edge dimming in muse_pixel_scale's palette variant. 0.72 (the old
 * value) muted the character on the real panel; 0.85 keeps a hint of the
 * retro grid while letting the colours read. Independent of SAT_BOOST. */
#define DIM_FACTOR 0.85f

/* Saturation lift for sprite colours at RGB565 palette conversion time:
 * 1.22 = +22% chroma around each colour's own luminance, with a guard
 * that fades the lift out for pale colours so sakura pink stays pale
 * instead of going fluorescent. 1.0f disables it entirely. */
#define SAT_BOOST 1.22f

#define PAL_COUNT 128
#define SPR_BASE C_RESERVED

typedef struct {
    float r, g, b;
} rgb_t;

/* Per-mode accents, kept from the bundled renderer so the UI around the
 * avatar matches what it showed with the default character. */
typedef struct {
    uint32_t f[4];
    uint32_t acc;
} scheme_t;

static const scheme_t SCHEMES[MUSE_MODE_COUNT] = {
    [MUSE_MODE_BOOT]      = { { 0xffffff, 0xcfe0ff, 0x8fa8ff, 0x5a5fe0 }, 0xa9c0ff },
    [MUSE_MODE_IDLE]      = { { 0xf4e8ff, 0xc7a4ff, 0x9a6bff, 0x5b3fd9 }, 0xa77dff },
    [MUSE_MODE_LISTENING] = { { 0xe8faff, 0x8fdcff, 0x3fa2ff, 0x2a5bd7 }, 0x5cb8ff },
    [MUSE_MODE_THINKING]  = { { 0xffe6ff, 0xff9cf0, 0xd35bff, 0x7a2bd9 }, 0xe07bff },
    [MUSE_MODE_SPEAKING]  = { { 0xeafff4, 0x9ff5cf, 0x3fd9a0, 0x1f9a7a }, 0x6ff0bf },
    [MUSE_MODE_ERROR]     = { { 0xffd6d6, 0xff6b6b, 0xc7304a, 0x6b1a3a }, 0xff5c5c },
    [MUSE_MODE_OFF]       = { { 0xd8d4ff, 0x8f86d9, 0x5a4fb0, 0x2e2870 }, 0x7c72d0 },
};

/* THINKING while Muse works on a call (pose->working). */
static const scheme_t WORKING_SCHEME = { { 0xfff4dc, 0xffcf7a, 0xffa23f, 0xc9651f }, 0xffb54d };

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    return SCHEMES[mode < MUSE_MODE_COUNT ? mode : MUSE_MODE_IDLE].acc;
}

uint32_t muse_pixel_working_accent(void)
{
    return WORKING_SCHEME.acc;
}

/*
 * Sparkle tints per mode (bright, mid), following the colour coding the
 * sprites themselves use: idle white/pale blue, speaking yellow, listening
 * light blue, thinking purple, happy pink.
 */
typedef struct {
    uint32_t bright, mid;
} tint_t;

static const tint_t TINTS[MUSE_MODE_COUNT] = {
    [MUSE_MODE_BOOT]      = { 0xffffff, 0xcfe0ff },
    [MUSE_MODE_IDLE]      = { 0xffffff, 0xd8ecff },
    [MUSE_MODE_LISTENING] = { 0xcdf3ff, 0x6fd3ff },
    [MUSE_MODE_THINKING]  = { 0xf0d0ff, 0xb678ff },
    [MUSE_MODE_SPEAKING]  = { 0xfff3b0, 0xffe066 },
    [MUSE_MODE_ERROR]     = { 0xffe2e2, 0xff9d9d },
    [MUSE_MODE_OFF]       = { 0xbfc4e8, 0x7c72d0 },
};
static const tint_t HAPPY_TINT = { 0xffd3ec, 0xff7ac0 };

/* The theme hook's colour is kept, but only as the weak edge hint
 * described in fill_reserved_palette(). */
static uint32_t s_background;
void muse_pixel_set_background(uint32_t rgb) { s_background = rgb & 0xffffff; }

static uint16_t s_pal[PAL_COUNT];
static uint16_t s_pal_dim[PAL_COUNT];
static uint8_t s_fb[W * H];

static inline rgb_t hex_rgb(uint32_t c)
{
    return (rgb_t){ (float)((c >> 16) & 0xff), (float)((c >> 8) & 0xff), (float)(c & 0xff) };
}

static inline rgb_t mix(rgb_t a, rgb_t b, float t)
{
    return (rgb_t){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}

static inline rgb_t scale_rgb(rgb_t a, float k)
{
    return (rgb_t){ a.r * k, a.g * k, a.b * k };
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float luminance(rgb_t c)
{
    return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
}

/*
 * Saturation lift around the colour's own luminance (hue and lightness
 * stay put, only chroma grows). Pale colours get a faded lift via the
 * luminance guard, and any channel that would leave [0, 255] pulls the
 * chroma back proportionally instead of clipping, so the delicate
 * crystal gradients keep their steps.
 */
static rgb_t sat_boost(rgb_t c, float k)
{
    if (k <= 1.0f) {
        return c;
    }
    float lum = luminance(c);
    float guard = 1.0f - 0.5f * clampf((lum - 170.0f) / 85.0f, 0.0f, 1.0f);
    float f = 1.0f + (k - 1.0f) * guard;
    rgb_t o = { lum + (c.r - lum) * f, lum + (c.g - lum) * f, lum + (c.b - lum) * f };
    float hi = fmaxf(o.r, fmaxf(o.g, o.b));
    if (hi > 255.0f && hi > lum) {
        float s = (255.0f - lum) / (hi - lum);
        o.r = lum + (o.r - lum) * s;
        o.g = lum + (o.g - lum) * s;
        o.b = lum + (o.b - lum) * s;
    }
    float lo = fminf(o.r, fminf(o.g, o.b));
    if (lo < 0.0f && lo < lum) {
        float s = lum / (lum - lo);
        o.r = lum + (o.r - lum) * s;
        o.g = lum + (o.g - lum) * s;
        o.b = lum + (o.b - lum) * s;
    }
    return o;
}

static inline uint16_t to565(rgb_t c)
{
    int r = (int)(c.r + 0.5f), g = (int)(c.g + 0.5f), b = (int)(c.b + 0.5f);
    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline rgb_t rgb_from565(uint16_t v)
{
    int r = (v >> 11) & 0x1f, g = (v >> 5) & 0x3f, b = v & 0x1f;
    return (rgb_t){ (float)((r << 3) | (r >> 2)), (float)((g << 2) | (g >> 4)),
                    (float)((b << 3) | (b >> 2)) };
}

static inline void px(int x, int y, uint8_t c)
{
    if ((unsigned)x < W && (unsigned)y < H) {
        s_fb[y * W + x] = c;
    }
}

/* Cheap deterministic pseudo-random (blink timing), as in the default. */
static uint32_t s_rng = 0x9e3779b9u;
static float frand(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xffffff) / (float)0x1000000;
}

/* Stable per-position hash so background sparkles don't jump around. */
static inline uint32_t hash16(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (h ^ (h >> 16)) & 0xffff;
}

/* ---------------------------------------------------------------------------
 * Palette assembly
 * ------------------------------------------------------------------------- */

/* Live sparkle tint, blended toward the current mode's tint like the
 * default renderer blends its scheme. s_tint[0] = bright, [1] = mid. */
static rgb_t s_tint[2];
static bool s_tint_init;

static void fill_reserved_palette(const tint_t *target, float dt, float bright)
{
    rgb_t tgt[2] = { hex_rgb(target->bright), hex_rgb(target->mid) };
    float k = s_tint_init ? 1.0f - expf(-dt * 7.0f) : 1.0f;
    for (int i = 0; i < 2; i++) {
        s_tint[i] = mix(s_tint[i], tgt[i], k);
    }
    s_tint_init = true;

    /*
     * Backdrop: flat black on every ramp step (v3, see the file header).
     * The theme colour from muse_pixel_set_background() is ignored now:
     * any tint in the fill would make the square visible again. The halo
     * and sparkle dim colours are mixed up from the same black, so the
     * dots fade into the screen instead of into a coloured box.
     */
    rgb_t base = hex_rgb(0x000000);
    (void)s_background;

    rgb_t pal[PAL_COUNT];
    memset(pal, 0, sizeof(pal));
    for (int i = 0; i < BG_STEPS; i++) {
        pal[C_BGG0 + i] = base;
    }
    /* Halo dots: cool pale, like the stock avatar's dotted ring, with
     * just a touch of the mode tint. */
    rgb_t halo = mix(hex_rgb(0xcddcf8), s_tint[1], 0.20f);
    pal[C_HALO_D] = mix(base, halo, 0.38f);
    pal[C_HALO_M] = scale_rgb(halo, 0.92f);
    pal[C_SPKD] = mix(base, s_tint[1], 0.55f);
    pal[C_SPKM] = s_tint[1];
    pal[C_SPKB] = s_tint[0];
    pal[C_WHITE] = hex_rgb(0xffffff);
    /* Only the idle fireflies use the previously black indices 1..6. */
    rgb_t blush = hex_rgb(0xffb2d7), ice = hex_rgb(0xbaddff);
    for (int i=0; i<3; ++i) {
        pal[1+i] = scale_rgb(blush, 0.35f + 0.30f*i);
        pal[4+i] = scale_rgb(ice,   0.35f + 0.30f*i);
    }

    for (int i = 0; i < C_RESERVED; i++) {
        rgb_t c = scale_rgb(pal[i], bright);
        s_pal[i] = to565(c);
        s_pal_dim[i] = to565(scale_rgb(c, DIM_FACTOR));
    }
}

static void load_sprite_palette(const sakura_frame_t *f, float bright)
{
    for (int i = 0; i < f->palette_count; i++) {
        /* The sprite colours get the saturation lift as they are
         * converted (the stored palette is RGB565); the backdrop
         * palette above is authored colour and stays unboosted. */
        rgb_t c = sat_boost(rgb_from565(f->palette[i]), SAT_BOOST);
        c = scale_rgb(c, bright);
        s_pal[SPR_BASE + i] = to565(c);
        s_pal_dim[SPR_BASE + i] = to565(scale_rgb(c, DIM_FACTOR));
    }
}

/* ---------------------------------------------------------------------------
 * Background: flat black ("transparent"), twinkling halo ring, sparkles
 * ------------------------------------------------------------------------- */

static void draw_background(float t, float drift)
{
    /* Flat black fill (v3): the "transparent" backdrop. Only the dotted
     * halo and the sparkles below draw anything over it. */
    memset(s_fb, C_BGG0, sizeof(s_fb));

    /*
     * Dotted halo disc behind the character, modelled on the stock
     * avatar's look (the user's photo, 2026-11-22 19:38): a disc of
     * small pale-blue dots filling the area behind Sakuramochi and
     * peeking out around the silhouette. Dots sit on a 3 px grid; each
     * twinkles on its own phase, and the disc's edge thins out by hash
     * so it never reads as a hard circle. The sprite is blitted over
     * the centre, so only the ring around the body stays visible.
     */
    for (int gy = 0; gy < 22; gy++) {
        for (int gx = 0; gx < 22; gx++) {
            int x = 2 + gx * 3 + ((gy & 1) ? 1 : 0);
            int y = 2 + gy * 3;
            float dx = (x - 32.0f) / 28.0f, dy = (y - 31.0f) / 26.0f;
            float r2 = dx * dx + dy * dy;
            if (r2 > 1.0f) {
                continue;
            }
            uint32_t h = hash16(gx * 41 + 11, gy * 29 + 7);
            if (r2 > 0.72f && (h % 100) < (uint32_t)((r2 - 0.72f) * 260.0f)) {
                continue;   /* thinning toward the edge */
            }
            float tw = 0.5f + 0.5f * sinf(t * 1.5f + (float)(h >> 9) * (TAU / 32.0f));
            if (tw > 0.62f) {
                px(x, y, C_HALO_M);
            } else if (tw > 0.30f) {
                px(x, y, C_HALO_D);
            }
        }
    }

    /*
     * Halo: a dotted ring around the character, like the stock
     * avatar's. Each dot twinkles on its own slow phase and the whole
     * ring breathes gently; a few dimmer dots sit on an inner ring for
     * depth. Dots under the sprite are blitted over.
     */
    float breathe = 0.85f + 0.15f * sinf(t * 0.9f);
    for (int i = 0; i < 32; i++) {
        uint32_t h = hash16(i * 31 + 7, i * 17 + 53);
        bool inner = i >= 24;
        float ang = (float)(i % 24) * (TAU / 24.0f) + (float)(h % 100) * 0.0012f;
        float rad = inner ? 19.5f + (float)((h >> 4) % 4)
                          : 26.5f + (float)((h >> 4) % 6);
        /* R3. Move the halo on a different cycle from the twinkling. */
        if (drift > 0) {
            float phase = (float)i * 2.39996323f;
            ang += drift * 0.15f * sinf(0.62f*t + phase);
            rad += drift * (1.6f*sinf(t*1.05f) + 1.1f*sinf(t*1.42f + phase));
        }
        int x = (int)(32.0f + cosf(ang) * rad + 0.5f);
        int y = (int)(31.0f + sinf(ang) * rad * 0.94f + 0.5f);
        float tw = 0.5f + 0.5f * sinf(t * 1.6f + (float)(h >> 10) * (TAU / 16.0f));
        float lvl = tw * breathe * (inner ? 0.7f : 1.0f);
        if (lvl > 0.82f) {
            px(x, y, C_SPKB);
            px(x + 1, y, C_HALO_M);
            px(x - 1, y, C_HALO_M);
            px(x, y + 1, C_HALO_M);
            px(x, y - 1, C_HALO_M);
        } else if (lvl > 0.55f) {
            px(x, y, C_HALO_M);
        } else if (lvl > 0.32f) {
            px(x, y, C_HALO_D);
        }
    }

    /* Little points of light drift up the two margins. Keep the original
     * 64x64 framebuffer, and draw the opaque sprite last to protect the face.
     * Positions wrap only while invisible so no new sparkle pops in. */
    if (drift > 0) {
        for (int i=0; i<14; ++i) {
            float phase = 2.39996323f*i;
            float cycle = t*(0.088f+0.014f*(i%4)) + i*0.38196601f;
            float age = cycle - floorf(cycle);
            float alpha = sinf(age*3.14159265f)*drift;
            if (alpha < 0.13f) continue;
            int y = (int)(60.5f - 56.0f*age + 1.1f*sinf(t*1.86f + phase));
            int x = 5 + (i*7)%8 + (int)roundf(2.8f*sinf(t*0.97f + phase));
            if (i&1) x = 63-x;
            unsigned base = (i&2) ? 1 : 4;
            px(x,y,base+(alpha>0.70f?2:alpha>0.37f?1:0));
            float glint = alpha*(0.60f+0.40f*sinf(t*2.16f+phase));
            if (glint>0.50f) {
                px(x,y,C_WHITE);
                px(x,y-1,base+1); px(x,y+1,base+1);
                px(x-1,y,base); px(x+1,y,base);
                if (glint>0.82f) { px(x,y-2,base); px(x,y+2,base); }
            }
        }
        return;
    }
    /* Sparkles: fixed spots, twinkling on their own phases. The sprite is
     * blitted over them, so they show in the margins around the character. */
    for (int i = 0; i < 14; i++) {
        uint32_t h = hash16(i * 7 + 3, i * 13 + 91);
        int x = 3 + (int)(h % 58);
        int y = 2 + (int)((h >> 6) % 36);
        float tw = 0.5f + 0.5f * sinf(t * 2.2f + (float)(h >> 12) * (TAU / 16.0f));
        if (tw > 0.78f) {
            px(x, y, C_SPKB);
            px(x + 1, y, C_SPKM);
            px(x - 1, y, C_SPKM);
            px(x, y + 1, C_SPKM);
            px(x, y - 1, C_SPKM);
            if (tw > 0.93f) {
                px(x + 2, y, C_SPKD);
                px(x - 2, y, C_SPKD);
                px(x, y + 2, C_SPKD);
                px(x, y - 2, C_SPKD);
            }
        } else if (tw > 0.5f) {
            px(x, y, C_SPKM);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Sprite blit
 * ------------------------------------------------------------------------- */

static void blit(const sakura_frame_t *f, float bright)
{
    load_sprite_palette(f, bright);
    for (int i = 0; i < W * H; i++) {
        uint8_t v = f->pixels[i];
        if (v) {
            s_fb[i] = (uint8_t)(SPR_BASE + v - 1);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Frame sequencing
 * ------------------------------------------------------------------------- */

/* Frame groups are contiguous in the SAKURA_FRAMES enum (see the header). */
static float s_next_blink = -1.0f;
static float s_blink_start = -10.0f;
/* Close between phrases once a spoken reply has started. */
static bool s_speak_heard;
// Only an explicit short tap arms this animation. Voice completion also
// updates the SDK happiness value, so it must not be used as a touch event.
static int s_touch_frame = -1;

static int pick_frame(const muse_pose_t *p)
{
    muse_mode_t mode = p->mode;
    float mt = p->mode_t;
    float t = p->t;

    if (mode != MUSE_MODE_SPEAKING) {
        s_speak_heard = false;
    }

    switch (mode) {
    case MUSE_MODE_BOOT:
        /* Wake-up: closed -> half -> open over ~1.6 s, then idle art. */
        if (mt < 0.45f) {
            return SAK_FR_BOOT_CLOSED;
        }
        if (mt < 0.65f) {
            return SAK_FR_BOOT_HALF;
        }
        if (mt < 1.6f) {
            return SAK_FR_BOOT_OPEN;
        }
        return SAK_FR_IDLE_F0 + (int)(t / 0.6f) % 3;

    case MUSE_MODE_IDLE:
        if (s_touch_frame>=0) return s_touch_frame;
        if (s_next_blink < 0) {
            s_next_blink = t + 1.5f;
        }
        if (t >= s_next_blink) {
            s_blink_start = t;
            s_next_blink = t + 2.0f + frand() * 3.0f;   /* every 2-5 s */
        }
        float bt = t - s_blink_start;
        if (bt < 0.09f) {
            return SAK_FR_BLINK_HALF;
        }
        if (bt < 0.18f) {
            return SAK_FR_BLINK_CLOSED;
        }
        if (bt < 0.27f) {
            return SAK_FR_BLINK_HALF;
        }
        return SAK_FR_IDLE_F0 + (int)(t / 0.6f) % 3;

    case MUSE_MODE_LISTENING:
        return SAK_FR_LISTEN_F0 + (int)(mt / 0.35f) % 3;

    case MUSE_MODE_THINKING:
        return SAK_FR_THINK_F0 + (int)(mt / 0.4f) % 3;

    case MUSE_MODE_SPEAKING: {
        if (p->level > 0.05f) {
            s_speak_heard = true;
        }
        if (p->level <= 0.05f && s_speak_heard) {
            /* Audio-driven turn, quiet between phrases: closed mouth,
             * idle sparkles. A turn that has never carried audio is
             * silent text pacing - fall through and let the timer cycle
             * the mouth for as long as the turn lasts. */
            return SAK_FR_IDLE_F0 + (int)(t / 0.6f) % 3;
        }
        int sf = (int)(mt / 0.39f) % 3;          /* sparkle phase */
        int step = (int)(mt / 0.13f) % 5;        /* closed a i u e */
        switch (step) {
        case 1:
            return SAK_FR_SPEAK_A_F0 + sf;
        case 2:
            return SAK_FR_SPEAK_I_F0 + sf;
        case 3:
            return SAK_FR_SPEAK_U_F0 + sf;
        case 4:
            return SAK_FR_SPEAK_E_F0 + sf;
        default:
            return SAK_FR_IDLE_F0 + sf;
        }
    }

    case MUSE_MODE_ERROR: {
        /* Sweat frames at the approved GIF's uneven pace (300/180/380/220 ms). */
        float ph = fmodf(mt, 1.08f);
        int idx = ph < 0.30f ? 0 : ph < 0.48f ? 1 : ph < 0.86f ? 2 : 3;
        return SAK_FR_ERROR_F0 + idx;
    }

    case MUSE_MODE_OFF:
        /* Eyes closed, fading to dark (the fade is in the palette). */
        return SAK_FR_BLINK_CLOSED;

    default:
        return SAK_FR_IDLE_F0 + (int)(t / 0.6f) % 3;
    }
}


/* ---------------------------------------------------------------------------
 * Frame
 * ------------------------------------------------------------------------- */

/*
 * Screen pixel -> grid cell, with 0x80 set on a cell's last screen pixel.
 * When cells are 3+ pixels, that edge is drawn dimmer so the pixel grid
 * shows. (Same scheme as the bundled renderer.)
 */
#define MAP_MAX MUSE_PIXEL_MAX_PX
static uint8_t s_map[MAP_MAX];
static int s_size;

void muse_pixel_set_size(int px)
{
    s_size = px < MAP_MAX ? px : MAP_MAX;
    bool grid = s_size >= 3 * W;
    for (int i = 0; i < s_size; i++) {
        int cell = i * W / s_size;
        bool edge = grid && (i + 1) * W / s_size != cell;
        s_map[i] = (uint8_t)(cell | (edge ? 0x80 : 0));
    }
}

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int n = x1 - x0 + 1;
    const uint8_t *xmap = &s_map[x0];
    const uint16_t *prev = NULL;
    uint8_t prev_m = 0;
    for (int y = y0; y <= y1; y++, dst += stride_px) {
        uint8_t m = s_map[y];
        if (prev && m == prev_m) {
            memcpy(dst, prev, n * sizeof(uint16_t));
            continue;
        }
        const uint8_t *row = &s_fb[(m & 0x7f) * W];
        if (m & 0x80) {
            for (int i = 0; i < n; i++) {
                dst[i] = s_pal_dim[row[xmap[i] & 0x7f]];
            }
        } else {
            for (int i = 0; i < n; i++) {
                uint8_t xm = xmap[i];
                uint8_t c = row[xm & 0x7f];
                dst[i] = xm & 0x80 ? s_pal_dim[c] : s_pal[c];
            }
        }
        prev = dst;
        prev_m = m;
    }
}

void muse_pixel_render(const muse_pose_t *p)
{
    static float s_last_t;
    static bool s_init;
    float dt = s_init ? clampf(p->t - s_last_t, 0, 0.2f) : 0.04f;
    s_last_t = p->t;
    s_init = true;

    muse_mode_t mode = p->mode < MUSE_MODE_COUNT ? p->mode : MUSE_MODE_IDLE;

    /* Idle clock and display sleep are handled by the UI layer. */
    float bright = mode == MUSE_MODE_OFF ? clampf(1.0f - p->mode_t / 1.3f, 0, 1) : 1.0f;
    const tint_t *tint = &TINTS[mode];
    if (mode==MUSE_MODE_IDLE && s_touch_frame>=0) {
        tint = &HAPPY_TINT;
    }
    fill_reserved_palette(tint, dt, bright);

    float drift = (mode == MUSE_MODE_IDLE)
                  ? clampf(p->mode_t * 2.0f,0.0f,1.0f) : 0.0f;
    draw_background(p->t,drift);
    blit(&SAKURA_FRAMES[pick_frame(p)], bright);
}


uint16_t muse_pixel_cell_rgb565(int x, int y) {
    if ((unsigned)x >= W || (unsigned)y >= H) return 0;
    return s_pal[s_fb[y * W + x]];
}

#include "sakura_screen.inc"
