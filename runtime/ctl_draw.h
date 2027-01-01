/* The live controller test's drawing for the pause menu (b24, 2026-12-11): the same drawings as Game Shelf's (ControllerTest.qml), from
   the same traced outlines (ctl_shapes.h): the controller as its kind, a line drawing seen from the front, every press filled red where
   that button sits, the sticks moving in their wells, trigger tabs above the bumpers filling as they are pulled. Included once by
   overlay.c, after its canvas and text helpers (C, CW, CH, blend, r_add, text_c). Our own anti-aliased path filling and stroking:
   curves are flattened to short lines; a fill counts 4 sub-rows a pixel with exact span ends, a stroke is the distance to each line. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ctl_shapes.h"

static int g_ct_two; /* 1: a Joy-Con kind is drawn as the Switch 2's (the caller sets it before ctl_draw) */
/* ---- the live state the drawing reads (ctl_draw sets it) ---- */
static uint64_t g_cb;    /* buttons by position (pad_layout.h bits; 8 / 9 the triggers past 7700), extras at PAD_EXTRA_SHIFT */
static uint32_t g_cx;    /* extra buttons as SDL numbers: bit 5 Home, bit 15 Capture */
static int32_t g_cax[6]; /* lx ly rx ry lt rt (SDL: y down) */
enum { CB_A = 1 << 0, CB_B = 1 << 1, CB_X = 1 << 2, CB_Y = 1 << 3, CB_LS = 1 << 4, CB_RS = 1 << 5, CB_L = 1 << 6, CB_R = 1 << 7,
       CB_ZL = 1 << 8, CB_ZR = 1 << 9, CB_PLUS = 1 << 10, CB_MINUS = 1 << 11, CB_LEFT = 1 << 12, CB_UP = 1 << 13, CB_RIGHT = 1 << 14,
       CB_DOWN = 1 << 15 };
#define CX_HOME (1u << 5)
#define CX_CAPTURE (1u << 15)
#define CB_TOUCH (1ull << (PAD_EXTRA_SHIFT + 4))
static int con(uint64_t m) { return (g_cb & m) != 0; }
static int conx(uint32_t m) { return (g_cx & m) != 0; }

#define CT_LINE 0xffb4b4bcu
#define CT_BODY 0xff1c1c20u
#define CT_LIT 0xffff2a37u

/* ---- the transform: design units (a 600 x 400 box) to canvas pixels; k its scale ---- */
static float g_ma, g_mb, g_mc, g_md, g_me, g_mf, g_mk;
static void ct_set(float ox, float oy, float k, float rot) {
  float c = cosf(rot), s = sinf(rot);
  g_ma = k * c, g_mb = k * s, g_mc = -k * s, g_md = k * c, g_me = ox, g_mf = oy, g_mk = k;
}
/* about (cx, cy) in design units: move it to screen (sx, sy), scale k, turn by rot */
static void ct_place(float sx, float sy, float k, float rot, float cx, float cy) {
  ct_set(0, 0, k, rot);
  g_me = sx - (g_ma * cx + g_mc * cy);
  g_mf = sy - (g_mb * cx + g_md * cy);
}
static void ct_xy(float x, float y, float* X, float* Y) {
  *X = g_ma * x + g_mc * y + g_me;
  *Y = g_mb * x + g_md * y + g_mf;
}

/* ---- the path: screen points ---- */
enum { CT_PTS = 8192 };
static float g_px[CT_PTS], g_py[CT_PTS];
static int g_pn;
static void cp_begin(void) { g_pn = 0; }
static void cp_pt(float x, float y) {
  if(g_pn < CT_PTS) ct_xy(x, y, &g_px[g_pn], &g_py[g_pn]), g_pn++;
}
/* a traced shape: the closed Catmull-Rom curve through its points */
static void cp_curve(const CsPoly* P) {
  cp_begin();
  int n = P->n;
  if(n < 3) return;
  const float* a = P->p;
#define PX(i) a[2 * (((i) + n) % n)]
#define PY(i) a[2 * (((i) + n) % n) + 1]
  for(int i = 0; i < n; i++) {
    float x0 = PX(i - 1), y0 = PY(i - 1), x1 = PX(i), y1 = PY(i), x2 = PX(i + 1), y2 = PY(i + 1), x3 = PX(i + 2), y3 = PY(i + 2);
    float c1x = x1 + (x2 - x0) / 6, c1y = y1 + (y2 - y0) / 6, c2x = x2 - (x3 - x1) / 6, c2y = y2 - (y3 - y1) / 6;
    float len = hypotf(x2 - x1, y2 - y1) * g_mk;
    int m = (int)(len / 3) + 1;
    if(m > 8) m = 8;
    for(int j = 0; j < m; j++) {
      float t = (float)j / m, u = 1 - t;
      cp_pt(u * u * u * x1 + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * x2,
            u * u * u * y1 + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * y2);
    }
  }
#undef PX
#undef PY
}
static void cp_arc(float cx, float cy, float r, float a0, float a1) { /* appended; angles in radians, y down (as the canvas) */
  int m = (int)(fabsf(a1 - a0) * r * g_mk / 3) + 4;
  if(m > 256) m = 256;
  for(int j = 0; j <= m; j++) {
    float a = a0 + (a1 - a0) * j / m;
    cp_pt(cx + r * cosf(a), cy + r * sinf(a));
  }
}
static void cp_circle(float x, float y, float r) {
  cp_begin();
  cp_arc(x, y, r, 0, 6.2831853f);
}
static void cp_rrect(float x, float y, float w, float h, float r) {
  cp_begin();
  if(r > w / 2) r = w / 2;
  if(r > h / 2) r = h / 2;
  cp_arc(x + w - r, y + r, r, -1.5707963f, 0);
  cp_arc(x + w - r, y + h - r, r, 0, 1.5707963f);
  cp_arc(x + r, y + h - r, r, 1.5707963f, 3.1415927f);
  cp_arc(x + r, y + r, r, 3.1415927f, 4.7123890f);
}

