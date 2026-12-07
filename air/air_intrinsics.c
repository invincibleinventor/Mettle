/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

#include "air_private.h"

#include <string.h>

#include "nir_builtin_builder.h"
#include "util/u_math.h"

#define AIR_MAX_PARTS 8

struct air_name {
   unsigned num;
   char part[AIR_MAX_PARTS][48];
};

static bool
split_name(const char *name, struct air_name *out)
{
   out->num = 0;
   out->part[0][0] = 0;
   const char *p = name + 4;

   if (!*p)
      return false;
   while (*p && out->num < AIR_MAX_PARTS) {
      const char *dot = strchr(p, '.');
      size_t len = dot ? (size_t)(dot - p) : strlen(p);
      if (len >= sizeof(out->part[0]))
         return false;
      memcpy(out->part[out->num], p, len);
      out->part[out->num][len] = 0;
      out->num++;
      if (!dot)
         return true;
      p = dot + 1;
   }
   return out->num < AIR_MAX_PARTS;
}

static bool
is_signed_part(const char *s)
{
   return !strcmp(s, "s");
}

static nir_def *
air_fmod(nir_builder *b, nir_def *x, nir_def *y)
{
   uint64_t sign_bit = 1ull << (x->bit_size - 1);

   nir_def *sx = nir_iand_imm(b, x, sign_bit);
   nir_def *ay = nir_fabs(b, y);
   nir_def *y_as_x = nir_ior(b, ay, sx);

   nir_def *q = nir_ftrunc(b, nir_fdiv(b, x, y));
   nir_def *r = nir_ffma(b, nir_fneg(b, y), q, x);

   nir_def *y_as_r = nir_ior(b, ay, nir_iand_imm(b, r, sign_bit));
   r = nir_bcsel(b, nir_fge(b, nir_fabs(b, r), ay), nir_fsub(b, r, y_as_r), r);

   nir_def *wrong_sign = nir_ine(b, nir_iand_imm(b, r, sign_bit), sx);
   r = nir_bcsel(b, nir_iand(b, wrong_sign, nir_fneu_imm(b, r, 0.0)),
                 nir_fadd(b, r, y_as_x), r);

   return nir_bcsel(b, nir_feq_imm(b, r, 0.0), sx, r);
}

static nir_def *
air_log1p(nir_builder *b, nir_def *y)
{
   nir_def *u = nir_fadd_imm(b, y, 1.0);
   nir_def *d = nir_fadd_imm(b, u, -1.0);
   nir_def *l = nir_fmul_imm(b, nir_flog2(b, u), M_LN2);
   nir_def *corrected = nir_bcsel(b, nir_fge_imm(b, y, 0x1p24), l,
                                  nir_fmul(b, l, nir_fdiv(b, y, d)));
   return nir_bcsel(b, nir_feq_imm(b, d, 0.0), y, corrected);
}

static nir_def *
air_inverse_hyperbolic(nir_builder *b, const char *op, nir_def *x)
{
   uint32_t was = b->fp_math_ctrl;
   b->fp_math_ctrl = nir_fp_exact;

   unsigned bits = x->bit_size;
   nir_def *v = nir_f2f32(b, x);
   nir_def *a = nir_fabs(b, v);
   nir_def *huge = nir_fadd_imm(b, nir_fmul_imm(b, nir_flog2(b, a), M_LN2), M_LN2);
   nir_def *r;

   if (!strcmp(op, "acosh")) {
      nir_def *m = nir_fadd_imm(b, v, -1.0);
      nir_def *root = nir_fsqrt(b, nir_fmul(b, m, nir_fadd_imm(b, v, 1.0)));
      r = nir_bcsel(b, nir_fge_imm(b, v, 0x1p28), huge, air_log1p(b, nir_fadd(b, m, root)));
   } else {
      if (!strcmp(op, "asinh")) {
         nir_def *t = nir_fmul(b, a, a);
         nir_def *q = nir_fdiv(b, t, nir_fadd_imm(b, nir_fsqrt(b, nir_fadd_imm(b, t, 1.0)), 1.0));
         r = nir_bcsel(b, nir_fge_imm(b, a, 0x1p28), huge, air_log1p(b, nir_fadd(b, a, q)));
      } else {
         nir_def *q = nir_fdiv(b, nir_fmul_imm(b, a, 2.0),
                               nir_fsub(b, nir_imm_float(b, 1.0), a));
         r = nir_fmul_imm(b, air_log1p(b, q), 0.5);
      }
      r = nir_bcsel(b, nir_ilt_imm(b, v, 0), nir_fneg(b, r), r);
   }

   r = nir_f2fN(b, r, bits);
   b->fp_math_ctrl = was;
   return r;
}

static nir_op
simd_reduction(const char *op, bool is_float, bool is_signed)
{
   if (!strcmp(op, "sum"))
      return is_float ? nir_op_fadd : nir_op_iadd;
   if (!strcmp(op, "product"))
      return is_float ? nir_op_fmul : nir_op_imul;
   if (!strcmp(op, "max"))
      return is_float ? nir_op_fmax : is_signed ? nir_op_imax : nir_op_umax;
   if (!strcmp(op, "min"))
      return is_float ? nir_op_fmin : is_signed ? nir_op_imin : nir_op_umin;
   if (!strcmp(op, "and"))
      return nir_op_iand;
   if (!strcmp(op, "or"))
      return nir_op_ior;
   if (!strcmp(op, "xor"))
      return nir_op_ixor;
   return nir_num_opcodes;
}

