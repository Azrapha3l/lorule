/* USA 00171510: draw item of the wall painting (Link or Yuga merged into a wall).
 *
 * On the 3DS the painting model's draw item, when the model is visible in this draw layer and its
 * strip has triangles:
 *   1. sets up the material (001708A0, as for any model); its texture is the render texture Link's
 *      flat sprite is drawn into each frame (bound after load by 002D175C, word at model +0x1E8)
 *   2. writes the model matrix (model +0x1F0, 3x4) as raw GPU words to float uniforms from the
 *      register at *(item +0x98) +0x1A
 *   3. patches the strip's command block: vertex count = triangles * 3, bool-uniform word from +0x1E4
 *   4. CALLs the strip's command block (built each frame by the wall walker 001EA96C / 0043285C)
 *
 * The port's renderer runs recorded ops, not raw GPU words, so the recompiled function drew the strip
 * with a stale matrix and the load-time texture: no Link on the wall. This replacement records the
 * matrix as a uniform op (sdk/h3d.c h3d_rec_matrix34), refreshes the material's texture
 * (h3d_texture_word_check) and leaves the rest as the game does; the CALLed block is translated by
 * the renderer (sdk/h3d.c h3d_translate_call). Offsets: model = item[0x2B], strip buffers 2 x 0x28 at
 * model +0x17C (index +0x1CC), triangle count *(model +0x178). */
#include <stdint.h>

uint32_t func_001708A0(uint32_t item, uint32_t ctx, uint32_t a2, uint32_t a3);
uint32_t func_003CC1E4(uint32_t p, uint32_t n);
uint32_t func_003CC230(uint32_t p, uint32_t size_slot, uint32_t target, uint32_t size);
uint32_t h3d_rec_matrix34(uint32_t cmd, int reg, uint32_t mtx);
void h3d_texture_word_check(uint32_t word);
int h3d_blob_known(uintptr_t addr);
void h3d_blob_drop(uintptr_t addr);

#define W(a) (*(uint32_t *)(uintptr_t)(uint32_t)(a))

uint32_t func_00171510(uint32_t item, uint32_t layer, uint32_t ctx, uint32_t a3) {
    (void)a3;
    uint32_t *c = (uint32_t *)(uintptr_t)ctx;   /* draw context: [0] write pointer, [1] start, [2] block start, [3] size slot, [4] */
    uint32_t model = W(item + 0x2B * 4);
    typedef uint32_t (*VisFn)(uint32_t, uint32_t);
    VisFn visible = (VisFn)(uintptr_t)W(W(item) + 0x10);
    if (!visible(item, layer) || W(W(model + 0x178)) * 3 == 0) return 0;

    h3d_texture_word_check(W(model + 0x1E8));
    func_001708A0(item, ctx, 1, 0);

    int reg = *(uint8_t *)(uintptr_t)(W(item + 0x26 * 4) + 0x1A);
    c[0] = h3d_rec_matrix34(c[0], reg, model + 0x1F0);

    uint32_t buf = model + 0x17C;
    if (W(model + 0x1CC) < 2) buf += W(model + 0x1CC) * 0x28;
    W(W(buf + 0x1C)) = W(W(model + 0x178)) * 3;
    W(W(buf + 0x18)) = W(W(model + 0x1E4));

    uint32_t block = W(buf + 0x20), size8 = W(buf + 0x24);
    if (!block) return 1;
    /* the block is rebuilt here every frame; a decode registered at this heap address (a model that
     * used the memory before) would run instead of the strip */
    if (h3d_blob_known((uintptr_t)block)) h3d_blob_drop((uintptr_t)block);
    uint32_t slot = 0;
    uint32_t p = func_003CC1E4(c[0], ((c[0] - c[2]) & ~3u) + 0x18);
    c[0] = p;
    p = func_003CC230(p, (uint32_t)(uintptr_t)&slot, block, size8 << 2);
    c[0] = p;
    if (c[3]) W(c[3]) = (p - c[2]) >> 3;
    c[2] = c[0];
    c[3] = slot;
    if (!c[4]) c[4] = (c[0] - c[1]) & ~3u;
    return 1;
}