/* ---- filling and stroking the path ---- */
static float* g_cov;
static size_t g_covn;
static int cov_box(int* x0, int* y0, int* x1, int* y1, float pad) {
  float a = 1e9f, b = 1e9f, c = -1e9f, d = -1e9f;
  for(int i = 0; i < g_pn; i++) {
    a = fminf(a, g_px[i]), b = fminf(b, g_py[i]), c = fmaxf(c, g_px[i]), d = fmaxf(d, g_py[i]);
  }
  *x0 = (int)floorf(a - pad), *y0 = (int)floorf(b - pad), *x1 = (int)ceilf(c + pad) + 1, *y1 = (int)ceilf(d + pad) + 1;
  if(*x0 < 0) *x0 = 0;
  if(*y0 < 0) *y0 = 0;
  if(*x1 > CW) *x1 = CW;
  if(*y1 > CH) *y1 = CH;
  if(*x1 <= *x0 || *y1 <= *y0 || g_pn < 2) return 0;
  size_t need = (size_t)(*x1 - *x0) * (size_t)(*y1 - *y0);
  if(need > g_covn) {
    free(g_cov);
    g_cov = malloc(need * sizeof *g_cov);
    g_covn = g_cov ? need : 0;
    if(!g_cov) return 0;
  }
  memset(g_cov, 0, need * sizeof *g_cov);
  return 1;
}
static void cov_put(int x0, int y0, int x1, int y1, uint32_t c) {
  r_add(&g_drawn, x0, y0, x1, y1);
  int w = x1 - x0;
  for(int y = y0; y < y1; y++)
    for(int x = x0; x < x1; x++) {
      float v = g_cov[(size_t)(y - y0) * w + (x - x0)];
      if(v > 0) blend(C + (size_t)y * CW + x, c, v > 1 ? 1 : v);
    }
}
/* the closed path, nonzero; only below clip_y (screen) when clip_y > 0 (a trigger filling up) */
static void cp_fill_clip(uint32_t c, float clip_y) {
  int x0, y0, x1, y1;
  if(!cov_box(&x0, &y0, &x1, &y1, 1)) return;
  int w = x1 - x0;
  float xs[512];
  int ds[512];
  for(int y = y0; y < y1; y++)
    for(int sub = 0; sub < 4; sub++) {
      float sy = y + (sub + .5f) / 4;
      if(clip_y > 0 && sy < clip_y) continue;
      int k = 0;
      for(int i = 0; i < g_pn && k < 512; i++) {
        int j = i + 1 == g_pn ? 0 : i + 1;
        float ya = g_py[i], yb = g_py[j];
        if((ya <= sy) == (yb <= sy)) continue;
        xs[k] = g_px[i] + (sy - ya) / (yb - ya) * (g_px[j] - g_px[i]);
        ds[k++] = yb > ya ? 1 : -1;
      }
      for(int a = 1; a < k; a++) { /* sort by x (few crossings) */
        float vx = xs[a];
        int vd = ds[a], b = a - 1;
        while(b >= 0 && xs[b] > vx) xs[b + 1] = xs[b], ds[b + 1] = ds[b], b--;
        xs[b + 1] = vx, ds[b + 1] = vd;
      }
      float* row = g_cov + (size_t)(y - y0) * w;
      int wind = 0;
      for(int a = 0; a + 1 < k; a++) {
        wind += ds[a];
        if(!wind) continue;
        float l = xs[a] - x0, r = xs[a + 1] - x0;
        if(l < 0) l = 0;
        if(r > w) r = w;
        if(r <= l) continue;
        int li = (int)l, ri = (int)r;
        if(li == ri) {
          row[li] += .25f * (r - l);
          continue;
        }
        row[li] += .25f * (li + 1 - l);
        for(int x = li + 1; x < ri; x++) row[x] += .25f;
        if(ri < w) row[ri] += .25f * (r - ri);
      }
    }
  cov_put(x0, y0, x1, y1, c);
}
static void cp_fill(uint32_t c) { cp_fill_clip(c, 0); }
/* the path's outline, `lw` design units wide (closed: back to the start) */
static void cp_stroke_w(uint32_t c, float lw, int closed) {
  float hw = lw * g_mk / 2;
  if(hw < .6f) hw = .6f;
  int x0, y0, x1, y1;
  if(!cov_box(&x0, &y0, &x1, &y1, hw + 1)) return;
  int w = x1 - x0, segs = closed ? g_pn : g_pn - 1;
  for(int i = 0; i < segs; i++) {
    int j = i + 1 == g_pn ? 0 : i + 1;
    float ax = g_px[i], ay = g_py[i], bx = g_px[j], by = g_py[j], dx = bx - ax, dy = by - ay, L2 = dx * dx + dy * dy;
    int sx0 = (int)floorf(fminf(ax, bx) - hw - 1), sx1 = (int)ceilf(fmaxf(ax, bx) + hw + 1), sy0 = (int)floorf(fminf(ay, by) - hw - 1),
        sy1 = (int)ceilf(fmaxf(ay, by) + hw + 1);
    if(sx0 < x0) sx0 = x0;
    if(sy0 < y0) sy0 = y0;
    if(sx1 > x1) sx1 = x1;
    if(sy1 > y1) sy1 = y1;
    for(int y = sy0; y < sy1; y++)
      for(int x = sx0; x < sx1; x++) {
        float px = x + .5f - ax, py = y + .5f - ay, t = L2 > 0 ? (px * dx + py * dy) / L2 : 0;
        if(t < 0) t = 0;
        if(t > 1) t = 1;
        float ex = px - t * dx, ey = py - t * dy, v = hw + .5f - sqrtf(ex * ex + ey * ey);
        float* q = &g_cov[(size_t)(y - y0) * w + (x - x0)];
        if(v > *q) *q = v;
      }
  }
  cov_put(x0, y0, x1, y1, c);
}
static void cp_stroke(uint32_t c) { cp_stroke_w(c, 2.2f, 1); }
/* a pressed part fills red; every part is outlined (red when pressed) */
static void ct_ink(int pressed, uint32_t fill) {
  if(pressed)
    cp_fill(CT_LIT);
  else if(fill)
    cp_fill(fill);
  cp_stroke(pressed ? CT_LIT : CT_LINE);
}
static void ct_shape(const CsPoly* P, int pressed, uint32_t fill) {
  if(!P->n) return;
  cp_curve(P);
  ct_ink(pressed, fill);
}
static void ct_ring(float x, float y, float r, int pressed) {
  cp_circle(x, y, r);
  ct_ink(pressed, 0);
}
static void ct_line(float x0, float y0, float x1, float y1, uint32_t c, float lw) {
  cp_begin();
  cp_pt(x0, y0);
  cp_pt(x1, y1);
  cp_stroke_w(c, lw, 0);
}
static void ct_text(const char* t, float x, float y, float size, int pressed) { /* centred on (x, y), design units */
  float X, Y;
  ct_xy(x, y, &X, &Y);
  text_c(F_BOLD, size * g_mk, X, Y + size * g_mk * .36f, pressed ? 0xffffffffu : CT_LINE, t);
}
static void ct_tri(float x, float y, float dx, float dy, float s, int pressed) { /* a small arrow pointing (dx, dy) */
  cp_begin();
  cp_pt(x + dx * s, y + dy * s);
  cp_pt(x - dx * s * .7f + dy * s * .9f, y - dy * s * .7f + dx * s * .9f);
  cp_pt(x - dx * s * .7f - dy * s * .9f, y - dy * s * .7f - dx * s * .9f);
  cp_fill(pressed ? 0xffffffffu : CT_LINE);
}
/* a stick: its fixed rings, the cap pushed by the axes (red while clicked) */
static void ct_stick(float x, float y, const float* rings, int nr, float cap, float inner, int32_t ax, int32_t ay, int click, float travel) {
  for(int i = 0; i < nr; i++) ct_ring(x, y, rings[i], 0);
  float k = travel / 32767.f, cx = x + ax * k, cy = y + ay * k;
  cp_circle(cx, cy, cap);
  ct_ink(click, CT_BODY);
  if(inner > 0) {
    cp_circle(cx, cy, inner);
    cp_stroke(click ? 0xffffffffu : CT_LINE);
  }
}
static void ct_trigger(float x, float y, float w, float h, int32_t value, int pressed, const char* name) {
  float t = value <= 0 ? 0 : value >= 32767 ? 1 : value / 32767.f;
  cp_rrect(x, y, w, h, 9);
  cp_fill(CT_BODY);
  if(t > 0) {
    float X, Y;
    ct_xy(x, y + h * (1 - t), &X, &Y);
    cp_fill_clip(pressed ? CT_LIT : 0xff6c6c75u, Y);
  }
  cp_stroke(pressed ? CT_LIT : CT_LINE);
  ct_text(name, x + w / 2, y + h / 2, 13, t > .5f);
}
static void ct_triggers(float lx, float rx) {
  ct_trigger(lx - 40, -46, 80, 36, g_cax[4], con(CB_ZL), "ZL");
  ct_trigger(rx - 40, -46, 80, 36, g_cax[5], con(CB_ZR), "ZR");
}
static void ct_plusminus(float x, float y, float r, int plus, int pressed) {
  ct_ring(x, y, r, pressed);
  if(r > 12) ct_ring(x, y, r * .78f, 0);
  uint32_t c = pressed ? 0xffffffffu : CT_LINE;
  ct_line(x - r * .45f, y, x + r * .45f, y, c, 2.4f);
  if(plus) ct_line(x, y - r * .45f, x, y + r * .45f, c, 2.4f);
}
static void ct_rrect_part(float x, float y, float w, float h, float r, int pressed) {
  cp_rrect(x, y, w, h, r);
  ct_ink(pressed, 0);
}