static bool
math_op(struct air_ctx *c, const struct air_inst *in, const struct air_name *n, bool *handled)
{
   const char *op = n->part[0];
   unsigned argc = in->num_operands - 1;

   if (strstr(op, "texture") || strstr(op, "_depth_") || !strncmp(op, "sample", 6) ||
       !strncmp(op, "gather", 6) || !strncmp(op, "read_", 5) || !strncmp(op, "write_", 6) ||
       strstr(op, "_lod_")) {
      *handled = false;
      return true;
   }

   nir_def *a[4] = { 0 };
   for (unsigned i = 0; i < argc && i < 4; i++)
      if (!(a[i] = air_get_ssa(c, in->operands[1 + i])))
         return false;

   bool is_float = air_type_is_float(air_type_scalar(in->base.type));

   bool is_signed = n->num >= 3 ? is_signed_part(n->part[1]) : true;
   nir_def *r = NULL;
   *handled = true;

   uint32_t was_exact = c->b.fp_math_ctrl;
   c->b.fp_math_ctrl = nir_fp_fast_math;

   if (!strcmp(op, "fast_fabs") || !strcmp(op, "fabs")) {
      r = nir_fabs(&c->b, a[0]);
   } else if (!strcmp(op, "fast_sqrt") || !strcmp(op, "sqrt")) {
      r = nir_fsqrt(&c->b, a[0]);
   } else if (!strcmp(op, "fast_rsqrt") || !strcmp(op, "rsqrt")) {
      r = nir_frsq(&c->b, a[0]);
   } else if (!strcmp(op, "fast_floor") || !strcmp(op, "floor")) {
      r = nir_ffloor(&c->b, a[0]);
   } else if (!strcmp(op, "fast_ceil") || !strcmp(op, "ceil")) {
      r = nir_fceil(&c->b, a[0]);
   } else if (!strcmp(op, "fast_round") || !strcmp(op, "round")) {
      nir_def *t = nir_ftrunc(&c->b, a[0]);
      nir_def *d = nir_fabs(&c->b, nir_fsub(&c->b, a[0], t));
      r = nir_bcsel(&c->b, nir_fge_imm(&c->b, d, 0.5),
                    nir_fadd(&c->b, t, nir_fsign(&c->b, a[0])), t);
   } else if (!strcmp(op, "fast_rint") || !strcmp(op, "rint")) {
      r = nir_fround_even(&c->b, a[0]);
   } else if (!strcmp(op, "fast_trunc") || !strcmp(op, "trunc")) {
      r = nir_ftrunc(&c->b, a[0]);
   } else if (!strcmp(op, "fast_fract") || !strcmp(op, "fract")) {
      r = nir_ffract(&c->b, a[0]);
   } else if (!strcmp(op, "fast_sin") || !strcmp(op, "sin")) {
      r = nir_fsin(&c->b, a[0]);
   } else if (!strcmp(op, "fast_cos") || !strcmp(op, "cos")) {
      r = nir_fcos(&c->b, a[0]);
   } else if (!strcmp(op, "fast_tan") || !strcmp(op, "tan")) {
      r = nir_fdiv(&c->b, nir_fsin(&c->b, a[0]), nir_fcos(&c->b, a[0]));
   } else if (!strcmp(op, "fast_atan2") || !strcmp(op, "atan2")) {
      nir_def *y = a[0], *x = a[1];
      nir_def *origin = nir_iand(&c->b, nir_feq_imm(&c->b, y, 0.0),
                                 nir_feq_imm(&c->b, x, 0.0));
      nir_def *mag = nir_fmul_imm(&c->b,
                                  nir_b2fN(&c->b, nir_ilt_imm(&c->b, x, 0),
                                           y->bit_size),
                                  M_PI);
      nir_def *at_origin =
         nir_bcsel(&c->b, nir_ilt_imm(&c->b, y, 0), nir_fneg(&c->b, mag), mag);
      r = nir_bcsel(&c->b, origin, at_origin, nir_atan2(&c->b, y, x));
   } else if (!strcmp(op, "fast_asin") || !strcmp(op, "asin") ||
              !strcmp(op, "fast_acos") || !strcmp(op, "acos")) {
      nir_def *x = a[0];
      nir_def *root = nir_fsqrt(&c->b,
         nir_fmul(&c->b, nir_fsub(&c->b, nir_imm_floatN_t(&c->b, 1.0, x->bit_size), x),
                  nir_fadd_imm(&c->b, x, 1.0)));
      bool is_asin = !strcmp(op, "fast_asin") || !strcmp(op, "asin");
      r = is_asin ? nir_atan2(&c->b, x, root) : nir_atan2(&c->b, root, x);
   } else if (!strcmp(op, "fast_atan") || !strcmp(op, "atan")) {
      r = nir_atan(&c->b, a[0]);
   } else if (!strcmp(op, "fast_sinh") || !strcmp(op, "sinh")) {
      unsigned bits = a[0]->bit_size;
      nir_def *big = nir_fge_imm(&c->b, nir_fabs(&c->b, a[0]),
                                 bits > 16 ? 0x1p-12 : 0x1p-5);
      r = nir_bcsel(&c->b, big,
                    nir_fmul_imm(&c->b,
                                 nir_fsub(&c->b, nir_fexp(&c->b, a[0]),
                                          nir_fexp(&c->b, nir_fneg(&c->b, a[0]))), 0.5),
                    a[0]);
   } else if (!strcmp(op, "fast_cosh") || !strcmp(op, "cosh")) {
      r = nir_fmul_imm(&c->b, nir_fadd(&c->b, nir_fexp(&c->b, a[0]),
                                       nir_fexp(&c->b, nir_fneg(&c->b, a[0]))), 0.5);
   } else if (!strcmp(op, "fast_tanh") || !strcmp(op, "tanh")) {
      unsigned bits = a[0]->bit_size;
      nir_def *x = nir_fmin(&c->b, nir_fmax(&c->b, a[0],
                                            nir_imm_floatN_t(&c->b, bits > 16 ? -10.0 : -4.2, bits)),
                            nir_imm_floatN_t(&c->b, bits > 16 ? 10.0 : 4.2, bits));
      nir_def *ex = nir_fexp(&c->b, x), *enx = nir_fexp(&c->b, nir_fneg(&c->b, x));
      uint32_t was = c->b.fp_math_ctrl;
      c->b.fp_math_ctrl = nir_fp_exact;
      nir_def *regular = nir_fge_imm(&c->b, nir_fabs(&c->b, a[0]),
                                     bits > 16 ? 0x1p-12 : 0x1p-5);
      c->b.fp_math_ctrl = was;
      r = nir_bcsel(&c->b, regular,
                    nir_fdiv(&c->b, nir_fsub(&c->b, ex, enx), nir_fadd(&c->b, ex, enx)),
                    a[0]);
   } else if (!strcmp(op, "asinh") || !strcmp(op, "acosh") || !strcmp(op, "atanh") ||
              !strcmp(op, "fast_asinh") || !strcmp(op, "fast_acosh") ||
              !strcmp(op, "fast_atanh")) {
      r = air_inverse_hyperbolic(&c->b, op + (op[0] == 'f' ? 5 : 0), a[0]);
   } else if (!strcmp(op, "fast_exp") || !strcmp(op, "exp")) {
      r = nir_fexp2(&c->b, nir_fmul_imm(&c->b, a[0], M_LOG2E));
   } else if (!strcmp(op, "fast_exp2") || !strcmp(op, "exp2")) {
      r = nir_fexp2(&c->b, a[0]);
   } else if (!strcmp(op, "fast_exp10") || !strcmp(op, "exp10")) {
      r = nir_fexp2(&c->b, nir_fmul_imm(&c->b, a[0], 3.321928094887362));
   } else if (!strcmp(op, "fast_log") || !strcmp(op, "log")) {
      r = nir_fmul_imm(&c->b, nir_flog2(&c->b, a[0]), 1.0 / M_LOG2E);
   } else if (!strcmp(op, "fast_log2") || !strcmp(op, "log2")) {
      r = nir_flog2(&c->b, a[0]);
   } else if (!strcmp(op, "fast_log10") || !strcmp(op, "log10")) {
      r = nir_fmul_imm(&c->b, nir_flog2(&c->b, a[0]), 0.30102999566398120);
   } else if (!strcmp(op, "fast_pow") || !strcmp(op, "pow") ||
              !strcmp(op, "fast_powr") || !strcmp(op, "powr")) {
      r = nir_fpow(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "fast_fmod") || !strcmp(op, "fmod") ||
              !strcmp(op, "fast_mod") || !strcmp(op, "mod")) {
      r = air_fmod(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "fast_divide") || !strcmp(op, "divide")) {
      r = nir_fdiv(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "saturate") || !strcmp(op, "fast_saturate")) {
      r = nir_fsat(&c->b, a[0]);
   } else if (!strcmp(op, "sign") && is_float) {
      nir_def *x = a[0];
      nir_def *pos = nir_b2fN(&c->b, nir_fgt_imm(&c->b, x, 0.0), x->bit_size);
      nir_def *neg = nir_b2fN(&c->b, nir_flt_imm(&c->b, x, 0.0), x->bit_size);
      r = nir_bcsel(&c->b, nir_feq_imm(&c->b, x, 0.0), x,
                    nir_fsub(&c->b, pos, neg));
   } else if (!strcmp(op, "sign")) {
      r = nir_isign(&c->b, a[0]);
   } else if (!strcmp(op, "mix")) {
      r = nir_fadd(&c->b, a[0],
                   nir_fmul(&c->b, a[2], nir_fsub(&c->b, a[1], a[0])));
   } else if (!strcmp(op, "dot")) {
      r = nir_fdot(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "fast_fmin") || !strcmp(op, "fmin") || !strcmp(op, "min")) {
      r = is_float ? nir_fmin(&c->b, a[0], a[1])
                   : (is_signed ? nir_imin(&c->b, a[0], a[1]) : nir_umin(&c->b, a[0], a[1]));
   } else if (!strcmp(op, "fast_fmax") || !strcmp(op, "fmax") || !strcmp(op, "max")) {
      r = is_float ? nir_fmax(&c->b, a[0], a[1])
                   : (is_signed ? nir_imax(&c->b, a[0], a[1]) : nir_umax(&c->b, a[0], a[1]));
   } else if (!strcmp(op, "fast_fmax3") || !strcmp(op, "fmax3") || !strcmp(op, "max3")) {
      r = is_float ? nir_fmax(&c->b, nir_fmax(&c->b, a[0], a[1]), a[2])
                   : (is_signed ? nir_imax(&c->b, nir_imax(&c->b, a[0], a[1]), a[2]) : nir_umax(&c->b, nir_umax(&c->b, a[0], a[1]), a[2]));
   } else if (!strcmp(op, "fast_fmin3") || !strcmp(op, "fmin3") || !strcmp(op, "min3")) {
      r = is_float ? nir_fmin(&c->b, nir_fmin(&c->b, a[0], a[1]), a[2])
                   : (is_signed ? nir_imin(&c->b, nir_imin(&c->b, a[0], a[1]), a[2]) : nir_umin(&c->b, nir_umin(&c->b, a[0], a[1]), a[2]));
   } else if (!strcmp(op, "fast_fmedian3") || !strcmp(op, "fmedian3") || !strcmp(op, "median3")) {
      if (is_float)
         r = nir_fmax(&c->b, nir_fmin(&c->b, a[0], a[1]), nir_fmin(&c->b, nir_fmax(&c->b, a[0], a[1]), a[2]));
      else if (is_signed)
         r = nir_imax(&c->b, nir_imin(&c->b, a[0], a[1]), nir_imin(&c->b, nir_imax(&c->b, a[0], a[1]), a[2]));
      else
         r = nir_umax(&c->b, nir_umin(&c->b, a[0], a[1]), nir_umin(&c->b, nir_umax(&c->b, a[0], a[1]), a[2]));
   } else if (!strcmp(op, "fast_clamp") || !strcmp(op, "clamp")) {
      if (is_float)
         r = nir_fmin(&c->b, nir_fmax(&c->b, a[0], a[1]), a[2]);
      else if (is_signed)
         r = nir_imin(&c->b, nir_imax(&c->b, a[0], a[1]), a[2]);
      else
         r = nir_umin(&c->b, nir_umax(&c->b, a[0], a[1]), a[2]);
   } else if (!strcmp(op, "fast_ldexp") || !strcmp(op, "ldexp")) {
      r = nir_ldexp(&c->b, a[0], nir_i2i32(&c->b, a[1]));
   } else if (!strcmp(op, "fast_fma") || !strcmp(op, "fma") || !strcmp(op, "mad")) {
      r = nir_ffma(&c->b, a[0], a[1], a[2]);
   } else if (!strcmp(op, "abs")) {
      r = is_float ? nir_fabs(&c->b, a[0]) : nir_iabs(&c->b, a[0]);
   } else if (!strcmp(op, "abs_diff")) {
      r = is_signed ? nir_iabs(&c->b, nir_isub(&c->b, a[0], a[1]))
                    : nir_isub(&c->b, nir_umax(&c->b, a[0], a[1]),
                               nir_umin(&c->b, a[0], a[1]));
   } else if (!strcmp(op, "add_sat")) {
      r = is_signed ? nir_iadd_sat(&c->b, a[0], a[1]) : nir_uadd_sat(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "sub_sat")) {
      r = is_signed ? nir_isub_sat(&c->b, a[0], a[1]) : nir_usub_sat(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "mul_hi")) {
      r = is_signed ? nir_imul_high(&c->b, a[0], a[1]) : nir_umul_high(&c->b, a[0], a[1]);
   } else if (!strcmp(op, "popcount")) {
      r = nir_bit_count(&c->b, a[0]);
   } else if (!strcmp(op, "clz")) {
      r = nir_uclz(&c->b, a[0]);
   } else if (!strcmp(op, "ctz")) {
      nir_def *lsb = nir_find_lsb(&c->b, a[0]);
      r = nir_bcsel(&c->b, nir_ieq_imm(&c->b, a[0], 0),
                    nir_imm_intN_t(&c->b, a[0]->bit_size, a[0]->bit_size), lsb);
   } else if (!strcmp(op, "reverse_bits")) {
      r = nir_bitfield_reverse(&c->b, a[0]);
   } else if (!strcmp(op, "rotate")) {
      r = nir_urol(&c->b, a[0], nir_u2u32(&c->b, a[1]));
   } else if (!strcmp(op, "extract_bits")) {
      r = is_signed ? nir_ibitfield_extract(&c->b, a[0], nir_u2u32(&c->b, a[1]),
                                            nir_u2u32(&c->b, a[2]))
                    : nir_ubitfield_extract(&c->b, a[0], nir_u2u32(&c->b, a[1]),
                                            nir_u2u32(&c->b, a[2]));
   } else if (!strcmp(op, "insert_bits")) {
      r = nir_bitfield_insert(&c->b, a[0], a[1], nir_u2u32(&c->b, a[2]),
                              nir_u2u32(&c->b, a[3]));
   } else if (!strcmp(op, "dfdx")) {
      r = nir_ddx(&c->b, a[0]);
   } else if (!strcmp(op, "dfdy")) {
      r = nir_ddy(&c->b, a[0]);
   } else if (!strcmp(op, "fwidth")) {
      r = nir_fadd(&c->b, nir_fabs(&c->b, nir_ddx(&c->b, a[0])),
                   nir_fabs(&c->b, nir_ddy(&c->b, a[0])));
   } else if (!strcmp(op, "get_simd_width") || !strcmp(op, "get_thread_execution_width") || !strcmp(op, "get_simdgroup_size")) {
      r = nir_load_subgroup_size(&c->b);
   } else if (!strcmp(op, "all")) {
      r = nir_ball(&c->b, a[0]);
   } else if (!strcmp(op, "any")) {
      r = nir_bany(&c->b, a[0]);
   } else if ((!strncmp(op, "simd_", 5) || !strncmp(op, "quad_", 5)) &&
              simd_reduction(op + 5, is_float, is_signed) != nir_num_opcodes) {
      r = nir_reduce(&c->b, a[0],
                     .reduction_op = simd_reduction(op + 5, is_float, is_signed),
                     .cluster_size = op[0] == 'q' ? 4 : 0);
   } else if (!strncmp(op, "simd_prefix_inclusive_", 22) &&
              simd_reduction(op + 22, is_float, is_signed) != nir_num_opcodes) {
      r = nir_inclusive_scan(&c->b, a[0],
                             .reduction_op = simd_reduction(op + 22, is_float, is_signed));
   } else if (!strncmp(op, "simd_prefix_exclusive_", 22) &&
              simd_reduction(op + 22, is_float, is_signed) != nir_num_opcodes) {
      r = nir_exclusive_scan(&c->b, a[0],
                             .reduction_op = simd_reduction(op + 22, is_float, is_signed));
   } else if (!strcmp(op, "is_uniform")) {
      r = is_float ? nir_vote_feq(&c->b, 1, a[0]) : nir_vote_ieq(&c->b, 1, a[0]);
   } else if (!strcmp(op, "normalize_function_constant_predicate")) {
      r = nir_b2iN(&c->b, nir_ine_imm(&c->b, a[0], 0),
                   air_nir_bit_size(c, in->base.type));
   } else if (!strcmp(op, "unpack") && n->num >= 2 &&
              !strcmp(n->part[1], "unorm4x8")) {
      r = nir_unpack_unorm_4x8(&c->b, a[0]);
      if (air_nir_bit_size(c, in->base.type) == 16)
         r = nir_f2f16(&c->b, r);
   } else if (!strcmp(op, "convert")) {
      if (n->num < 5) {
         c->b.fp_math_ctrl = was_exact;
         return air_error(c, "intrinsic: %s (a convert without both types)", op);
      }
      const struct air_type *dt = in->base.type;
      const struct air_type *st = in->operands[1]->type;
      unsigned bits = air_nir_bit_size(c, dt);
      bool dst_float = n->part[1][0] == 'f';
      bool src_float = n->part[3][0] == 'f';
      bool src_signed = n->part[3][0] == 's';
      nir_def *x = a[0];
      if (!src_float && air_type_bit_size(air_type_scalar(st)) == 1)
         x = src_signed ? nir_ineg(&c->b, nir_b2i32(&c->b, x)) : nir_b2i32(&c->b, x);

      if (bits == 1)
         r = src_float ? nir_fneu_imm(&c->b, x, 0.0) : nir_ine_imm(&c->b, x, 0);
      else if (dst_float && src_float)
         r = nir_f2fN(&c->b, x, bits);
      else if (dst_float)
         r = src_signed ? nir_i2fN(&c->b, x, bits) : nir_u2fN(&c->b, x, bits);
      else if (src_float)
         r = n->part[1][0] == 's' ? nir_f2iN(&c->b, x, bits) : nir_f2uN(&c->b, x, bits);
      else
         r = src_signed ? nir_i2iN(&c->b, x, bits) : nir_u2uN(&c->b, x, bits);
   } else {
      *handled = false;
   }

   c->b.fp_math_ctrl = was_exact;
   if (!*handled)
      return true;
   if (!r)
      return false;
   air_set(c, &in->base, air_val_ssa(c, r));
   return true;
}

