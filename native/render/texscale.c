/* Sharper textures without a texture pack (layout.cfg tex_upscale, Esc > Video > Textures).
 *
 * The game's textures are small (32..256 texels) and many are stretched over a large part of the
 * screen (grass, paths, the text-box pattern), where plain bilinear magnification looks soft. At upload
 * (render.c tex_upload) level 0 is enlarged 2x or 4x here and its mip levels are generated from it.
 *
 * Per output texel: Catmull-Rom bicubic (4x4 taps) on straight (not premultiplied) colour and alpha, as
 * the GPU's own bilinear filter does: many textures keep colour where alpha is 0 (alpha is a mask or
 * other data there), which premultiplying turned black; then sharpened against the bilinear value (out = bicubic + k (bicubic - bilinear)); then
 * clamped to the min / max of the 2x2 source texels around it, so neither the bicubic overshoot nor
 * the sharpening can ring or halo. Texture coordinates wrap the way the texture is sampled (repeat /
 * mirrored repeat for tiling textures, clamp otherwise), so tiling textures stay seamless.
 * Our own implementation (no emulator filter code). */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include "texscale.h"

/* wrap: 0 clamp-to-edge 1 clamp-to-border 2 repeat 3 mirrored-repeat (render.h RTexUnit) */
static inline int wrap_index(int i, int n, int wrap) {
    if (wrap == 2) {
        i %= n;
        return i < 0 ? i + n : i;
    }
    if (wrap == 3) {
        int p = 2 * n;
        i %= p;
        if (i < 0) i += p;
        return i < n ? i : p - 1 - i;
    }
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static inline void catmull_rom(float t, float w[4]) {
    float t2 = t * t, t3 = t2 * t;
    w[0] = 0.5f * (-t3 + 2.0f * t2 - t);
    w[1] = 0.5f * (3.0f * t3 - 5.0f * t2 + 2.0f);
    w[2] = 0.5f * (-3.0f * t3 + 4.0f * t2 + t);
    w[3] = 0.5f * (t3 - t2);
}

uint8_t *texscale_up(const uint8_t *src, int w, int h, int s, int wrap_s, int wrap_t, float sharpen) {
    if (!src || w <= 0 || h <= 0 || s < 2) return NULL;
    int ow = w * s, oh = h * s;
    float *pm = malloc((size_t)w * h * 4 * sizeof *pm);   /* RGBA, 0..1 */
    uint8_t *out = malloc((size_t)ow * oh * 4);
    int *xi = malloc((size_t)ow * 4 * sizeof *xi), *yi = malloc((size_t)oh * 4 * sizeof *yi);
    float *xw = malloc((size_t)ow * 4 * sizeof *xw), *yw = malloc((size_t)oh * 4 * sizeof *yw);
    float *xf = malloc((size_t)ow * sizeof *xf), *yf = malloc((size_t)oh * sizeof *yf);
    if (!pm || !out || !xi || !yi || !xw || !yw || !xf || !yf) {
        free(pm); free(out); free(xi); free(yi); free(xw); free(yw); free(xf); free(yf);
        return NULL;
    }
    for (size_t i = 0; i < (size_t)w * h * 4; i++) pm[i] = src[i] / 255.0f;
    /* per output column / row: the 4 source taps, their weights, and the bilinear fraction */
    for (int X = 0; X < ow; X++) {
        float u = (X + 0.5f) / s - 0.5f, fl = floorf(u);
        int x0 = (int)fl;
        xf[X] = u - fl;
        catmull_rom(xf[X], xw + X * 4);
        for (int k = 0; k < 4; k++) xi[X * 4 + k] = wrap_index(x0 - 1 + k, w, wrap_s);
    }
    for (int Y = 0; Y < oh; Y++) {
        float v = (Y + 0.5f) / s - 0.5f, fl = floorf(v);
        int y0 = (int)fl;
        yf[Y] = v - fl;
        catmull_rom(yf[Y], yw + Y * 4);
        for (int k = 0; k < 4; k++) yi[Y * 4 + k] = wrap_index(y0 - 1 + k, h, wrap_t);
    }
    for (int Y = 0; Y < oh; Y++) {
        const int *ry = yi + Y * 4;
        const float *wy = yw + Y * 4;
        float fy = yf[Y];
        for (int X = 0; X < ow; X++) {
            const int *rx = xi + X * 4;
            const float *wx = xw + X * 4;
            float fx = xf[X];
            float c[4] = {0, 0, 0, 0};
            for (int j = 0; j < 4; j++) {
                const float *row = pm + (size_t)ry[j] * w * 4;
                float r[4] = {0, 0, 0, 0};
                for (int i = 0; i < 4; i++) {
                    const float *p = row + rx[i] * 4;
                    r[0] += wx[i] * p[0]; r[1] += wx[i] * p[1]; r[2] += wx[i] * p[2]; r[3] += wx[i] * p[3];
                }
                c[0] += wy[j] * r[0]; c[1] += wy[j] * r[1]; c[2] += wy[j] * r[2]; c[3] += wy[j] * r[3];
            }
            /* the 2x2 source texels around the point: bilinear value and the clamp range */
            const float *p00 = pm + ((size_t)ry[1] * w + rx[1]) * 4, *p01 = pm + ((size_t)ry[1] * w + rx[2]) * 4;
            const float *p10 = pm + ((size_t)ry[2] * w + rx[1]) * 4, *p11 = pm + ((size_t)ry[2] * w + rx[2]) * 4;
            uint8_t *o = out + ((size_t)Y * ow + X) * 4;
            float res[4];
            for (int k = 0; k < 4; k++) {
                float bl = (p00[k] * (1 - fx) + p01[k] * fx) * (1 - fy) + (p10[k] * (1 - fx) + p11[k] * fx) * fy;
                float lo = fminf(fminf(p00[k], p01[k]), fminf(p10[k], p11[k]));
                float hi = fmaxf(fmaxf(p00[k], p01[k]), fmaxf(p10[k], p11[k]));
                float v = c[k] + sharpen * (c[k] - bl);
                res[k] = v < lo ? lo : v > hi ? hi : v;
            }
            for (int k = 0; k < 4; k++)
                o[k] = (uint8_t)(res[k] <= 0.0f ? 0 : res[k] >= 1.0f ? 255 : res[k] * 255.0f + 0.5f);
        }
    }
    free(pm); free(xi); free(yi); free(xw); free(yw); free(xf); free(yf);
    return out;
}