/* ---- each kind: the positions measured from the line drawings (as ControllerTest.qml) ---- */
static void ct_face(const float f[4][2], const char* const lab[4], float r, float size) { /* north, west, east, south */
  static const uint64_t m[4] = {CB_X, CB_Y, CB_A, CB_B};
  for(int i = 0; i < 4; i++) {
    ct_ring(f[i][0], f[i][1], r, con(m[i]));
    if(lab && lab[i][0]) ct_text(lab[i], f[i][0], f[i][1], size, con(m[i]));
  }
}
static void ct_pro(void) {
  const CsKind* K = &CS_PRO;
  ct_triggers(154, 446);
  ct_shape(&K->outline, 0, CT_BODY);
  for(int i = 0; i < 2; i++) ct_shape(&K->seam[i], 0, 0);
  ct_shape(&K->L, con(CB_L), 0);
  ct_shape(&K->R, con(CB_R), 0);
  static const float rings[2] = {45.7f, 33};
  ct_stick(138, 122, rings, 2, 24.5f, 0, g_cax[0], g_cax[1], con(CB_LS), 11);
  ct_stick(369.3f, 200, rings, 2, 24.5f, 0, g_cax[2], g_cax[3], con(CB_RS), 11);
  { /* the d-pad: a cross, each arm its own */
    float x = 205.9f, y = 201.7f, a = 14, L = 41.5f;
    static const struct {
      uint64_t m;
      float dx, dy;
    } D[4] = {{CB_UP, 0, -1}, {CB_RIGHT, 1, 0}, {CB_DOWN, 0, 1}, {CB_LEFT, -1, 0}};
    for(int i = 0; i < 4; i++)
      if(con(D[i].m)) {
        cp_begin();
        float ax = D[i].dx, ay = D[i].dy, px = -ay, py = ax; /* the arm: from the centre square out */
        cp_pt(x + ax * a + px * a, y + ay * a + py * a);
        cp_pt(x + ax * L + px * a, y + ay * L + py * a);
        cp_pt(x + ax * L - px * a, y + ay * L - py * a);
        cp_pt(x + ax * a - px * a, y + ay * a - py * a);
        cp_fill(CT_LIT);
      }
    cp_begin();
    float P[12][2] = {{x - a, y - L}, {x + a, y - L}, {x + a, y - a}, {x + L, y - a}, {x + L, y + a}, {x + a, y + a},
                      {x + a, y + L}, {x - a, y + L}, {x - a, y + a}, {x - L, y + a}, {x - L, y - a}, {x - a, y - a}};
    for(int i = 0; i < 12; i++) cp_pt(P[i][0], P[i][1]);
    cp_stroke(CT_LINE);
    for(int i = 0; i < 4; i++) {
      float c = a + (L - a) / 2;
      ct_tri(x + D[i].dx * c, y + D[i].dy * c, D[i].dx, D[i].dy, 4.5f, con(D[i].m));
    }
  }
  ct_plusminus(224.4f, 83, 15.2f, 0, con(CB_MINUS));
  ct_plusminus(364.2f, 83, 15.2f, 1, con(CB_PLUS));
  ct_rrect_part(240, 113.5f, 27, 27, 6, conx(CX_CAPTURE));
  cp_rrect(243.5f, 117, 20, 20, 4);
  cp_stroke(CT_LINE);
  ct_ring(253.6f, 127, 6.4f, 0);
  ct_ring(335.5f, 127, 14.5f, conx(CX_HOME));
  ct_ring(335.5f, 127, 11.5f, 0);
  cp_begin(); /* the house */
  static const float H[7][2] = {{335.5f, 121}, {341, 126.5f}, {339, 126.5f}, {339, 132}, {332, 132}, {332, 126.5f}, {330, 126.5f}};
  for(int i = 0; i < 7; i++) cp_pt(H[i][0], H[i][1]);
  cp_stroke_w(conx(CX_HOME) ? 0xffffffffu : CT_LINE, 1.6f, 1);
  static const float F[4][2] = {{444.2f, 87}, {399.5f, 124.4f}, {488.9f, 124.4f}, {444.2f, 164.7f}};
  static const char* const LB[4] = {"X", "Y", "A", "B"};
  ct_face(F, LB, 19.8f, 19);
}
typedef struct {
  float bl, br, ls[2], rs[2], well, cap, travel, dp[2], dr, cell, home[3], view[3], menu[3], share[4], fr, face[4][2];
  const char* lab[4];
} XboxLike;
static void ct_xbox_like(const CsKind* K, const XboxLike* p) {
  ct_triggers(p->bl, p->br);
  ct_shape(&K->outline, 0, CT_BODY);
  ct_shape(&K->L, con(CB_L), 0);
  ct_shape(&K->R, con(CB_R), 0);
  ct_stick(p->ls[0], p->ls[1], &p->well, 1, p->cap, 0, g_cax[0], g_cax[1], con(CB_LS), p->travel);
  ct_stick(p->rs[0], p->rs[1], &p->well, 1, p->cap, 0, g_cax[2], g_cax[3], con(CB_RS), p->travel);
  { /* the d-pad: a disc cut by a 3 x 3 grid; the middle row and column's outer cells are the directions */
    float x = p->dp[0], y = p->dp[1], R = p->dr, h = p->cell / 2, e = sqrtf(R * R - h * h), A = atan2f(h, e);
    static const struct {
      uint64_t m;
      float rot;
    } D[4] = {{CB_UP, -1.5707963f}, {CB_RIGHT, 0}, {CB_DOWN, 1.5707963f}, {CB_LEFT, 3.1415927f}};
    for(int i = 0; i < 4; i++)
      if(con(D[i].m)) { /* the cell: from the grid line out to the rim */
        float c = cosf(D[i].rot), s = sinf(D[i].rot);
        cp_begin();
        cp_pt(x + c * h - s * h, y + s * h + c * h);
        cp_arc(x, y, R, D[i].rot + A, D[i].rot - A);
        cp_pt(x + c * h + s * h, y + s * h - c * h);
        cp_fill(CT_LIT);
      }
    for(int i = -1; i <= 1; i += 2) {
      ct_line(x + i * h, y - e, x + i * h, y + e, CT_LINE, 2.2f);
      ct_line(x - e, y + i * h, x + e, y + i * h, CT_LINE, 2.2f);
    }
    ct_ring(x, y, R, 0);
  }
  ct_ring(p->home[0], p->home[1], p->home[2], conx(CX_HOME));
  ct_ring(p->view[0], p->view[1], p->view[2], con(CB_MINUS));
  ct_ring(p->menu[0], p->menu[1], p->menu[2], con(CB_PLUS));
  ct_rrect_part(p->share[0] - p->share[2] / 2, p->share[1] - p->share[3] / 2, p->share[2], p->share[3], p->share[3] / 2, conx(CX_CAPTURE));
  ct_face(p->face, p->lab, p->fr, 15);
}
static void ct_xbox(void) {
  static const XboxLike p = {164, 436, {151.8f, 110}, {376, 195.3f}, 35.2f, 26, 8, {224, 204}, 44, 25,
                             {300, 52.9f, 17.6f}, {258.1f, 108.6f, 9.7f}, {341.3f, 108.6f, 9.4f}, {300.6f, 140, 27.5f, 13.2f}, 17,
                             {{446, 73.9f}, {408, 109.7f}, {484.5f, 109.7f}, {446, 146.6f}}, {"Y", "X", "B", "A"}};
  ct_xbox_like(&CS_XBOX, &p);
}
static void ct_generic(void) {
  static const XboxLike p = {160, 440, {157.7f, 111.8f}, {374, 197.2f}, 30.5f, 21, 8, {226, 204.3f}, 45, 26,
                             {300, 56.2f, 18.5f}, {260.1f, 111.8f, 10.5f}, {341.3f, 111.8f, 11.4f}, {300, 141.6f, 25.6f, 14.2f}, 18,
                             {{443.8f, 76.2f}, {405.3f, 113.2f}, {480.8f, 116}, {443.8f, 150.2f}}, {"", "", "", ""}};
  ct_xbox_like(&CS_GAMEPAD, &p);
}
static void ct_playstation(void) {
  const CsKind* K = &CS_PLAYSTATION;
  ct_triggers(119.5f, 480.5f);
  ct_shape(&K->outline, 0, CT_BODY);
  for(int i = 0; i < 2; i++) ct_shape(&K->seam[i], 0, 0);
  ct_shape(&K->L, con(CB_L), 0);
  ct_shape(&K->R, con(CB_R), 0);
  ct_shape(&K->touch, con(CB_TOUCH), 0);
  static const struct {
    uint64_t m;
    float x, y, dx, dy;
  } D[4] = {{CB_UP, 119.5f, 89.4f, 0, -1}, {CB_DOWN, 119.5f, 145.3f, 0, 1}, {CB_LEFT, 91.8f, 117.1f, -1, 0}, {CB_RIGHT, 147.1f, 117.1f, 1, 0}};
  for(int i = 0; i < 4; i++) {
    ct_shape(&K->dir[i], con(D[i].m), 0);
    ct_tri(D[i].x + D[i].dx * 4, D[i].y + D[i].dy * 4, D[i].dx, D[i].dy, 4.5f, con(D[i].m));
  }
  ct_rrect_part(157.3f, 42, 14.7f, 24.8f, 7.3f, con(CB_MINUS));
  ct_rrect_part(429.3f, 42, 13.5f, 24.8f, 6.7f, con(CB_PLUS));
  /* the face buttons: north triangle, east circle, south cross, west square */
  int fn = con(CB_X), fe = con(CB_A), fs = con(CB_B), fw = con(CB_Y);
  ct_ring(481.1f, 74.7f, 18, fn);
  ct_ring(522.9f, 117.6f, 18, fe);
  ct_ring(481.1f, 160.5f, 18, fs);
  ct_ring(438.2f, 117.6f, 18, fw);
  cp_begin();
  cp_pt(481.1f, 66.5f), cp_pt(489.5f, 80.5f), cp_pt(472.7f, 80.5f);
  cp_stroke_w(fn ? 0xffffffffu : CT_LINE, 2, 1);
  cp_circle(522.9f, 117.6f, 8.5f);
  cp_stroke_w(fe ? 0xffffffffu : CT_LINE, 2, 1);
  ct_line(474.5f, 153.9f, 487.7f, 167.1f, fs ? 0xffffffffu : CT_LINE, 2);
  ct_line(487.7f, 153.9f, 474.5f, 167.1f, fs ? 0xffffffffu : CT_LINE, 2);
  cp_begin();
  cp_pt(431.5f, 110.9f), cp_pt(444.9f, 110.9f), cp_pt(444.9f, 124.3f), cp_pt(431.5f, 124.3f);
  cp_stroke_w(fw ? 0xffffffffu : CT_LINE, 2, 1);
  static const float rings[2] = {42.9f, 36.6f};
  ct_stick(207.5f, 197.5f, rings, 2, 27, 20, g_cax[0], g_cax[1], con(CB_LS), 8);
  ct_stick(392.5f, 197.5f, rings, 2, 27, 20, g_cax[2], g_cax[3], con(CB_RS), 8);
  for(int i = 0; i < 6; i++) { /* the speaker grille, the mute button, the microphone */
    cp_circle(275.2f + i * 9.5f, 152, 2.6f);
    cp_stroke_w(CT_LINE, 1.4f, 1);
  }
  for(int i = 0; i < 5; i++) {
    cp_circle(280.8f + i * 9, 164.5f, 2.6f);
    cp_stroke_w(CT_LINE, 1.4f, 1);
  }
  ct_rrect_part(286, 226, 28, 4.5f, 2.2f, 0);
  cp_circle(300, 240, 1.6f);
  cp_fill(CT_LINE);
  ct_ring(300, 197.5f, 10, conx(CX_HOME));
}