static bool
fc_defined_op(struct air_ctx *c, const struct air_inst *in)
{
   if (in->num_operands != 2)
      return air_error(c, "intrinsic: air.is_function_constant_defined of %u arguments",
                       in->num_operands - 1);
   struct air_val *p = air_get(c, in->operands[1]);
   if (!p)
      return false;
   if (p->kind != AIR_VAL_PTR || p->ptr.class != AIR_PTR_FUNCTION_CONSTANT)
      return air_error(c, "intrinsic: air.is_function_constant_defined of something "
                          "that is not a function constant");
   bool defined = false;
   for (unsigned i = 0; c->options && i < c->options->num_constants; i++)
      if (c->options->constants[i].index == p->ptr.binding)
         defined = true;
   air_set(c, &in->base, air_val_ssa(c, nir_imm_bool(&c->b, defined)));
   return true;
}

static bool
atomic_op(struct air_ctx *c, const struct air_inst *in, const struct air_name *n)
{
   if (n->num < 3)
      return air_error(c, "intrinsic: an atomic without a name");
   const char *where = n->part[1];
   const char *op = n->part[2];
   bool is_signed = n->num >= 5 ? is_signed_part(n->part[3]) : true;

   struct air_val *pv = air_get(c, in->operands[1]);
   if (!pv)
      return false;
   if (pv->kind != AIR_VAL_PTR)
      return air_error(c, "intrinsic: an atomic on something that is not a pointer");
   struct air_ptr p = pv->ptr;

   bool shared = !strcmp(where, "local");
   if (shared != (p.class == AIR_PTR_SHARED))
      return air_error(c, "intrinsic: air.atomic.%s on %s memory", where,
                       p.class == AIR_PTR_SHARED ? "threadgroup" : "device");

   nir_def *off = p.offset ? p.offset
                           : p.class == AIR_PTR_GLOBAL ? nir_imm_int64(&c->b, 0)
                                                       : nir_imm_int(&c->b, 0);

   if (!strcmp(op, "cmpxchg"))
      return air_error(c, "intrinsic: air.atomic.%s.cmpxchg -- compare-exchange, whose "
                          "result is the old value and whose `expected` is a pointer "
                          "this does not write back yet", where);

   unsigned iorder = !strcmp(op, "load") ? 2 : 3;
   uint64_t order;
   if (in->num_operands <= iorder ||
       !air_const_uint(in->operands[iorder], &order))
      return air_error(c, "intrinsic: air.atomic.%s.%s with a memory order that is "
                          "not a constant", where, op);
   if (order != 0)
      return air_error(c, "intrinsic: air.atomic.%s.%s with memory_order %u; only "
                          "relaxed (0) is translated, and a stronger one needs a "
                          "barrier this does not emit", where, op, (unsigned)order);

   if (!strcmp(op, "load")) {
      nir_def *r = air_load_ptr(c, p, in->base.type, 0);
      if (!r)
         return false;
      air_set(c, &in->base, air_val_ssa(c, r));
      return true;
   }
   if (!strcmp(op, "store")) {
      nir_def *v = air_get_ssa(c, in->operands[2]);
      return v && air_store_ptr(c, p, v, 0);
   }

   nir_atomic_op aop;
   if (!strcmp(op, "add")) aop = nir_atomic_op_iadd;
   else if (!strcmp(op, "min")) aop = is_signed ? nir_atomic_op_imin : nir_atomic_op_umin;
   else if (!strcmp(op, "max")) aop = is_signed ? nir_atomic_op_imax : nir_atomic_op_umax;
   else if (!strcmp(op, "and")) aop = nir_atomic_op_iand;
   else if (!strcmp(op, "or")) aop = nir_atomic_op_ior;
   else if (!strcmp(op, "xor")) aop = nir_atomic_op_ixor;
   else if (!strcmp(op, "xchg")) aop = nir_atomic_op_xchg;
   else return air_error(c, "intrinsic: atomic %s", op);

   nir_def *v = air_get_ssa(c, in->operands[2]);
   if (!v)
      return false;
   nir_def *r;
   if (shared) {
      r = nir_shared_atomic(&c->b, v->bit_size, off, v, .atomic_op = aop);
   } else if (p.class == AIR_PTR_SSBO) {
      r = nir_ssbo_atomic(&c->b, v->bit_size, nir_imm_int(&c->b, p.binding), off, v,
                          .atomic_op = aop);
   } else if (p.class == AIR_PTR_GLOBAL) {
      r = nir_global_atomic(&c->b, v->bit_size, off, v, .atomic_op = aop);
   } else {
      return air_error(c, "intrinsic: an atomic on a pointer that is not a buffer");
   }
   if (in->base.type && in->base.type->kind != AIR_TYPE_VOID)
      air_set(c, &in->base, air_val_ssa(c, r));
   return true;
}

