/* USA 0057F6C0: the projection matrix of a perspective camera (the engine's PerspectiveProjection),
 * with the two ways the port shows more of the world on the top screen:
 *
 *     widescreen   the top screen is wider, so the view is widened to match (more at the sides)
 *     zoom out     the view angle is opened both ways: everything smaller, more of it fits
 *                  (menu Video > Zoom out, PageUp / PageDown)
 *
 * Only projections with the top screen's shape (400 x 240) change; the bottom screen and square render
 * targets keep the game's view. The culling projection gets the same factors (tools/recomp/translate.py
 * INSN_HOOKS at 001320F8 / 00132100), so what enters the wider view is drawn.
 *
 * The game rebuilds a matrix only while its projection is marked dirty, so each top-screen projection is
 * remembered with the view it was built for; albw_view_refresh (render.c, every frame) marks the ones
 * that no longer match the settings.
 */
#include <stddef.h>
#include <stdint.h>

float albw_ws_factor(void);     /* render.c: how much wider the top screen is (1 = not widescreen) */
float albw_view_zoom(void);     /* platform.c: 1 = the game's own view, 2 = twice as much each way */

typedef struct {
    uint32_t vtable;            /* +0x00 */
    uint8_t matrix_dirty;       /* +0x04  set: the matrix is rebuilt at its next use */
    uint8_t unused0[0x94 - 0x05];
    float near_distance;        /* +0x94 */
    float far_distance;         /* +0x98 */
    uint8_t unused1[0xA8 - 0x9C];
    float tan_half_fovy;        /* +0xA8  tangent of half the vertical view angle */
    float aspect;               /* +0xAC  width / height */
    float offset_x;             /* +0xB0  shift of the view, as a share of its width ... */
    float offset_y;             /* +0xB4  ... and of its height */
} PerspectiveProjection;

_Static_assert(offsetof(PerspectiveProjection, near_distance) == 0x94, "PerspectiveProjection layout");
_Static_assert(offsetof(PerspectiveProjection, tan_half_fovy) == 0xA8, "PerspectiveProjection layout");
_Static_assert(offsetof(PerspectiveProjection, offset_y) == 0xB4, "PerspectiveProjection layout");

#define PROJ(a) ((PerspectiveProjection *)(uintptr_t)(uint32_t)(a))

/* ------------------------------------------------------------------ which projections need a rebuild */

#define REMEMBERED 64
static struct { uint32_t projection, vtable; float view; } g_proj[REMEMBERED];

static float current_view(void) { return albw_ws_factor() + albw_view_zoom() * 8.0f; }   /* widening is 1..2 */

static int still_there(int i) { return g_proj[i].projection && PROJ(g_proj[i].projection)->vtable == g_proj[i].vtable; }

static void remember(uint32_t addr) {
    int slot = -1;
    for (int i = 0; i < REMEMBERED; i++) {
        if (g_proj[i].projection == addr) { slot = i; break; }
        if (slot < 0 && !still_there(i)) slot = i;
    }
    if (slot < 0) return;
    g_proj[slot].projection = addr;
    g_proj[slot].vtable = PROJ(addr)->vtable;
    g_proj[slot].view = current_view();
}

void albw_view_refresh(void) {
    float view = current_view();
    for (int i = 0; i < REMEMBERED; i++) {
        if (!g_proj[i].projection) continue;
        if (!still_there(i)) g_proj[i].projection = 0;
        else if (g_proj[i].view != view) PROJ(g_proj[i].projection)->matrix_dirty = 1;
    }
}

/* ------------------------------------------------------------------ the matrix */

static int has_top_screen_shape(float aspect) { return aspect > 1.66f && aspect < 1.672f; }

/* 4 x 4 perspective matrix, row by row, from the edges of the near plane */
static void write_matrix(float *m, float n, float f, float l, float r, float b, float t) {
    float pw = 1.0f / (r - l), ph = 1.0f / (t - b), pd = 1.0f / (f - n);
    m[0] = n * pw * 2.0f; m[1] = 0.0f;           m[2] = (r + l) * pw;  m[3] = 0.0f;
    m[4] = 0.0f;          m[5] = n * ph * 2.0f;  m[6] = (t + b) * ph;  m[7] = 0.0f;
    m[8] = 0.0f;          m[9] = 0.0f;           m[10] = -(f * pd);    m[11] = -(f * n * pd);
    m[12] = 0.0f;         m[13] = 0.0f;          m[14] = -1.0f;        m[15] = 0.0f;
}

uint32_t func_0057F6C0(uint32_t projection, uint32_t matrix) {
    PerspectiveProjection *p = PROJ(projection);
    float height = p->near_distance * p->tan_half_fovy * 2.0f;
    float aspect = p->aspect;
    if (has_top_screen_shape(aspect)) {
        remember(projection);
        height *= albw_view_zoom();
        aspect *= albw_ws_factor();
    }
    float width = height * aspect;
    float cx = p->offset_x * width, cy = p->offset_y * height;
    write_matrix((float *)(uintptr_t)matrix, p->near_distance, p->far_distance,
                 cx - width * 0.5f, cx + width * 0.5f, cy - height * 0.5f, cy + height * 0.5f);
    return projection;
}