/* the Joy-Cons, from geometry: rounded on the outer side, the inner side straight; `single`: one on its side (its buttons named by where
   they now sit: map[i] the bit each of up / left / right / down (left one) or north / west / east / south (right one) lights) */
static void ct_jbody(float x, float y, float w, float h, int left) {
  const float R = 58, r = 7, P = 1.5707963f;
  cp_begin();
  if(left) {
    cp_arc(x + w - r, y + r, r, -P, 0);
    cp_arc(x + w - r, y + h - r, r, 0, P);
    cp_arc(x + R, y + h - R, R, P, 2 * P);
    cp_arc(x + R, y + R, R, 2 * P, 3 * P);
  } else {
    cp_arc(x + w - R, y + R, R, -P, 0);
    cp_arc(x + w - R, y + h - R, R, 0, P);
    cp_arc(x + r, y + h - r, r, P, 2 * P);
    cp_arc(x + r, y + r, r, 2 * P, 3 * P);
  }
  ct_ink(0, CT_BODY);
}
static void ct_jshoulder(float cx, float cy, int left, int pressed) { /* L / R: a band of even width inside the rounded top corner */
  const float R = 56, t = 12, run = 16, P = 3.1415927f;
  cp_begin();
  if(left) {
    cp_arc(cx, cy, R, P * 1.03f, P * 1.5f);
    cp_pt(cx + run, cy - R), cp_pt(cx + run, cy - R + t), cp_pt(cx, cy - R + t);
    cp_arc(cx, cy, R - t, P * 1.5f, P * 1.03f);
  } else {
    cp_pt(cx - run, cy - R);
    cp_arc(cx, cy, R, P * 1.5f, P * 1.97f);
    cp_arc(cx, cy, R - t, P * 1.97f, P * 1.5f);
    cp_pt(cx - run, cy - R + t);
  }
  ct_ink(pressed, 0);
}
#define CT_BLUE2 0xff2fb5eeu /* the left one's colour (the ring round its stick) */
#define CT_RED2 0xfff2603fu  /* the right one's */
static void ct_ring2(float x, float y, uint32_t c) {
  cp_circle(x, y, 31);
  cp_stroke_w(c, 2.75f, 1);
}
/* SL / SR of a Joy-Con used alone: rounded rectangles. The Switch 2's (two) are set into its solid rail, a little of each standing out
   of it; the first Joy-Con's sit on its straight edge */