static bool
barrier_op(struct air_ctx *c, const struct air_inst *in, mesa_scope scope)
{
   uint64_t flags = 2;
   if (in->num_operands > 1)
      air_const_uint(in->operands[1], &flags);

   nir_variable_mode modes = 0;
   if (flags & 1)
      modes |= nir_var_mem_ssbo | nir_var_mem_global;
   if (flags & 2)
      modes |= nir_var_mem_shared;
   if (flags & 4)
      modes |= nir_var_image;
   if (!modes)
      modes = nir_var_mem_shared;

   nir_barrier(&c->b, .execution_scope = scope,
               .memory_scope = scope, .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = modes);
   return true;
}

static bool
discard_op(struct air_ctx *c, const struct air_inst *in)
{
   if (c->nir->info.stage != MESA_SHADER_FRAGMENT)
      return air_error(c, "intrinsic: air.discard_fragment in a %s shader",
                       mesa_shader_stage_name(c->nir->info.stage));
   nir_demote(&c->b);
   c->nir->info.fs.uses_discard = true;
   return true;
}

static enum air_type_kind
matrix_element(const struct air_value *v)
{
   const struct air_type *t = v->type;
   while (t && t->kind == AIR_TYPE_VECTOR)
      t = t->elem;
   return t ? t->kind : AIR_TYPE_FLOAT;
}

static nir_def *
matrix_to_f32(struct air_ctx *c, nir_def *v, enum air_type_kind kind)
{
   if (kind == AIR_TYPE_BFLOAT)
      return air_bfloat_to_f32(c, v);
   return v->bit_size == 32 ? v : nir_f2f32(&c->b, v);
}

static bool
simdgroup_matrix_op(struct air_ctx *c, const struct air_inst *in)
{
   nir_def *a = air_get_ssa(c, in->operands[1]);
   nir_def *b = air_get_ssa(c, in->operands[2]);
   nir_def *acc = air_get_ssa(c, in->operands[3]);
   if (!a || !b || !acc)
      return false;
   if (a->num_components != 2 || b->num_components != 2 || acc->num_components != 2)
      return air_error(c, "intrinsic: a simdgroup matrix that is not 8x8");

   nir_builder *nb = &c->b;
   enum air_type_kind ka = matrix_element(in->operands[1]);
   enum air_type_kind kb = matrix_element(in->operands[2]);
   enum air_type_kind kc = matrix_element(in->operands[3]);

   bool half_inputs = ka == AIR_TYPE_HALF && kb == AIR_TYPE_HALF;
   if (!half_inputs) {
      a = matrix_to_f32(c, a, ka);
      b = matrix_to_f32(c, b, kb);
   }
   nir_alu_type type = half_inputs ? nir_type_float16 : nir_type_float32;

   if (half_inputs && kc == AIR_TYPE_HALF) {
      nir_def *r = nir_cmat_muladd_agx(nb, a, b, acc, .src_type = type, .src_type2 = type);
      air_set(c, &in->base, air_val_ssa(c, r));
      return true;
   }

   nir_def *r = nir_cmat_muladd_agx(nb, a, b, matrix_to_f32(c, acc, kc), .src_type = type,
                                    .src_type2 = type);
   if (kc == AIR_TYPE_BFLOAT)
      r = air_f32_to_bfloat(c, r);
   else if (acc->bit_size != 32)
      r = nir_f2fN(nb, r, acc->bit_size);
   air_set(c, &in->base, air_val_ssa(c, r));
   return true;
}

static bool
simd_op(struct air_ctx *c, const struct air_inst *in, const struct air_name *n,
        bool *handled)
{
   const char *op = n->part[0];

   if (strncmp(op, "simd_", 5) && strncmp(op, "quad_", 5) &&
       strcmp(op, "get_sample_position")) {
      *handled = false;
      return true;
   }
   *handled = true;

   if (!strcmp(op, "simd_is_helper_thread")) {
      if (c->nir->info.stage != MESA_SHADER_FRAGMENT)
         return air_error(c, "intrinsic: air.simd_is_helper_thread in a %s shader "
                             "(there are no helper threads outside the fragment "
                             "stage)", mesa_shader_stage_name(c->nir->info.stage));
      air_set(c, &in->base, air_val_ssa(c, nir_is_helper_invocation(&c->b, 1)));
      return true;
   }

   nir_def *a0 = in->num_operands > 1 ? air_get_ssa(c, in->operands[1]) : NULL;
   if (in->num_operands > 1 && !a0)
      return false;

   if (!strcmp(op, "simd_ballot") || !strcmp(op, "quad_ballot")) {
      unsigned bits = air_nir_bit_size(c, in->base.type);
      nir_def *mask = nir_ballot(&c->b, 1, 32, a0);
      if (op[0] == 'q')
         mask = nir_iand_imm(&c->b,
                             nir_ushr(&c->b, mask,
                                      nir_iand_imm(&c->b, nir_load_subgroup_invocation(&c->b), ~3u)),
                             0xf);
      air_set(c, &in->base, air_val_ssa(c, nir_u2uN(&c->b, mask, bits)));
      return true;
   }

   if (!strcmp(op, "simd_shuffle_up") || !strcmp(op, "simd_shuffle_down") ||
       !strcmp(op, "simd_shuffle_xor") || !strcmp(op, "simd_broadcast")) {
      nir_def *arg = air_get_ssa(c, in->operands[2]);
      if (!arg)
         return false;
      arg = nir_u2u32(&c->b, arg);
      nir_def *r;
      if (!strcmp(op, "simd_shuffle_up"))
         r = nir_shuffle_up(&c->b, a0, arg);
      else if (!strcmp(op, "simd_shuffle_down"))
         r = nir_shuffle_down(&c->b, a0, arg);
      else if (!strcmp(op, "simd_shuffle_xor"))
         r = nir_shuffle_xor(&c->b, a0, arg);
      else
         r = nir_shuffle(&c->b, a0, arg);
      air_set(c, &in->base, air_val_ssa(c, r));
      return true;
   }

   if (!strcmp(op, "quad_shuffle") || !strcmp(op, "quad_broadcast")) {
      nir_def *lane = air_get_ssa(c, in->operands[2]);
      if (!lane)
         return false;
      nir_def *base = nir_iand_imm(&c->b, nir_load_subgroup_invocation(&c->b), ~3u);
      nir_def *src = nir_iadd(&c->b, base, nir_iand_imm(&c->b, nir_u2u32(&c->b, lane), 3));
      air_set(c, &in->base, air_val_ssa(c, nir_shuffle(&c->b, a0, src)));
      return true;
   }

   if (!strcmp(op, "simd_all") || !strcmp(op, "simd_any")) {
      bool all = !strcmp(op, "simd_all");
      air_set(c, &in->base,
              air_val_ssa(c, all ? nir_vote_all(&c->b, 1, a0)
                                 : nir_vote_any(&c->b, 1, a0)));
      return true;
   }

   if (!strcmp(op, "simd_broadcast_first")) {
      air_set(c, &in->base, air_val_ssa(c, nir_read_first_invocation(&c->b, a0)));
      return true;
   }

   if (!strcmp(op, "simd_shuffle_and_fill_up") ||
       !strcmp(op, "simd_shuffle_and_fill_down")) {
      nir_def *fill = air_get_ssa(c, in->operands[2]);
      nir_def *delta = air_get_ssa(c, in->operands[3]);
      nir_def *width = in->num_operands > 4 ? air_get_ssa(c, in->operands[4])
                                            : nir_imm_int(&c->b, 32);
      if (!fill || !delta || !width)
         return false;
      delta = nir_u2u32(&c->b, delta);
      width = nir_u2u32(&c->b, width);

      nir_def *lane = nir_load_subgroup_invocation(&c->b);
      nir_def *local = nir_umod(&c->b, lane, width);
      nir_def *base = nir_isub(&c->b, lane, local);
      nir_def *from_data, *from_fill, *use_data;
      if (!strcmp(op, "simd_shuffle_and_fill_up")) {
         use_data = nir_uge(&c->b, local, delta);
         from_data = nir_isub(&c->b, lane, delta);
         from_fill = nir_iadd(&c->b, base,
                              nir_iadd(&c->b, nir_isub(&c->b, width, delta), local));
      } else {
         nir_def *ahead = nir_iadd(&c->b, local, delta);
         use_data = nir_ult(&c->b, ahead, width);
         from_data = nir_iadd(&c->b, lane, delta);
         from_fill = nir_iadd(&c->b, base, nir_isub(&c->b, ahead, width));
      }
      nir_def *x = nir_shuffle(&c->b, a0, nir_umod_imm(&c->b, from_data, 32));
      nir_def *y = nir_shuffle(&c->b, fill, nir_umod_imm(&c->b, from_fill, 32));
      air_set(c, &in->base, air_val_ssa(c, nir_bcsel(&c->b, use_data, x, y)));
      return true;
   }

   if (!strcmp(op, "simd_shuffle")) {
      nir_def *lane = air_get_ssa(c, in->operands[2]);
      if (!lane)
         return false;
      air_set(c, &in->base,
              air_val_ssa(c, nir_shuffle(&c->b, a0, nir_u2u32(&c->b, lane))));
      return true;
   }

   if (!strcmp(op, "quad_shuffle_xor")) {
      nir_def *mask = air_get_ssa(c, in->operands[2]);
      if (!mask)
         return false;
      if (!nir_src_is_const(nir_src_for_ssa(mask)))
         return air_error(c, "intrinsic: air.%s with a mask that is not a constant",
                          n->part[0]);
      uint64_t m = nir_src_as_uint(nir_src_for_ssa(mask));
      switch (m) {
      case 0: air_set(c, &in->base, air_val_ssa(c, a0)); return true;
      case 1: air_set(c, &in->base,
                      air_val_ssa(c, nir_quad_swap_horizontal(&c->b, a0)));
              return true;
      case 2: air_set(c, &in->base,
                      air_val_ssa(c, nir_quad_swap_vertical(&c->b, a0)));
              return true;
      case 3: air_set(c, &in->base,
                      air_val_ssa(c, nir_quad_swap_diagonal(&c->b, a0)));
              return true;
      default:
         return air_error(c, "intrinsic: air.%s with mask %u, which leaves the quad",
                          n->part[0], (unsigned)m);
      }
   }

   if (!strcmp(op, "get_sample_position"))
      return air_error(c, "intrinsic: air.%s -- NIR's sample position is an offset "
                          "from the pixel centre and Metal's convention is not "
                          "attested anywhere on this machine; the two differ by half "
                          "a pixel, so this is left to a measurement", n->part[0]);

   *handled = false;
   return true;
}

