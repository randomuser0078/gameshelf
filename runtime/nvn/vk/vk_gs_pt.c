// ---------- Passthrough geometry shaders on devices without VK_NV_geometry_shader_passthrough (c13, 2026-12-08) ----------
// The translator keeps a console passthrough geometry shader as one: OpCapability GeometryShaderPassthroughNV, its forwarded inputs decorated PassthroughNV
// (Location arrays, and the gl_PerVertex members of gl_in), and a ViewportMaskNV output whose value 0 drops the triangle. The hardware copies every forwarded
// input of the three vertices to the output; the code only computes the mask. Donkey Kong Bananza's destructible terrain is drawn through one
// (5d537f7630ec3671: per visible triangle it appends to the list the shading pass draws indirectly, vk_replay.c "Append counters"), so on a chip without
// the extension (AMD, Intel) the terrain stayed black. The same idea as Ryujinx's and yuzu's path for hosts without it, written here on the SPIR-V the
// cache already holds (the cache is shared by every GPU; NVIDIA keeps the module as it is):
//   - the two NV capabilities, their extensions and every PassthroughNV decoration go;
//   - the mask becomes a Private variable, starting at 1 (drawn), so the code that computes it is unchanged;
//   - each forwarded Location input gets an Output of its element type at the same Location (other decorations copied), not forwarded = not written;
//   - every OpReturn of the entry point first calls a new function: when the mask is not 0, for vertex 0, 1, 2: gl_Position and each forwarded
//     input copied to the outputs, EmitVertex; then EndPrimitive. The execution modes (Triangles, OutputTriangleStrip, OutputVertices 3) already fit.
// Only gl_Position of gl_PerVertex is copied: a clip distance the vertex shader never wrote would clip at random. The viewport is the first of the mask's
// (one-viewport passes; every pass DKB draws the terrain in has one). No mask (Mario Tennis Fever's layered ones): every triangle is emitted.
// gl_Layer / gl_ViewportIndex the code writes (once, for the primitive) become Private too, and a new Output with the builtin gets their value at
// every vertex (an output is undefined after EmitVertex); gl_ViewportIndex adds the MultiViewport capability. Returns NULL (the module then stays
// refused, as before) for any shape it does not know: another output, a write to the output block, more than one entry point, no gl_in with Position.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { GP_CAPABILITY = 17, GP_EXTENSION = 10, GP_ENTRY = 15, GP_EXEC_MODE = 16, GP_TYPE_BOOL = 20, GP_TYPE_INT = 21, GP_TYPE_ARRAY = 28,
       GP_TYPE_STRUCT = 30, GP_TYPE_POINTER = 32, GP_TYPE_FUNCTION = 33, GP_CONSTANT = 43, GP_CONSTANT_COMPOSITE = 44, GP_FUNCTION = 54,
       GP_FUNCTION_END = 56, GP_FUNCTION_CALL = 57, GP_VARIABLE = 59, GP_LOAD = 61, GP_STORE = 62, GP_ACCESS_CHAIN = 65, GP_IN_BOUNDS_ACCESS_CHAIN = 66,
       GP_DECORATE = 71, GP_MEMBER_DECORATE = 72, GP_INOTEQUAL = 171, GP_SELECTION_MERGE = 247, GP_LABEL = 248, GP_BRANCH = 249,
       GP_BRANCH_COND = 250, GP_RETURN = 253, GP_EMIT_VERTEX = 218, GP_END_PRIMITIVE = 219,
       GP_SC_INPUT = 1, GP_SC_OUTPUT = 3, GP_SC_PRIVATE = 6, GP_DEC_BUILTIN = 11, GP_DEC_LOCATION = 30, GP_DEC_PASSTHROUGH = 5250,
       GP_BI_POSITION = 0, GP_BI_LAYER = 9, GP_BI_VIEWPORT_INDEX = 10, GP_BI_VIEWPORT_MASK = 5253, GP_CAP_MULTI_VIEWPORT = 57,
       GP_CAP_PASSTHROUGH = 5251, GP_CAP_VIEWPORT_MASK = 5255, GP_MAXPT = 32 };