static void ct_jedges(int left, int two) {
  float x = two ? (left ? 269.8f : 316.7f) : left ? 267.2f : 319.3f;
  cp_rrect(x, 83, 12, 54, 2.4f);
  ct_ink(con(left ? CB_L : CB_R), CT_BODY);
  cp_rrect(x, 237, 12, 54, 2.4f);
  ct_ink(con(left ? CB_R : CB_L), CT_BODY);
}
/* the rail: an outline with its four contacts; solid on a Joy-Con used alone (SL and SR are set into it) */
static void ct_j2rail(float x, int single) {
  cp_rrect(x, 40, 11.5f, 324, 2.4f);
  ct_ink(0, single ? CT_LINE : 0);
  if(single) return;
  for(int i = 0; i < 4; i++) {
    cp_begin();
    float y = 181 + i * 9.4f;
    cp_pt(x + 3.6f, y), cp_pt(x + 7.9f, y), cp_pt(x + 7.9f, y + 4.6f), cp_pt(x + 3.6f, y + 4.6f);
    cp_fill(CT_LINE);
  }
}
static void ct_joycons(int which, const uint64_t* single, int32_t sax, int32_t say) {
  if(which & 1) {
    ct_jbody(148.6f, 13.8f, 117.4f, 376.2f, 1);
    if(!single) {
      ct_jshoulder(206.6f, 71.8f, 1, con(CB_L));
      ct_text("Left", 207.3f, 345, 15, 0);
    }
    ct_rrect_part(241, 45, 18, 7, 3.5f, single ? con(CB_PLUS | CB_MINUS) : con(CB_MINUS));
    static const float ring[1] = {26};
    ct_stick(211.2f, 108.1f, ring, 1, 19.3f, 0, single ? sax : g_cax[0], single ? say : g_cax[1], con(single ? CB_LS | CB_RS : CB_LS), 6);
    static const struct {
      uint64_t m;
      float x, y, dx, dy;
    } D[4] = {{CB_UP, 211.6f, 185.3f, 0, -1}, {CB_LEFT, 182.6f, 213.5f, -1, 0}, {CB_RIGHT, 240.9f, 213.5f, 1, 0}, {CB_DOWN, 211.6f, 241.7f, 0, 1}};
    for(int i = 0; i < 4; i++) {
      int on = con(single ? single[i] : D[i].m);
      ct_ring(D[i].x, D[i].y, 11.5f, on);
      ct_tri(D[i].x, D[i].y, D[i].dx, D[i].dy, 4, on);
    }
    ct_rrect_part(223.5f, 276.8f, 17, 17, 2.5f, single ? conx(CX_HOME | CX_CAPTURE) : conx(CX_CAPTURE));
    if(single) ct_jedges(1, 0); /* SL, SR on the straight edge */
  }
  if(which & 2) {
    ct_jbody(332.5f, 13.8f, 118.9f, 376.2f, 0);
    if(!single) {
      ct_jshoulder(393.4f, 71.8f, 0, con(CB_R));
      ct_text("Right", 391.9f, 345, 15, 0);
    }
    ct_plusminus(349.8f, 49, 9.5f, 1, single ? con(CB_PLUS | CB_MINUS) : con(CB_PLUS));
    static const float F[4][2] = {{388, 78.8f}, {357.9f, 107.3f}, {417.8f, 107.3f}, {388, 135.1f}};
    static const uint64_t M[4] = {CB_X, CB_Y, CB_A, CB_B};
    static const char* const LB[4] = {"X", "Y", "A", "B"};
    for(int i = 0; i < 4; i++) {
      int on = con(single ? single[i] : M[i]);
      ct_ring(F[i][0], F[i][1], 11.6f, on);
      if(!single) ct_text(LB[i], F[i][0], F[i][1], 11, on);
    }
    static const float ring[1] = {26};
    ct_stick(388, 212.4f, ring, 1, 19.3f, 0, single ? sax : g_cax[2], single ? say : g_cax[3], con(single ? CB_LS | CB_RS : CB_RS), 6);
    ct_ring(367.2f, 285, 12.4f, single ? conx(CX_HOME | CX_CAPTURE) : conx(CX_HOME));
    if(single) ct_jedges(0, 0);
  }
}