static bool
llvm_op(struct air_ctx *c, const struct air_inst *in, const char *name)
{
   if (!strncmp(name, "llvm.lifetime.", 14) || !strcmp(name, "llvm.assume"))
      return true;
   if (!strncmp(name, "llvm.expect.", 12)) {
      nir_def *v = air_get_ssa(c, in->operands[1]);
      if (!v)
         return false;
      air_set(c, &in->base, air_val_ssa(c, v));
      return true;
   }
   if (!strncmp(name, "llvm.memcpy.", 12)) {
      struct air_val *dst = air_get(c, in->operands[1]);
      struct air_val *src = air_get(c, in->operands[2]);
      if (!dst || !src)
         return false;
      if (dst->kind != AIR_VAL_PTR || src->kind != AIR_VAL_PTR)
         return air_error(c, "intrinsic: memcpy that is not between pointers");
      uint64_t bytes;
      if (!air_const_uint(in->operands[3], &bytes))
         return air_error(c, "intrinsic: memcpy of a run-time length");

      unsigned align = MIN2(air_arg_align(c->m, in->paramattr, 0),
                            air_arg_align(c->m, in->paramattr, 1));
      unsigned step = 4;
      while (step > 1 && (!align || align % step || bytes % step))
         step /= 2;
      const struct air_type word = { .kind = AIR_TYPE_INT, .bits = step * 8 };
      for (uint64_t off = 0; off < bytes; off += step) {
         struct air_ptr s = air_ptr_add(c, src->ptr, nir_imm_int(&c->b, off));
         struct air_ptr d = air_ptr_add(c, dst->ptr, nir_imm_int(&c->b, off));
         nir_def *v = air_load_ptr(c, s, &word, step);
         if (!v || !air_store_ptr(c, d, v, step))
            return false;
      }
      return true;
   }
   if (!strncmp(name, "llvm.memset.", 12)) {
      struct air_val *dst = air_get(c, in->operands[1]);
      nir_def *byte = air_get_ssa(c, in->operands[2]);
      if (!dst || !byte)
         return false;
      if (dst->kind != AIR_VAL_PTR)
         return air_error(c, "intrinsic: memset of something that is not a pointer");
      uint64_t bytes;
      if (!air_const_uint(in->operands[3], &bytes) || bytes % 4)
         return air_error(c, "intrinsic: memset of a length that is not a multiple of 4");
      if (!nir_src_is_const(nir_src_for_ssa(byte)))
         return air_error(c, "intrinsic: memset of a run-time byte");
      uint32_t b = nir_src_as_uint(nir_src_for_ssa(byte)) & 0xff;
      uint32_t word = b | b << 8 | b << 16 | b << 24;
      for (uint64_t off = 0; off < bytes; off += 4) {
         struct air_ptr d = air_ptr_add(c, dst->ptr, nir_imm_int(&c->b, off));
         if (!air_store_ptr(c, d, nir_imm_int(&c->b, word), 4))
            return false;
      }
      return true;
   }

   if (!strncmp(name, "llvm.fmuladd.", 13)) {
      nir_def *a = air_get_ssa(c, in->operands[1]);
      nir_def *b = air_get_ssa(c, in->operands[2]);
      nir_def *d = air_get_ssa(c, in->operands[3]);
      if (!a || !b || !d)
         return false;
      air_set(c, &in->base, air_val_ssa(c, nir_ffma(&c->b, a, b, d)));
      return true;
   }
   if (!strncmp(name, "llvm.fabs.", 10)) {
      nir_def *a = air_get_ssa(c, in->operands[1]);
      if (!a)
         return false;
      air_set(c, &in->base, air_val_ssa(c, nir_fabs(&c->b, a)));
      return true;
   }
   if (!strncmp(name, "llvm.fshl.", 10) || !strncmp(name, "llvm.fshr.", 10)) {
      nir_def *hi = air_get_ssa(c, in->operands[1]);
      nir_def *lo = air_get_ssa(c, in->operands[2]);
      nir_def *s = air_get_ssa(c, in->operands[3]);
      if (!hi || !lo || !s)
         return false;
      unsigned bits = hi->bit_size;
      nir_def *amount = nir_iand_imm(&c->b, s, bits - 1);
      nir_def *rest = nir_isub(&c->b, nir_imm_intN_t(&c->b, bits, bits), amount);
      nir_def *r;
      if (name[8] == 'l')
         r = nir_ior(&c->b, nir_ishl(&c->b, hi, nir_u2u32(&c->b, amount)),
                     nir_ushr(&c->b, lo, nir_u2u32(&c->b, rest)));
      else
         r = nir_ior(&c->b, nir_ushr(&c->b, lo, nir_u2u32(&c->b, amount)),
                     nir_ishl(&c->b, hi, nir_u2u32(&c->b, rest)));
      nir_def *zero = nir_ieq_imm(&c->b, amount, 0);
      r = nir_bcsel(&c->b, zero, name[8] == 'l' ? hi : lo, r);
      air_set(c, &in->base, air_val_ssa(c, r));
      return true;
   }
   static const struct {
      const char *prefix;
      nir_op op;
      unsigned srcs;
   } llvm_alu[] = {
      { "llvm.smin.", nir_op_imin, 2 },
      { "llvm.smax.", nir_op_imax, 2 },
      { "llvm.umin.", nir_op_umin, 2 },
      { "llvm.umax.", nir_op_umax, 2 },
      { "llvm.minnum.", nir_op_fmin, 2 },
      { "llvm.maxnum.", nir_op_fmax, 2 },
      { "llvm.minimum.", nir_op_fmin, 2 },
      { "llvm.maximum.", nir_op_fmax, 2 },
      { "llvm.fma.", nir_op_ffma, 3 },
      { "llvm.sqrt.", nir_op_fsqrt, 1 },
      { "llvm.floor.", nir_op_ffloor, 1 },
      { "llvm.ceil.", nir_op_fceil, 1 },
      { "llvm.trunc.", nir_op_ftrunc, 1 },
      { "llvm.rint.", nir_op_fround_even, 1 },
      { "llvm.roundeven.", nir_op_fround_even, 1 },
      { "llvm.exp2.", nir_op_fexp2, 1 },
      { "llvm.log2.", nir_op_flog2, 1 },
      { "llvm.abs.", nir_op_iabs, 1 },
      { "llvm.bitreverse.", nir_op_bitfield_reverse, 1 },
      { "llvm.ctpop.", nir_op_bit_count, 1 },
   };
   for (unsigned i = 0; i < ARRAY_SIZE(llvm_alu); i++) {
      if (strncmp(name, llvm_alu[i].prefix, strlen(llvm_alu[i].prefix)))
         continue;
      nir_def *src[3] = { 0 };
      for (unsigned k = 0; k < llvm_alu[i].srcs; k++)
         if (!(src[k] = air_get_ssa(c, in->operands[1 + k])))
            return false;
      nir_def *r = nir_build_alu(&c->b, llvm_alu[i].op, src[0], src[1], src[2], NULL);
      unsigned bits = air_nir_bit_size(c, in->base.type);
      if (r->bit_size != bits)
         r = nir_u2uN(&c->b, r, bits);
      air_set(c, &in->base, air_val_ssa(c, r));
      return true;
   }
   if (!strcmp(name, "llvm.trap"))
      return air_error(c, "intrinsic: llvm.trap");
   return air_error(c, "intrinsic: %s", name);
}

