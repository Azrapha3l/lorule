#ifndef ALBW_TEXSCALE_H
#define ALBW_TEXSCALE_H
#include <stdint.h>
/* Enlarge RGBA8 texels (w x h) by s (2 or 4) with clamped, sharpened bicubic (texscale.c).
 * wrap_s / wrap_t as RTexUnit (0 clamp, 1 border, 2 repeat, 3 mirrored repeat); sharpen 0..1.5.
 * Returns malloc'ed RGBA8 (w*s x h*s, same row order as src), or NULL. */
uint8_t *texscale_up(const uint8_t *src, int w, int h, int s, int wrap_s, int wrap_t, float sharpen);
#endif
