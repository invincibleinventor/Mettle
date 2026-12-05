/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include "nir.h"
#include "nir_builder.h"

#include "passes.h"

#define MAX_WORDS 512

static bool
is_scratch(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_load_scratch ||
          intr->intrinsic == nir_intrinsic_store_scratch;
}

static nir_src *
offset_src(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_load_scratch ? &intr->src[0]
                                                        : &intr->src[1];
}

static unsigned
value_bits(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_load_scratch
             ? intr->def.bit_size
             : nir_src_bit_size(intr->src[0]);
}

static unsigned
value_components(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_load_scratch
             ? intr->def.num_components
             : nir_src_num_components(intr->src[0]);
}

static bool
promotable(nir_function_impl *impl, unsigned words)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (!is_scratch(intr))
            continue;

         if (!nir_src_is_const(*offset_src(intr)))
            return false;

         uint64_t offset = nir_src_as_uint(*offset_src(intr));
         unsigned bits = value_bits(intr);
         unsigned bytes = bits / 8;
         uint64_t end = offset + (uint64_t)bytes * value_components(intr);

         if (bits == 1 || offset % MIN2(bytes, 4) || end > (uint64_t)words * 4)
            return false;
      }
   }
   return true;
}

static nir_def *
read_element(nir_builder *b, nir_def **regs, unsigned offset, unsigned bits)
{
   nir_def *word = nir_load_reg(b, regs[offset / 4]);

   switch (bits) {
   case 64:
      return nir_pack_64_2x32_split(b, word,
                                    nir_load_reg(b, regs[offset / 4 + 1]));
   case 32:
      return word;
   default:
      return nir_u2uN(b, nir_ushr_imm(b, word, (offset % 4) * 8), bits);
   }
}

static void
write_element(nir_builder *b, nir_def **regs, unsigned offset, nir_def *value)
{
   nir_def *reg = regs[offset / 4];

   switch (value->bit_size) {
   case 64:
      nir_store_reg(b, nir_unpack_64_2x32_split_x(b, value), reg);
      nir_store_reg(b, nir_unpack_64_2x32_split_y(b, value), regs[offset / 4 + 1]);
      return;
   case 32:
      nir_store_reg(b, value, reg);
      return;
   default: {
      unsigned shift = (offset % 4) * 8;
      uint32_t mask = BITFIELD_MASK(value->bit_size) << shift;
      nir_def *kept = nir_iand_imm(b, nir_load_reg(b, reg), ~mask);
      nir_def *placed = nir_ishl_imm(b, nir_u2u32(b, value), shift);
      nir_store_reg(b, nir_ior(b, kept, placed), reg);
      return;
   }
   }
}

static void
rewrite(nir_builder *b, nir_intrinsic_instr *intr, nir_def **regs)
{
   unsigned offset = nir_src_as_uint(*offset_src(intr));
   unsigned bits = value_bits(intr);
   unsigned count = value_components(intr);

   b->cursor = nir_before_instr(&intr->instr);

   if (intr->intrinsic == nir_intrinsic_load_scratch) {
      nir_def *comps[NIR_MAX_VEC_COMPONENTS];
      for (unsigned i = 0; i < count; i++)
         comps[i] = read_element(b, regs, offset + i * bits / 8, bits);
      nir_def_replace(&intr->def, nir_vec(b, comps, count));
      return;
   }

   unsigned mask = nir_intrinsic_write_mask(intr);
   for (unsigned i = 0; i < count; i++) {
      if (mask & BITFIELD_BIT(i))
         write_element(b, regs, offset + i * bits / 8,
                       nir_channel(b, intr->src[0].ssa, i));
   }
   nir_instr_remove(&intr->instr);
}

static bool
outside_loop(nir_block *pred, nir_block *header)
{
   return pred->index < header->index;
}

static bool
count_flag_phi(nir_builder *b, nir_phi_instr *phi, nir_block *header)
{
   if (phi->def.bit_size != 1 || phi->def.num_components != 1 ||
       exec_list_length(&phi->srcs) != 2)
      return false;

   nir_phi_src *entry = NULL, *back = NULL;
   nir_foreach_phi_src(src, phi) {
      if (!nir_src_is_const(src->src))
         return false;
      if (outside_loop(src->pred, header))
         entry = src;
      else
         back = src;
   }
   if (!entry || !back)
      return false;

   bool first = nir_src_as_bool(entry->src);
   if (first == nir_src_as_bool(back->src))
      return false;

   b->cursor = nir_after_block_before_jump(entry->pred);
   nir_def *zero = nir_imm_int(b, 0);

   nir_phi_instr *count = nir_phi_instr_create(b->shader);
   nir_def_init(&count->instr, &count->def, 1, 32);
   nir_phi_instr_add_src(count, entry->pred, zero);

   b->cursor = nir_after_block_before_jump(back->pred);
   nir_def *next = nir_iadd_imm(b, &count->def, 1);
   nir_phi_instr_add_src(count, back->pred, next);

   nir_instr_insert_before(&phi->instr, &count->instr);

   b->cursor = nir_after_phis(header);
   nir_def *flag = first ? nir_ieq_imm(b, &count->def, 0)
                         : nir_ine_imm(b, &count->def, 0);
   nir_def_replace(&phi->def, flag);
   return true;
}

bool
mettle_count_loops(nir_shader *nir)
{
   bool progress = false;

   nir_foreach_function_impl(impl, nir) {
      nir_metadata_require(impl, nir_metadata_block_index);
      nir_builder b = nir_builder_create(impl);
      bool changed = false;

      nir_foreach_block(block, impl) {
         nir_cf_node *parent = block->cf_node.parent;
         if (!parent || parent->type != nir_cf_node_loop ||
             nir_loop_first_block(nir_cf_node_as_loop(parent)) != block)
            continue;

         nir_foreach_phi_safe(phi, block)
            changed |= count_flag_phi(&b, phi, block);
      }

      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

bool
mettle_promote_scratch(nir_shader *nir)
{
   unsigned words = DIV_ROUND_UP(nir->scratch_size, 4);
   if (!words || words > MAX_WORDS)
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   if (!impl || !promotable(impl, words))
      return false;

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def **regs = ralloc_array(nir, nir_def *, words);
   nir_def *zero = nir_imm_int(&b, 0);
   for (unsigned i = 0; i < words; i++) {
      regs[i] = nir_decl_reg(&b, 1, 32, 0);
      nir_store_reg(&b, zero, regs[i]);
   }

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (is_scratch(intr))
            rewrite(&b, intr, regs);
      }
   }

   ralloc_free(regs);
   nir_progress(true, impl, nir_metadata_control_flow);
   nir_lower_reg_intrinsics_to_ssa(nir);
   nir->scratch_size = 0;
   return true;
}