struct air_tex_name {
   const char *op;
   const char *query;
   bool compare;
   bool depth;
   enum glsl_sampler_dim dim;
   bool is_array, is_ms, is_buffer;
   bool grad;
   bool no_offset;
};

static bool
eat(const char **s, const char *prefix)
{
   size_t n = strlen(prefix);
   if (strncmp(*s, prefix, n))
      return false;
   *s += n;
   return true;
}

static bool
parse_tex_name(const char *name, struct air_tex_name *t)
{
   memset(t, 0, sizeof(*t));
   const char *s = name;

   if (eat(&s, "sample_compare_")) {
      t->op = "sample";
      t->compare = true;
   } else if (eat(&s, "sample_")) {
      t->op = "sample";
   } else if (eat(&s, "gather_compare_")) {
      t->op = "gather";
      t->compare = true;
   } else if (eat(&s, "gather_")) {
      t->op = "gather";
   } else if (eat(&s, "read_")) {
      t->op = "read";
   } else if (eat(&s, "write_")) {
      t->op = "write";
   } else if (eat(&s, "calculate_clamped_lod_") || eat(&s, "calculate_unclamped_lod_")) {
      t->op = "lod";
   } else if (eat(&s, "get_")) {
      t->op = "get";
      static const char *queries[] = {
         "num_mip_levels_", "num_samples_", "array_size_", "width_", "height_", "depth_",
      };
      static const char *names[] = {
         "num_mip_levels", "num_samples", "array_size", "width", "height", "depth",
      };
      for (unsigned i = 0; i < ARRAY_SIZE(queries); i++) {
         if (eat(&s, queries[i])) {
            t->query = names[i];
            break;
         }
      }
      if (!t->query)
         return false;
   } else {
      return false;
   }

   if (eat(&s, "texture_buffer_1d")) {
      t->dim = GLSL_SAMPLER_DIM_BUF;
      t->is_buffer = true;
      return *s == 0;
   }
   if (eat(&s, "depth_"))
      t->depth = true;
   else if (!eat(&s, "texture_"))
      return false;

   size_t len = strlen(s);
   if (len > 5 && !strcmp(s + len - 5, "_grad")) {
      t->grad = true;
      len -= 5;
   }

   static const struct {
      const char *suffix;
      enum glsl_sampler_dim dim;
      bool array, ms, no_offset;
   } dims[] = {
      { "cube_array", GLSL_SAMPLER_DIM_CUBE, true, false, true },
      { "2d_ms_array", GLSL_SAMPLER_DIM_MS, true, true, false },
      { "2d_array", GLSL_SAMPLER_DIM_2D, true, false, false },
      { "1d_array", GLSL_SAMPLER_DIM_1D, true, false, false },
      { "2d_ms", GLSL_SAMPLER_DIM_MS, false, true, false },
      { "cube", GLSL_SAMPLER_DIM_CUBE, false, false, true },
      { "1d", GLSL_SAMPLER_DIM_1D, false, false, false },
      { "2d", GLSL_SAMPLER_DIM_2D, false, false, false },
      { "3d", GLSL_SAMPLER_DIM_3D, false, false, false },
   };
   for (unsigned i = 0; i < ARRAY_SIZE(dims); i++) {
      if (strlen(dims[i].suffix) == len && !strncmp(s, dims[i].suffix, len)) {
         t->dim = dims[i].dim;
         t->is_array = dims[i].array;
         t->is_ms = dims[i].ms;
         t->no_offset = dims[i].no_offset;
         return true;
      }
   }
   return false;
}

static unsigned
coord_components_of(const struct air_tex_name *t)
{
   unsigned n = t->dim == GLSL_SAMPLER_DIM_1D ? 1 :
                t->dim == GLSL_SAMPLER_DIM_3D ? 3 :
                t->dim == GLSL_SAMPLER_DIM_CUBE ? 3 :
                t->dim == GLSL_SAMPLER_DIM_BUF ? 1 : 2;
   return n + (t->is_array ? 1 : 0);
}

static nir_alu_type
tex_dest_type(struct air_ctx *c, const struct air_type *ret, const struct air_name *n)
{
   const struct air_type *t = ret;
   if (t->kind == AIR_TYPE_STRUCT && t->num_members)
      t = t->members[0];
   const struct air_type *scalar = air_type_scalar(t);
   unsigned bits = air_type_bit_size(scalar);
   if (air_type_is_float(scalar))
      return nir_type_float | bits;

   for (unsigned i = 1; i < n->num; i++) {
      if (!strcmp(n->part[i], "s"))
         return nir_type_int | bits;
      if (!strcmp(n->part[i], "u"))
         return nir_type_uint | bits;
   }
   return nir_type_uint | bits;
}

static bool
tex_handle(struct air_ctx *c, const struct air_inst *in, unsigned operand,
           enum air_ptr_class want, struct air_ptr *out)
{
   struct air_val *v = air_get(c, in->operands[operand]);
   if (!v)
      return false;
   if (v->kind != AIR_VAL_PTR || v->ptr.class != want)
      return air_error(c, "intrinsic: argument %u is not a %s", operand - 1,
                       want == AIR_PTR_TEXTURE ? "texture" : "sampler");
   *out = v->ptr;
   return true;
}

static bool
tex_flag(struct air_ctx *c, const struct air_inst *in, unsigned operand, uint64_t *out)
{
   if (!air_const_uint(in->operands[operand], out))
      return air_error(c, "intrinsic: argument %u is not a constant", operand - 1);
   return true;
}

static void
set_tex_result(struct air_ctx *c, const struct air_inst *in, nir_def *value)
{
   const struct air_type *ret = in->base.type;
   if (ret->kind != AIR_TYPE_STRUCT) {
      air_set(c, &in->base, air_val_ssa(c, value));
      return;
    }
   struct air_val *agg = rzalloc(c->mem_ctx, struct air_val);
   agg->kind = AIR_VAL_AGG;
   agg->num_elems = ret->num_members;
   agg->elems = rzalloc_array(c->mem_ctx, struct air_val *, MAX2(ret->num_members, 1));
   agg->elems[0] = air_val_ssa(c, value);
   for (unsigned i = 1; i < ret->num_members; i++) {
      unsigned bits = air_nir_bit_size(c, ret->members[i]);
      agg->elems[i] = air_val_ssa(c, nir_imm_intN_t(&c->b, 0, bits));
   }
   air_set(c, &in->base, agg);
}

static nir_def *
query_texture(struct air_ctx *c, const struct air_ptr *tex, const struct air_tex_name *t,
              nir_texop op, nir_def *lod, unsigned comps)
{
   if (tex->is_image) {
      nir_def *index = nir_imm_int(&c->b, tex->binding);
      switch (op) {
      case nir_texop_txs: {
         unsigned n = comps ? comps :
            (t->dim == GLSL_SAMPLER_DIM_1D || t->dim == GLSL_SAMPLER_DIM_BUF ? 1 :
             t->dim == GLSL_SAMPLER_DIM_3D ? 3 : 2) + (t->is_array ? 1 : 0);
         return nir_image_size(&c->b, n, 32, index, lod ? lod : nir_imm_int(&c->b, 0),
                               .image_dim = t->dim, .image_array = t->is_array);
      }
      case nir_texop_query_levels:
         return nir_image_levels(&c->b, 32, index, .image_dim = t->dim,
                                 .image_array = t->is_array);
      default:
         return nir_image_samples(&c->b, 32, index, .image_dim = t->dim,
                                  .image_array = t->is_array);
      }
   }

   nir_tex_instr *q = nir_tex_instr_create(c->nir, lod ? 1 : 0);
   q->op = op;
   q->sampler_dim = t->dim;
   q->is_array = t->is_array;
   q->dest_type = nir_type_int32;
   q->texture_index = tex->binding;
   q->sampler_index = 0;
   if (lod)
      q->src[0] = (nir_tex_src){ .src_type = nir_tex_src_lod, .src = nir_src_for_ssa(lod) };

   if (comps == 0)
      comps = nir_tex_instr_dest_size(q);
   nir_def_init(&q->instr, &q->def, comps, 32);
   nir_builder_instr_insert(&c->b, &q->instr);
   return &q->def;
}

static bool
all_zero(nir_def *def)
{
   if (!nir_src_is_const(nir_src_for_ssa(def)))
      return false;
   for (unsigned i = 0; i < def->num_components; i++)
      if (nir_src_comp_as_int(nir_src_for_ssa(def), i) != 0)
         return false;
   return true;
}

static nir_def *
tex_coord_and_layer(struct air_ctx *c, const struct air_inst *in,
                    const struct air_tex_name *t, const struct air_name *n,
                    unsigned *arg, unsigned ncoord)
{
   if (in->num_operands <= *arg) {
      air_error(c, "intrinsic: air.%s without a coordinate", n->part[0]);
      return NULL;
   }
   const struct air_value *cv = in->operands[*arg];
   nir_def *coord = air_get_ssa(c, cv);
   if (!coord)
      return NULL;
   (*arg)++;
   bool is_float = air_type_is_float(air_type_scalar(cv->type));
   if (!is_float)
      coord = nir_u2u32(&c->b, coord);

   if (t->is_array) {
      if (in->num_operands <= *arg) {
         air_error(c, "intrinsic: air.%s without the array index its signature has",
                   n->part[0]);
         return NULL;
      }
      nir_def *layer = air_get_ssa(c, in->operands[(*arg)++]);
      if (!layer)
         return NULL;
      if (layer->num_components != 1) {
         air_error(c, "intrinsic: air.%s with a %u-component array index",
                   n->part[0], layer->num_components);
         return NULL;
      }
      layer = is_float ? nir_u2fN(&c->b, layer, coord->bit_size)
                       : nir_u2u32(&c->b, layer);

      nir_def *comps[4];
      unsigned nc = MIN2(coord->num_components, 3);
      for (unsigned i = 0; i < nc; i++)
         comps[i] = nir_channel(&c->b, coord, i);
      comps[nc] = layer;
      coord = nir_vec(&c->b, comps, nc + 1);
   }

   if (coord->num_components != ncoord) {
      air_error(c, "intrinsic: air.%s with a %u-component coordinate, wanting %u",
                n->part[0], coord->num_components, ncoord);
      return NULL;
   }
   return coord;
}