typedef struct { uint32_t *w; size_t n, cap; } gpbuf;
static void gp_put(gpbuf *b, const uint32_t *x, size_t k) {
    if (!k) return;
    if (b->n + k > b->cap) { b->cap = (b->n + k) * 2 + 64; b->w = realloc(b->w, b->cap * 4); }
    memcpy(b->w + b->n, x, k * 4); b->n += k;
}
static void gp_op(gpbuf *b, uint32_t op, int k, const uint32_t *a) {   // one instruction: op and k operands
    uint32_t h = ((uint32_t)(k + 1) << 16) | op; gp_put(b, &h, 1); gp_put(b, a, (size_t)k);
}
static int gp_str_is(const uint32_t *w, size_t at, size_t wc, const char *s) {   // a literal string operand starting at word at, inside wc words
    size_t l = strlen(s); return (wc - at) * 4 >= l + 1 && !memcmp(w + at, s, l + 1);
}

// a pointer type of storage class sc to ty: the module's own (before its first function), else one already added to T, else a new one in T
static uint32_t gp_ptr(const uint32_t *w, size_t first_fn, gpbuf *T, uint32_t *nid, uint32_t sc, uint32_t ty) {
    for (size_t j = 5; j < first_fn; j += w[j] >> 16)
        if ((w[j] & 0xffff) == GP_TYPE_POINTER && w[j + 2] == sc && w[j + 3] == ty) return w[j + 1];
    for (size_t j = 0; j < T->n; j += T->w[j] >> 16)
        if ((T->w[j] & 0xffff) == GP_TYPE_POINTER && T->w[j + 2] == sc && T->w[j + 3] == ty) return T->w[j + 1];
    uint32_t id = (*nid)++, a[3] = {id, sc, ty}; gp_op(T, GP_TYPE_POINTER, 3, a); return id;
}