/* ---- the Switch 2's Joy-Cons (2026-12-30; Game Shelf's ControllerTest.qml joycons2, the same numbers): a rounder body with its rail
   and the rail's four contacts on the straight side, a larger stick with a second ring, larger buttons, Capture a square with a ring in
   it, and on the right one a bare plus, Home with a house and the square C button below it. C has no button number here: never lit */
static void ct_j2body(float x, float y, float w, float h, int left) {
  const float R = 62, r = 9, P = 1.5707963f;
  cp_begin();
  if(left) {
    cp_arc(x + w - r, y + r, r, -P, 0);
    cp_arc(x + w - r, y + h - r, r, 0, P);
    cp_arc(x + R, y + h - R, R, P, 2 * P);
    cp_arc(x + R, y + R, R, 2 * P, 3 * P);
  } else {
    cp_arc(x + w - R, y + R, R, -P, 0);
    cp_arc(x + w - R, y + h - R, R, 0, P);
    cp_arc(x + r, y + h - r, r, P, 2 * P);
    cp_arc(x + r, y + r, r, 2 * P, 3 * P);
  }
  ct_ink(0, CT_BODY);
}
static void ct_j2shoulder(float cx, float cy, int left, int pressed) {
  const float R = 60, t = 12, run = 14, P = 3.1415927f;
  cp_begin();
  if(left) {
    cp_arc(cx, cy, R, P * 1.03f, P * 1.5f);
    cp_pt(cx + run, cy - R), cp_pt(cx + run, cy - R + t), cp_pt(cx, cy - R + t);
    cp_arc(cx, cy, R - t, P * 1.5f, P * 1.03f);
  } else {
    cp_pt(cx - run, cy - R);
    cp_arc(cx, cy, R, P * 1.5f, P * 1.97f);
    cp_arc(cx, cy, R - t, P * 1.97f, P * 1.5f);
    cp_pt(cx - run, cy - R + t);
  }
  ct_ink(pressed, 0);
}
static void ct_joycons2(int which, const uint64_t* single, int32_t sax, int32_t say) {
  static const float rings[2] = {31, 25.6f};
  if(which & 1) {
    ct_j2body(148.6f, 13.8f, 117.4f, 376.2f, 1);
    ct_j2rail(267.6f, single != NULL);
    if(!single) {
      ct_j2shoulder(210.6f, 75.8f, 1, con(CB_L));
      ct_text("Left", 207.3f, 345, 15, 0);
    }
    ct_rrect_part(231, 56, 22, 6.4f, 3.2f, single ? con(CB_PLUS | CB_MINUS) : con(CB_MINUS));
    ct_stick(208.8f, 113.2f, rings, 2, 19.6f, 12, single ? sax : g_cax[0], single ? say : g_cax[1], con(single ? CB_LS | CB_RS : CB_LS), 6);
    static const struct {
      uint64_t m;
      float x, y, dx, dy;
    } D[4] = {{CB_UP, 208.8f, 180.6f, 0, -1}, {CB_LEFT, 180.5f, 208.4f, -1, 0}, {CB_RIGHT, 237.1f, 208.4f, 1, 0}, {CB_DOWN, 208.8f, 236.2f, 0, 1}};
    for(int i = 0; i < 4; i++) {
      int on = con(single ? single[i] : D[i].m);
      ct_ring(D[i].x, D[i].y, 13.2f, on);
      ct_tri(D[i].x, D[i].y, D[i].dx, D[i].dy, 4.6f, on);
    }
    int cap = single ? conx(CX_HOME | CX_CAPTURE) : conx(CX_CAPTURE);
    ct_rrect_part(212.6f, 264.6f, 19, 19, 3.2f, cap);
    cp_circle(222.1f, 274.1f, 5.4f);
    cp_stroke(cap ? 0xffffffffu : CT_LINE);
    ct_ring2(208.8f, 113.2f, CT_BLUE2);
    if(single) ct_jedges(1, 1);
  }
  if(which & 2) {
    ct_j2body(332.5f, 13.8f, 118.9f, 376.2f, 0);
    ct_j2rail(319.4f, single != NULL);
    if(!single) {
      ct_j2shoulder(389.4f, 75.8f, 0, con(CB_R));
      ct_text("Right", 391.9f, 345, 15, 0);
    }
    const float px = 352.5f, py = 59.4f, a = 8.2f, b = 2.5f; /* a bare plus */
    cp_begin();
    cp_pt(px - b, py - a), cp_pt(px + b, py - a), cp_pt(px + b, py - b), cp_pt(px + a, py - b), cp_pt(px + a, py + b), cp_pt(px + b, py + b);
    cp_pt(px + b, py + a), cp_pt(px - b, py + a), cp_pt(px - b, py + b), cp_pt(px - a, py + b), cp_pt(px - a, py - b), cp_pt(px - b, py - b);
    ct_ink(single ? con(CB_PLUS | CB_MINUS) : con(CB_PLUS), 0);
    static const float F[4][2] = {{388.3f, 86.8f}, {360, 113.9f}, {416.6f, 113.9f}, {388.3f, 141}};
    static const uint64_t M[4] = {CB_X, CB_Y, CB_A, CB_B};
    static const char* const LB[4] = {"X", "Y", "A", "B"};
    for(int i = 0; i < 4; i++) {
      int on = con(single ? single[i] : M[i]);
      ct_ring(F[i][0], F[i][1], 13.2f, on);
      if(!single) ct_text(LB[i], F[i][0], F[i][1], 12, on);
    }
    ct_stick(388.3f, 207.7f, rings, 2, 19.6f, 12, single ? sax : g_cax[2], single ? say : g_cax[3], con(single ? CB_LS | CB_RS : CB_RS), 6);
    int hm = single ? conx(CX_HOME | CX_CAPTURE) : conx(CX_HOME);
    ct_ring(363, 273, 11, hm);
    cp_begin(); /* the house */
    cp_pt(363, 267.4f), cp_pt(369, 272.6f), cp_pt(367.2f, 272.6f), cp_pt(367.2f, 278), cp_pt(358.8f, 278), cp_pt(358.8f, 272.6f), cp_pt(357, 272.6f);
    cp_fill(hm ? 0xffffffffu : CT_LINE);
    ct_rrect_part(353.5f, 301.8f, 19, 19, 3.2f, 0);
    if(!single) ct_text("C", 363, 311.3f, 11, 0);
    ct_ring2(388.3f, 207.7f, CT_RED2);
    if(single) ct_jedges(0, 1);
  }
}