static bool
texture_op(struct air_ctx *c, const struct air_inst *in, const struct air_name *n)
{
   struct air_tex_name t;
   if (!parse_tex_name(n->part[0], &t))
      return air_error(c, "intrinsic: air.%s (a texture name this cannot take apart)",
                       n->part[0]);
   if (t.is_buffer)
      return air_error(c, "intrinsic: air.%s (texture buffers, not yet)", n->part[0]);

   if (t.compare && !t.depth)
      return air_error(c, "intrinsic: air.%s (a comparison of a colour texture, which "
                          "Metal declares on depth textures only)", n->part[0]);
   if (t.compare && !strcmp(t.op, "gather"))
      return air_error(c, "intrinsic: air.%s (gather_compare: four comparisons in one "
                          "instruction, which nothing measured here attests -- no module "
                          "of the 456 and none of Resident Evil 4's 7 879 calls one -- so "
                          "there is nothing to check an answer against)", n->part[0]);

   if (t.grad && strcmp(t.op, "sample"))
      return air_error(c, "intrinsic: air.%s (a gradient form of %s, which Metal has no "
                          "signature for)", n->part[0], t.op);

   struct air_ptr tex;
   if (!tex_handle(c, in, 1, AIR_PTR_TEXTURE, &tex))
      return false;

   unsigned arg = 2;
   struct air_ptr samp = { 0 };
   bool have_sampler = !strcmp(t.op, "sample") || !strcmp(t.op, "gather") ||
                       !strcmp(t.op, "lod");
   if (have_sampler) {
      if (!tex_handle(c, in, arg, AIR_PTR_SAMPLER, &samp))
         return false;
      arg++;
   }

   if (t.depth) {
      uint64_t plane;
      if (!tex_flag(c, in, arg, &plane))
         return false;
      if (plane != 1)
         return air_error(c, "intrinsic: air.%s with aspect %u (only 1 is understood)",
                          n->part[0], (unsigned)plane);
      arg++;
   }

   unsigned ncoord = coord_components_of(&t);
   nir_alu_type dest_type = tex_dest_type(c, in->base.type, n);
   unsigned dest_bits = nir_alu_type_get_type_size(dest_type);

   if (!strcmp(t.op, "get")) {
      nir_def *res;
      if (!strcmp(t.query, "num_samples")) {
         res = query_texture(c, &tex, &t, nir_texop_texture_samples, NULL, 1);
      } else if (!strcmp(t.query, "num_mip_levels")) {
         res = query_texture(c, &tex, &t, nir_texop_query_levels, NULL, 1);
      } else {
         nir_def *lod = nir_imm_int(&c->b, 0);
         if (in->num_operands > arg) {
            nir_def *given = air_get_ssa(c, in->operands[arg]);
            if (!given)
               return false;
            lod = nir_u2u32(&c->b, given);
         }
         nir_def *size = query_texture(c, &tex, &t, nir_texop_txs, lod, 0);
         unsigned comp = !strcmp(t.query, "width") ? 0 :
                         !strcmp(t.query, "height") ? 1 :
                         !strcmp(t.query, "depth") ? 2 : size->num_components - 1;
         if (!strcmp(t.query, "array_size") && !t.is_array)
            return air_error(c, "intrinsic: air.%s on a texture that is not an array",
                             n->part[0]);
         if (comp >= size->num_components)
            return air_error(c, "intrinsic: air.%s asks for component %u of %u",
                             n->part[0], comp, size->num_components);
         res = nir_channel(&c->b, size, comp);
      }
      air_set(c, &in->base, air_val_ssa(c, nir_u2uN(&c->b, res, dest_bits)));
      return true;
   }

   if (!strcmp(t.op, "write")) {
      nir_def *coord = tex_coord_and_layer(c, in, &t, n, &arg, ncoord);
      if (!coord)
         return false;
      nir_def *value = air_get_ssa(c, in->operands[arg++]);
      if (!value)
         return false;
      uint64_t lod;
      if (!tex_flag(c, in, arg, &lod))
         return false;
      if (lod != 0)
         return air_error(c, "intrinsic: air.%s to mip level %u (only 0 is handled)",
                          n->part[0], (unsigned)lod);
      if (!tex.is_image)
         return air_error(c, "intrinsic: air.%s to a texture the interface says is not "
                             "written", n->part[0]);
      nir_image_store(&c->b, nir_imm_int(&c->b, tex.binding),
                      nir_pad_vector(&c->b, nir_u2u32(&c->b, coord), 4),
                      nir_imm_int(&c->b, 0), nir_pad_vector(&c->b, value, 4),
                      nir_imm_int(&c->b, 0),
                      .image_dim = t.dim, .image_array = t.is_array,
                      .src_type = dest_type);
      return true;
   }

   nir_def *coord = tex_coord_and_layer(c, in, &t, n, &arg, ncoord);
   if (!coord)
      return false;

   if (!strcmp(t.op, "read") && tex.is_image) {
      uint64_t extra;
      if (!tex_flag(c, in, arg, &extra))
         return false;
      nir_def *res = nir_image_load(&c->b, 4, dest_bits, nir_imm_int(&c->b, tex.binding),
                                    nir_pad_vector(&c->b, nir_u2u32(&c->b, coord), 4),
                                    nir_imm_int(&c->b, t.is_ms ? extra : 0),
                                    nir_imm_int(&c->b, t.is_ms ? 0 : extra),
                                    .image_dim = t.dim, .image_array = t.is_array,
                                    .dest_type = dest_type);
      set_tex_result(c, in, res);
      return true;
   }

   nir_def *compare = NULL;
   if (t.compare) {
      if (in->num_operands <= arg)
         return air_error(c, "intrinsic: air.%s without the value its signature compares "
                             "against", n->part[0]);
      if (!(compare = air_get_ssa(c, in->operands[arg++])))
         return false;
      if (compare->num_components != 1)
         return air_error(c, "intrinsic: air.%s compares against %u components, and a "
                             "depth comparison takes one", n->part[0],
                          compare->num_components);

      if (compare->bit_size != coord->bit_size)
         compare = nir_f2fN(&c->b, compare, coord->bit_size);
   }

   nir_tex_src srcs[7];
   unsigned nsrc = 0;
   srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_coord,
                                 .src = nir_src_for_ssa(coord) };
   if (compare)
      srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_comparator,
                                    .src = nir_src_for_ssa(compare) };

   nir_texop op;
   if (!strcmp(t.op, "sample")) {
      uint64_t has_offset = 0, is_level = 0;
      nir_def *offset = NULL, *ddx = NULL, *ddy = NULL, *min_lod = NULL, *level = NULL;

      if (t.grad) {
         ddx = air_get_ssa(c, in->operands[arg++]);
         ddy = air_get_ssa(c, in->operands[arg++]);
         min_lod = air_get_ssa(c, in->operands[arg++]);
         if (!ddx || !ddy || !min_lod)
            return false;
         if (!t.no_offset) {
            if (!tex_flag(c, in, arg, &has_offset))
               return false;
            arg++;
            if (!(offset = air_get_ssa(c, in->operands[arg++])))
               return false;
         }
      } else {
         if (!t.no_offset) {
            if (!tex_flag(c, in, arg, &has_offset))
               return false;
            arg++;
            if (!(offset = air_get_ssa(c, in->operands[arg++])))
               return false;
         }
         if (!tex_flag(c, in, arg, &is_level))
            return false;
         arg++;
         level = air_get_ssa(c, in->operands[arg++]);
         min_lod = air_get_ssa(c, in->operands[arg++]);
         if (!level || !min_lod)
            return false;
      }

      if (offset && has_offset && !all_zero(offset))
         srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_offset,
                                       .src = nir_src_for_ssa(nir_u2u32(&c->b, offset)) };

      if (t.grad) {
         op = nir_texop_txd;
         srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_ddx,
                                       .src = nir_src_for_ssa(ddx) };
         srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_ddy,
                                       .src = nir_src_for_ssa(ddy) };
      } else {
         bool level_is_zero = nir_src_is_const(nir_src_for_ssa(level)) &&
                              nir_src_as_float(nir_src_for_ssa(level)) == 0.0;
         if (is_level) {
            op = nir_texop_txl;
            srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_lod,
                                          .src = nir_src_for_ssa(level) };
         } else if (!level_is_zero) {
            op = nir_texop_txb;
            srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_bias,
                                          .src = nir_src_for_ssa(level) };
         } else {
            op = nir_texop_tex;
         }
      }

      if (!(nir_src_is_const(nir_src_for_ssa(min_lod)) &&
            nir_src_as_float(nir_src_for_ssa(min_lod)) == 0.0))
         srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_min_lod,
                                       .src = nir_src_for_ssa(min_lod) };
   } else if (!strcmp(t.op, "gather")) {
      uint64_t has_offset = 0;
      nir_def *offset = NULL;
      if (!t.no_offset) {
         if (!tex_flag(c, in, arg, &has_offset))
            return false;
         arg++;
         if (!(offset = air_get_ssa(c, in->operands[arg++])))
            return false;
      }
      if (offset && has_offset && !all_zero(offset))
         srcs[nsrc++] = (nir_tex_src){ .src_type = nir_tex_src_offset,
                                       .src = nir_src_for_ssa(nir_u2u32(&c->b, offset)) };
      op = nir_texop_tg4;
   } else {
      nir_def *which = air_get_ssa(c, in->operands[arg++]);
      if (!which)
         return false;
      which = nir_u2u32(&c->b, which);
      op = t.is_ms ? nir_texop_txf_ms : nir_texop_txf;
      srcs[nsrc++] = (nir_tex_src){
         .src_type = t.is_ms ? nir_tex_src_ms_index : nir_tex_src_lod,
         .src = nir_src_for_ssa(which),
      };
   }

   nir_tex_instr *tex_instr = nir_tex_instr_create(c->nir, nsrc);
   tex_instr->op = op;
   tex_instr->sampler_dim = t.dim;
   tex_instr->is_array = t.is_array;

   tex_instr->is_shadow = t.compare;
   tex_instr->is_new_style_shadow = t.compare;
   tex_instr->dest_type = dest_type;
   tex_instr->coord_components = ncoord;
   tex_instr->texture_index = tex.binding;
   tex_instr->sampler_index = have_sampler ? samp.binding : 0;
   if (tex.binding < 16 && c->info) {
      int8_t *ts = c->info->tex_sampler;
      int8_t want = have_sampler && samp.binding < 100 ? (int8_t)samp.binding : 0;
      if (ts[tex.binding] == 0 && !c->info->tex_sampler_init[tex.binding]) { ts[tex.binding] = want; c->info->tex_sampler_init[tex.binding] = true; }
      else if (ts[tex.binding] != want) ts[tex.binding] = -2;
   }
   if (op == nir_texop_tg4) {
      uint64_t component;
      if (!tex_flag(c, in, arg, &component))
         return false;
      tex_instr->component = component;
   }
   for (unsigned i = 0; i < nsrc; i++)
      tex_instr->src[i] = srcs[i];

   const struct air_type *value_type = in->base.type;
   if (value_type->kind == AIR_TYPE_STRUCT && value_type->num_members)
      value_type = value_type->members[0];

   unsigned nir_comps = nir_tex_instr_dest_size(tex_instr);
   nir_def_init(&tex_instr->instr, &tex_instr->def, nir_comps, dest_bits);
   nir_builder_instr_insert(&c->b, &tex_instr->instr);

   nir_def *res = &tex_instr->def;
   unsigned want = air_nir_components(value_type);
   if (want < nir_comps)
      res = nir_trim_vector(&c->b, res, want);
   else if (want > nir_comps)
      return air_error(c, "intrinsic: air.%s gives %u components, the shader wants %u",
                       n->part[0], nir_comps, want);
   set_tex_result(c, in, res);
   return true;
}

