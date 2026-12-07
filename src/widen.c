/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include "passes.h"

#include "nir_builder.h"

static bool
widen_accumulator(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_cmat_muladd_agx || intr->def.bit_size != 16)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *acc = nir_f2f32(b, intr->src[2].ssa);
   nir_def *r = nir_cmat_muladd_agx(b, intr->src[0].ssa, intr->src[1].ssa, acc,
                                    .src_type = nir_intrinsic_src_type(intr),
                                    .src_type2 = nir_intrinsic_src_type2(intr),
                                    .saturate = nir_intrinsic_saturate(intr));
   nir_def_replace(&intr->def, nir_f2f16(b, r));
   return true;
}

bool
mettle_widen_matrix_accumulators(nir_shader *nir)
{
   return nir_shader_intrinsics_pass(nir, widen_accumulator, nir_metadata_control_flow, NULL);
}

static bool
widen_shift(nir_builder *b, nir_alu_instr *alu, void *data)
{
   if (alu->op != nir_op_ishl || alu->def.bit_size >= 32)
      return false;

   b->cursor = nir_before_instr(&alu->instr);
   unsigned bits = alu->def.bit_size;
   nir_def *x = nir_u2u32(b, nir_ssa_for_alu_src(b, alu, 0));
   nir_def *n = nir_iand_imm(b, nir_u2u32(b, nir_ssa_for_alu_src(b, alu, 1)), bits - 1);
   nir_def_replace(&alu->def, nir_u2uN(b, nir_ishl(b, x, n), bits));
   return true;
}

bool
mettle_widen_small_shifts(nir_shader *nir)
{
   return nir_shader_alu_pass(nir, widen_shift, nir_metadata_control_flow, NULL);
}