/* the drawing of `kind` ('p' 'x' 's' 'J' 'L' 'R' 'g') in the box (x, y, w, h), with the live state */
static void ctl_draw(int kind, float x, float y, float w, float h, uint64_t pb, uint32_t xb, const int32_t ax[6]) {
  g_cb = pb, g_cx = xb;
  memcpy(g_cax, ax, sizeof g_cax);
  float k = fminf(w / 600, h / 400), ox = x + (w - 600 * k) / 2, oy = y + (h - 400 * k) / 2;
  if(kind == 'L' || kind == 'R') { /* one Joy-Con on its side: the pair's drawing turned so its straight edge is on top, larger */
    int left = kind == 'L';
    int32_t sx = ax[0] ? ax[0] : ax[2], sy = ax[1] ? ax[1] : ax[3];
    ct_set(ox, oy, k, 0);
    ct_text(g_ct_two ? (left ? "Left Joy-Con 2" : "Right Joy-Con 2") : left ? "Left Joy-Con" : "Right Joy-Con", 300, 345, 16, 0);
    ct_text("SL", left ? 175 : 213, 82, 12, 0);
    ct_text("SR", left ? 387 : 425, 82, 12, 0);
    float X, Y;
    ct_xy(300, 200, &X, &Y);
    if(left) {
      static const uint64_t map[4] = {CB_Y, CB_B, CB_X, CB_A}; /* up, left, right, down now sit west, south, north, east */
      ct_place(X, Y, k * 1.38f, -1.5707963f, 207.3f, 201.9f);
      (g_ct_two ? ct_joycons2 : ct_joycons)(1, map, -sy, sx); /* the stick's push turned back with the drawing */
    } else {
      static const uint64_t map[4] = {CB_A, CB_X, CB_B, CB_Y}; /* north, west, east, south now sit east, north, south, west */
      ct_place(X, Y, k * 1.38f, 1.5707963f, 391.9f, 201.9f);
      (g_ct_two ? ct_joycons2 : ct_joycons)(2, map, sy, -sx);
    }
    return;
  }
  ct_set(ox + 36 * k, oy + 48 * k, k * .88f, 0); /* the controller below, the trigger tabs above it */
  if(kind == 'J') {
    ct_trigger(150, -46, 80, 36, g_cax[4], con(CB_ZL), "ZL");
    ct_trigger(370, -46, 80, 36, g_cax[5], con(CB_ZR), "ZR");
    (g_ct_two ? ct_joycons2 : ct_joycons)(3, NULL, 0, 0);
  } else if(kind == 'p')
    ct_pro();
  else if(kind == 'x')
    ct_xbox();
  else if(kind == 's')
    ct_playstation();
  else
    ct_generic();
}