uint32_t *vkspv_gs_passthrough_emu(const uint32_t *w, size_t n, size_t *out_n, int *forwarded) {
    if (n < 5 || w[0] != 0x07230203u) return NULL;
    uint32_t bound = w[3];
    uint32_t *def = calloc(bound, 4);   // the word index of each id's defining instruction (types, constants, global variables)
    uint32_t main_id = 0, nentry = 0, mask_var = 0, gl_in = 0, out_blk = 0, pos_m = ~0u, in_pos_m = ~0u, pt_struct_in = 0, out_struct = 0;
    uint32_t pt_var[GP_MAXPT], npt = 0, bool_t = 0, has_cap = 0, first_fn = 0, main_ty = 0, has_mv = 0;
    uint32_t ex_var[2], ex_bi[2], nex = 0;   // gl_Layer / gl_ViewportIndex outputs the code writes: per primitive here, per vertex in an ordinary shader
    int ok = 1;
    for (size_t i = 5; i < n && ok;) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (!wc || i + wc > n) { ok = 0; break; }
        if (op == GP_CAPABILITY && wc == 2 && w[i + 1] == GP_CAP_PASSTHROUGH) has_cap = 1;
        if (op == GP_CAPABILITY && wc == 2 && w[i + 1] == GP_CAP_MULTI_VIEWPORT) has_mv = 1;
        if (op == GP_ENTRY && wc >= 4) { nentry++; main_id = w[i + 2]; if (w[i + 1] != 3) ok = 0; }   // 3 = Geometry
        if (op >= GP_TYPE_BOOL && op <= GP_TYPE_FUNCTION && wc >= 2 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i;
        if ((op == GP_CONSTANT || op == GP_CONSTANT_COMPOSITE) && wc >= 3 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (op == GP_VARIABLE && wc >= 4 && w[i + 2] < bound && !first_fn) def[w[i + 2]] = (uint32_t)i;
        if (op == GP_TYPE_BOOL && wc == 2) bool_t = w[i + 1];
        if (op == GP_DECORATE && wc >= 3 && w[i + 2] == GP_DEC_PASSTHROUGH) { if (npt < GP_MAXPT) pt_var[npt++] = w[i + 1]; else ok = 0; }
        if (op == GP_DECORATE && wc >= 4 && w[i + 2] == GP_DEC_BUILTIN && w[i + 3] == GP_BI_VIEWPORT_MASK) mask_var = w[i + 1];
        if (op == GP_DECORATE && wc >= 4 && w[i + 2] == GP_DEC_BUILTIN && (w[i + 3] == GP_BI_LAYER || w[i + 3] == GP_BI_VIEWPORT_INDEX)) {
            if (nex < 2) { ex_var[nex] = w[i + 1]; ex_bi[nex++] = w[i + 3]; } else ok = 0; }
        if (op == GP_MEMBER_DECORATE && wc >= 4 && w[i + 3] == GP_DEC_PASSTHROUGH) pt_struct_in = w[i + 1];
        if (op == GP_FUNCTION && !first_fn) first_fn = (uint32_t)i;
        if (op == GP_FUNCTION && wc >= 5 && w[i + 2] == main_id) main_ty = w[i + 4];
        i += wc;
    }
    if (!ok || !has_cap || nentry != 1 || !pt_struct_in || !first_fn || !main_ty || (mask_var && (mask_var >= bound || !def[mask_var]))) { free(def); return NULL; }
    // the Position member of the input block and of an output block; gl_in = the Input variable of array-of-pt_struct_in
    for (size_t i = 5; i < first_fn; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == GP_MEMBER_DECORATE && wc >= 5 && w[i + 3] == GP_DEC_BUILTIN && w[i + 4] == GP_BI_POSITION) {
            if (w[i + 1] == pt_struct_in) in_pos_m = w[i + 2]; else { out_struct = w[i + 1]; pos_m = w[i + 2]; }
        }
    }
    for (size_t i = 5; i < first_fn; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op != GP_VARIABLE || wc < 4) continue;
        uint32_t pt = w[i + 1], sc = w[i + 3], var = w[i + 2];
        if (pt >= bound || !def[pt] || (w[def[pt]] & 0xffff) != GP_TYPE_POINTER) { ok = 0; break; }
        uint32_t pointee = w[def[pt] + 3];
        if (sc == GP_SC_INPUT && pointee < bound && def[pointee] && (w[def[pointee]] & 0xffff) == GP_TYPE_ARRAY && w[def[pointee] + 2] == pt_struct_in) gl_in = var;
        int ex = 0; for (uint32_t k = 0; k < nex; k++) if (var == ex_var[k]) ex = 1;
        if (sc == GP_SC_OUTPUT && var != mask_var && !ex) { if (pointee == out_struct && !out_blk) out_blk = var; else ok = 0; }   // another output: unknown shape
    }
    if (!ok || !gl_in || !out_blk || pos_m == ~0u || in_pos_m == ~0u) { free(def); return NULL; }
    // the forwarded Location inputs: Input arrays (of 3); gl_in itself is decorated per member, not here
    uint32_t pt_elem[GP_MAXPT];
    for (uint32_t k = 0; k < npt; k++) {
        uint32_t v = pt_var[k]; if (v >= bound || !def[v] || (w[def[v]] & 0xffff) != GP_VARIABLE || w[def[v] + 3] != GP_SC_INPUT) { ok = 0; break; }
        uint32_t pt = w[def[v] + 1], arr = w[def[pt] + 3];
        if (arr >= bound || !def[arr] || (w[def[arr]] & 0xffff) != GP_TYPE_ARRAY) { ok = 0; break; }
        pt_elem[k] = w[def[arr] + 2];
    }
    // the mask: Output of an int (or an array of ints); the entry point must not write the output block (the copy would replace it)
    // (no mask: every triangle is drawn)
    uint32_t mask_ty = 0, mask_int = 0, mask_arr = 0;
    if (mask_var) {
        uint32_t mask_pt = w[def[mask_var] + 1]; mask_ty = def[mask_pt] ? w[def[mask_pt] + 3] : 0; mask_int = mask_ty;
        if (mask_ty < bound && def[mask_ty] && (w[def[mask_ty]] & 0xffff) == GP_TYPE_ARRAY) { mask_arr = 1; mask_int = w[def[mask_ty] + 2]; }
        if (mask_int >= bound || !def[mask_int] || (w[def[mask_int]] & 0xffff) != GP_TYPE_INT) ok = 0;
    }
    // gl_Layer / gl_ViewportIndex: Output scalar ints
    uint32_t ex_ty[2] = {0, 0};
    for (uint32_t k = 0; k < nex && ok; k++) {
        uint32_t v = ex_var[k]; if (v >= bound || !def[v] || (w[def[v]] & 0xffff) != GP_VARIABLE || w[def[v] + 3] != GP_SC_OUTPUT) { ok = 0; break; }
        uint32_t t = w[def[w[def[v] + 1]] + 3]; if (t >= bound || !def[t] || (w[def[t]] & 0xffff) != GP_TYPE_INT) { ok = 0; break; }
        ex_ty[k] = t;
    }
    if (!ok) { free(def); return NULL; }
    for (size_t i = first_fn; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if ((op == GP_STORE && wc >= 3 && w[i + 1] == out_blk) || ((op == GP_ACCESS_CHAIN || op == GP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 && w[i + 3] == out_blk)
            || op == GP_EMIT_VERTEX || op == GP_END_PRIMITIVE) { free(def); return NULL; }
    }
    // new ids
    uint32_t nid = bound;
    #define NEWID (nid++)
    gpbuf T = {0};   // types, constants and variables to add before the first function
    uint32_t uint_t = 0;
    for (size_t j = 5; j < first_fn; j += w[j] >> 16) if ((w[j] & 0xffff) == GP_TYPE_INT && w[j + 2] == 32 && w[j + 3] == 0) { uint_t = w[j + 1]; break; }
    if (!uint_t) { uint_t = NEWID; uint32_t a[3] = {uint_t, 32, 0}; gp_op(&T, GP_TYPE_INT, 3, a); }
    if (!bool_t) { bool_t = NEWID; gp_op(&T, GP_TYPE_BOOL, 1, &bool_t); }
    uint32_t cu[3]; for (int k = 0; k < 3; k++) { cu[k] = NEWID; uint32_t a[3] = {uint_t, cu[k], (uint32_t)k}; gp_op(&T, GP_CONSTANT, 3, a); }
    uint32_t cpos_in = NEWID, cpos_out = NEWID;
    { uint32_t a[3] = {uint_t, cpos_in, in_pos_m}; gp_op(&T, GP_CONSTANT, 3, a); uint32_t b2[3] = {uint_t, cpos_out, pos_m}; gp_op(&T, GP_CONSTANT, 3, b2); }
    uint32_t cm0 = 0, cm1 = 0, mask_priv_elem_pt = 0, mask_out_elem_pt = 0;   // 0 and 1 of the mask's type
    if (mask_var) {
    cm0 = NEWID; cm1 = NEWID;
    { uint32_t a[3] = {mask_int, cm0, 0}; gp_op(&T, GP_CONSTANT, 3, a); uint32_t b2[3] = {mask_int, cm1, 1}; gp_op(&T, GP_CONSTANT, 3, b2); }
    uint32_t minit = cm1;
    if (mask_arr) { uint32_t len_c = w[def[mask_ty] + 3];   // the array's length constant
        if (len_c >= bound || !def[len_c] || (w[def[len_c]] & 0xffff) != GP_CONSTANT || w[def[len_c] + 3] != 1) { free(def); free(T.w); return NULL; }
        minit = NEWID; uint32_t a[3] = {mask_ty, minit, cm1}; gp_op(&T, GP_CONSTANT_COMPOSITE, 3, a); }
    uint32_t mask_priv_pt = gp_ptr(w, first_fn, &T, &nid, GP_SC_PRIVATE, mask_ty);
    if (mask_arr) { mask_priv_elem_pt = gp_ptr(w, first_fn, &T, &nid, GP_SC_PRIVATE, mask_int); mask_out_elem_pt = gp_ptr(w, first_fn, &T, &nid, GP_SC_OUTPUT, mask_int); }
    { uint32_t a[4] = {mask_priv_pt, mask_var, GP_SC_PRIVATE, minit}; gp_op(&T, GP_VARIABLE, 4, a); }
    }
    // gl_Layer / gl_ViewportIndex: the code's variable becomes Private (starting at 0, as the hardware's), a new Output takes the builtin
    uint32_t ex_out[2] = {0, 0}, ex_pp[2] = {0, 0};
    for (uint32_t k = 0; k < nex; k++) {
        uint32_t z = NEWID; { uint32_t a[3] = {ex_ty[k], z, 0}; gp_op(&T, GP_CONSTANT, 3, a); }
        ex_pp[k] = gp_ptr(w, first_fn, &T, &nid, GP_SC_PRIVATE, ex_ty[k]);
        { uint32_t a[4] = {ex_pp[k], ex_var[k], GP_SC_PRIVATE, z}; gp_op(&T, GP_VARIABLE, 4, a); }
        uint32_t op_ = gp_ptr(w, first_fn, &T, &nid, GP_SC_OUTPUT, ex_ty[k]);
        ex_out[k] = NEWID; { uint32_t a[3] = {op_, ex_out[k], GP_SC_OUTPUT}; gp_op(&T, GP_VARIABLE, 3, a); }
    }
    // position: the member's type, pointers to it in Input and Output
    uint32_t pos_t = w[def[pt_struct_in] + 2 + in_pos_m], pin_pt, pout_pt;
    pin_pt = gp_ptr(w, first_fn, &T, &nid, GP_SC_INPUT, pos_t); pout_pt = gp_ptr(w, first_fn, &T, &nid, GP_SC_OUTPUT, pos_t);
    uint32_t out_var[GP_MAXPT], in_el_pt[GP_MAXPT];
    for (uint32_t k = 0; k < npt; k++) {
        uint32_t opt = gp_ptr(w, first_fn, &T, &nid, GP_SC_OUTPUT, pt_elem[k]); in_el_pt[k] = gp_ptr(w, first_fn, &T, &nid, GP_SC_INPUT, pt_elem[k]);
        out_var[k] = NEWID; uint32_t a[3] = {opt, out_var[k], GP_SC_OUTPUT}; gp_op(&T, GP_VARIABLE, 3, a);
    }
    uint32_t void_t = w[def[main_ty] + 2];
    uint32_t emit_fn = NEWID;
    // the emit function
    gpbuf F = {0};
    { uint32_t a[4] = {void_t, emit_fn, 0, main_ty}; gp_op(&F, GP_FUNCTION, 4, a);
      uint32_t l0 = NEWID, le = NEWID, lend = NEWID, m = NEWID, b = NEWID;
      gp_op(&F, GP_LABEL, 1, &l0);
      if (mask_var) {   // the mask 0: nothing emitted
          uint32_t mp = mask_var;
          if (mask_arr) { mp = NEWID; uint32_t c[4] = {mask_priv_elem_pt, mp, mask_var, cu[0]}; gp_op(&F, GP_ACCESS_CHAIN, 4, c); }
          { uint32_t c[3] = {mask_int, m, mp}; gp_op(&F, GP_LOAD, 3, c); }
          { uint32_t c[4] = {bool_t, b, m, cm0}; gp_op(&F, GP_INOTEQUAL, 4, c); }
          { uint32_t c[2] = {lend, 0}; gp_op(&F, GP_SELECTION_MERGE, 2, c); }
          { uint32_t c[3] = {b, le, lend}; gp_op(&F, GP_BRANCH_COND, 3, c); }
      } else gp_op(&F, GP_BRANCH, 1, &le);
      gp_op(&F, GP_LABEL, 1, &le);
      for (int v = 0; v < 3; v++) {
          uint32_t a1 = NEWID, x = NEWID, o = NEWID;
          { uint32_t c[5] = {pin_pt, a1, gl_in, cu[v], cpos_in}; gp_op(&F, GP_ACCESS_CHAIN, 5, c); }
          { uint32_t c[3] = {pos_t, x, a1}; gp_op(&F, GP_LOAD, 3, c); }
          { uint32_t c[4] = {pout_pt, o, out_blk, cpos_out}; gp_op(&F, GP_ACCESS_CHAIN, 4, c); }
          { uint32_t c[2] = {o, x}; gp_op(&F, GP_STORE, 2, c); }
          for (uint32_t k = 0; k < npt; k++) {
              uint32_t ak = NEWID, xk = NEWID;
              { uint32_t c[4] = {in_el_pt[k], ak, pt_var[k], cu[v]}; gp_op(&F, GP_ACCESS_CHAIN, 4, c); }
              { uint32_t c[3] = {pt_elem[k], xk, ak}; gp_op(&F, GP_LOAD, 3, c); }
              { uint32_t c[2] = {out_var[k], xk}; gp_op(&F, GP_STORE, 2, c); }
          }
          for (uint32_t k = 0; k < nex; k++) {   // outputs are undefined after each EmitVertex: written for every vertex
              uint32_t xk = NEWID; { uint32_t c[3] = {ex_ty[k], xk, ex_var[k]}; gp_op(&F, GP_LOAD, 3, c); }
              { uint32_t c[2] = {ex_out[k], xk}; gp_op(&F, GP_STORE, 2, c); }
          }
          gp_op(&F, GP_EMIT_VERTEX, 0, NULL);
      }
      gp_op(&F, GP_END_PRIMITIVE, 0, NULL);
      gp_op(&F, GP_BRANCH, 1, &lend);
      gp_op(&F, GP_LABEL, 1, &lend);
      gp_op(&F, GP_RETURN, 0, NULL);
      gp_op(&F, GP_FUNCTION_END, 0, NULL); }
    // the module again
    gpbuf O = {0};
    gp_put(&O, w, 5);
    uint32_t cur_fn = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == GP_CAPABILITY && wc == 2 && (w[i + 1] == GP_CAP_PASSTHROUGH || w[i + 1] == GP_CAP_VIEWPORT_MASK)) {
            if (w[i + 1] == GP_CAP_PASSTHROUGH && !has_mv) for (uint32_t k = 0; k < nex; k++) if (ex_bi[k] == GP_BI_VIEWPORT_INDEX) {   // gl_ViewportIndex in a geometry shader
                uint32_t c = GP_CAP_MULTI_VIEWPORT; gp_op(&O, GP_CAPABILITY, 1, &c); has_mv = 1; }
            continue;
        }
        if (op == GP_EXTENSION && (gp_str_is(w + i, 1, wc, "SPV_NV_geometry_shader_passthrough") || gp_str_is(w + i, 1, wc, "SPV_NV_viewport_array2"))) continue;
        if (op == GP_DECORATE && wc >= 3 && (w[i + 2] == GP_DEC_PASSTHROUGH || (mask_var && w[i + 1] == mask_var && w[i + 2] == GP_DEC_BUILTIN))) continue;
        { int done = 0; for (uint32_t k = 0; k < nex; k++) if (op == GP_DECORATE && wc >= 3 && w[i + 1] == ex_var[k]) {   // the builtin goes to the new output
              if (w[i + 2] == GP_DEC_BUILTIN) { uint32_t h = w[i]; gp_put(&O, &h, 1); gp_put(&O, &ex_out[k], 1); gp_put(&O, w + i + 2, wc - 2); }
              done = 1; }
          if (done) continue; }
        if (op == GP_MEMBER_DECORATE && wc >= 4 && w[i + 3] == GP_DEC_PASSTHROUGH) continue;
        if (op == GP_ENTRY) {   // the interface: the mask out, the new outputs in
            size_t at = i + 3;   // past the name: the literal string ends in the word holding its 0 byte
            while (at < i + wc) { const uint8_t *c = (const uint8_t *)(w + at++); if (!c[0] || !c[1] || !c[2] || !c[3]) break; }
            int keep_private = w[1] >= 0x00010400u;   // SPIR-V 1.4 on lists every global variable; 1.3 and older only Input / Output
            gpbuf E = {0}; gp_put(&E, w + i + 1, at - (i + 1));
            for (size_t k = at; k < i + wc; k++) { int priv = mask_var && w[k] == mask_var; for (uint32_t x = 0; x < nex; x++) if (w[k] == ex_var[x]) priv = 1;
                if (!priv || keep_private) gp_put(&E, w + k, 1); }
            for (uint32_t k = 0; k < npt; k++) gp_put(&E, &out_var[k], 1);
            for (uint32_t k = 0; k < nex; k++) gp_put(&E, &ex_out[k], 1);
            gp_op(&O, GP_ENTRY, (int)E.n, E.w); free(E.w);
            continue;
        }
        if (op == GP_DECORATE && wc >= 3) {   // a forwarded input's decorations (Location, Component, interpolation) for its output too
            gp_put(&O, w + i, wc);
            for (uint32_t k = 0; k < npt; k++) if (w[i + 1] == pt_var[k] && w[i + 2] != GP_DEC_PASSTHROUGH && w[i + 2] != GP_DEC_BUILTIN) {
                uint32_t h = w[i]; gp_put(&O, &h, 1); gp_put(&O, &out_var[k], 1); gp_put(&O, w + i + 2, wc - 2); }
            continue;
        }
        if (op == GP_VARIABLE && wc >= 4 && !cur_fn) {   // the mask, gl_Layer, gl_ViewportIndex: moved to T, as Private
            int mv = mask_var && w[i + 2] == mask_var; for (uint32_t k = 0; k < nex; k++) if (w[i + 2] == ex_var[k]) mv = 1;
            if (mv) continue; }
        if ((op == GP_ACCESS_CHAIN || op == GP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4) for (uint32_t k = 0; k < nex; k++) if (w[i + 3] == ex_var[k]) ok = 0;   // a scalar: never
        if (op == GP_FUNCTION && i == first_fn) gp_put(&O, T.w, T.n);
        if (op == GP_FUNCTION) cur_fn = w[i + 2];
        if ((op == GP_ACCESS_CHAIN || op == GP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 && mask_var && w[i + 3] == mask_var) {
            if (!mask_arr || w[i + 1] != mask_out_elem_pt) { ok = 0; break; }
            gp_put(&O, w + i, 1); gp_put(&O, &mask_priv_elem_pt, 1); gp_put(&O, w + i + 2, wc - 2); continue;
        }
        if (op == GP_RETURN && cur_fn == main_id) { uint32_t r = NEWID, c[3] = {void_t, r, emit_fn}; gp_op(&O, GP_FUNCTION_CALL, 3, c); }
        gp_put(&O, w + i, wc);
    }
    gp_put(&O, F.w, F.n);
    #undef NEWID
    free(def); free(T.w); free(F.w);
    if (!ok) { free(O.w); return NULL; }
    O.w[3] = nid;
    *out_n = O.n; if (forwarded) *forwarded = (int)npt;
    return O.w;
}