static bool
imageblock_op(struct air_ctx *c, const struct air_inst *in, const struct air_name *n)
{
   bool store = !strcmp(n->part[0], "store");
   unsigned first = store ? 2 : 1;
   if (!c->has_imageblock)
      return air_error(c, "intrinsic: air.%s.implicit_imageblock in a function without an imageblock argument", n->part[0]);
   uint64_t member;
   if (!air_const_uint(in->operands[first], &member) || member >= c->info->num_imageblock)
      return air_error(c, "intrinsic: air.%s.implicit_imageblock on member that is not a declared one", n->part[0]);
   struct air_imageblock_member *m = &c->info->imageblock[member];
   if (m->image_index == ~0u) {
      unsigned next = 0;
      for (unsigned i = 0; i < c->info->num_resources; i++)
         if (c->info->resources[i].kind == AIR_RESOURCE_TEXTURE || c->info->resources[i].kind == AIR_RESOURCE_IMAGE)
            next = MAX2(next, c->info->resources[i].index + 1);
      m->image_index = next;
      struct air_resource *r = air_add_imageblock_resource(c, next, m->render_target);
      if (!r)
         return false;
   }
   nir_def *pos = air_get_ssa(c, in->operands[first + 1]);
   if (!pos)
      return false;
   pos = nir_u2u32(&c->b, pos);
   unsigned tx = c->options && c->options->tile_size[0] ? c->options->tile_size[0] : 0;
   unsigned ty = c->options && c->options->tile_size[1] ? c->options->tile_size[1] : 0;
   nir_def *wg = nir_load_workgroup_id(&c->b);
   nir_def *tsz = tx ? nir_imm_ivec2(&c->b, tx, ty) : nir_trim_vector(&c->b, nir_load_workgroup_size(&c->b), 2);
   nir_def *origin = nir_imul(&c->b, nir_trim_vector(&c->b, nir_u2u32(&c->b, wg), 2), tsz);
   nir_def *coord = nir_pad_vector(&c->b, nir_iadd(&c->b, nir_trim_vector(&c->b, pos, 2), origin), 4);
   unsigned bits = m->bits;
   nir_alu_type ty_f = nir_type_float | bits;
   if (store) {
      nir_def *value = air_get_ssa(c, in->operands[1]);
      if (!value)
         return false;
      nir_image_store(&c->b, nir_imm_int(&c->b, m->image_index), coord, nir_imm_int(&c->b, 0),
                      nir_pad_vector(&c->b, value, 4), nir_imm_int(&c->b, 0),
                      .image_dim = GLSL_SAMPLER_DIM_2D, .image_array = false, .src_type = ty_f);
      return true;
   }
   nir_def *res = nir_image_load(&c->b, 4, bits, nir_imm_int(&c->b, m->image_index), coord, nir_imm_int(&c->b, 0),
                                 nir_imm_int(&c->b, 0), .image_dim = GLSL_SAMPLER_DIM_2D, .image_array = false, .dest_type = ty_f);
   air_set(c, &in->base, air_val_ssa(c, res));
   return true;
}

bool
air_translate_call(struct air_ctx *c, const struct air_inst *in, const char *name)
{
   if (!strncmp(name, "llvm.", 5))
      return llvm_op(c, in, name);

   if (strncmp(name, "air.", 4))
      return air_call_in_module(c, in, name);

   if (!strncmp(name, "air.get_null_texture", 20)) {
      struct air_ptr np = { .class = AIR_PTR_NONE };
      air_set(c, &in->base, air_val_ptr(c, np));
      return true;
   }
   if (!strncmp(name, "air.is_null_texture", 19)) {
      struct air_val *t = air_get(c, in->operands[1]);
      if (!t || t->kind != AIR_VAL_PTR)
         return air_error(c, "intrinsic: air.is_null_texture of something that is not a resolved texture");
      air_set(c, &in->base, air_val_ssa(c, nir_imm_bool(&c->b, t->ptr.class == AIR_PTR_NONE)));
      return true;
   }

   struct air_name n;
   if (!split_name(name, &n))
      return air_error(c, "intrinsic: %s (a name this cannot take apart)", name);

   if (!strcmp(n.part[0], "is_function_constant_defined"))
      return fc_defined_op(c, in);
   if (n.num >= 2 && !strcmp(n.part[0], "wg") && !strcmp(n.part[1], "barrier"))
      return barrier_op(c, in, SCOPE_WORKGROUP);
   if (n.num >= 2 && !strcmp(n.part[0], "simdgroup") && !strcmp(n.part[1], "barrier"))
      return barrier_op(c, in, SCOPE_SUBGROUP);
   if (!strcmp(n.part[0], "atomic"))
      return atomic_op(c, in, &n);
   if (!strcmp(n.part[0], "discard_fragment"))
      return discard_op(c, in);
   if (n.num >= 2 && (!strcmp(n.part[0], "load") || !strcmp(n.part[0], "store")) && !strcmp(n.part[1], "implicit_imageblock"))
      return imageblock_op(c, in, &n);

   if (!strcmp(n.part[0], "sincos") || !strcmp(n.part[0], "fast_sincos")) {
      if (in->num_operands != 3)
         return air_error(c, "intrinsic: %s with %u arguments", name, in->num_operands - 1);
      nir_def *x = air_get_ssa(c, in->operands[1]);
      struct air_val *pv = air_get(c, in->operands[2]);
      if (!x || !pv)
         return false;
      if (pv->kind != AIR_VAL_PTR)
         return air_error(c, "intrinsic: %s whose second argument is not a pointer this can store through", name);
      if (!air_store_ptr(c, pv->ptr, nir_fcos(&c->b, x), 0))
         return false;
      air_set(c, &in->base, air_val_ssa(c, nir_fsin(&c->b, x)));
      return true;
   }

   if (!strcmp(n.part[0], "simdgroup_matrix_8x8_multiply_accumulate"))
      return simdgroup_matrix_op(c, in);

   bool handled = false;

   if (!simd_op(c, in, &n, &handled))
      return false;
   if (handled)
      return true;

   if (!math_op(c, in, &n, &handled))
      return false;
   if (handled)
      return true;

   const char *op = n.part[0];
   if (strstr(op, "texture") || strstr(op, "_depth_") || !strncmp(op, "sample", 6) ||
       !strncmp(op, "gather", 6) || !strncmp(op, "read_", 5) || !strncmp(op, "write_", 6) ||
       strstr(op, "_lod_"))
      return texture_op(c, in, &n);

   return air_error(c, "intrinsic: %s", name);
}
