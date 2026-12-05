/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include "passes.h"

#include "nir_builder.h"
#include "util/set.h"

struct leaf {
   bool found;
   unsigned bit_size;
   uint64_t bits;
};

static bool
single_constant(nir_def *def, struct set *seen, struct leaf *leaf)
{
   nir_instr *instr = nir_def_instr(def);

   if (instr->type == nir_instr_type_undef)
      return true;

   if (instr->type == nir_instr_type_load_const) {
      if (def->num_components != 1)
         return false;
      uint64_t bits = nir_const_value_as_uint(nir_instr_as_load_const(instr)->value[0],
                                              def->bit_size);
      if (leaf->found)
         return leaf->bits == bits;
      leaf->found = true;
      leaf->bit_size = def->bit_size;
      leaf->bits = bits;
      return true;
   }

   if (instr->type != nir_instr_type_phi)
      return false;
   if (_mesa_set_search(seen, instr))
      return true;
   _mesa_set_add(seen, instr);

   nir_foreach_phi_src(src, nir_instr_as_phi(instr)) {
      if (!single_constant(src->src.ssa, seen, leaf))
         return false;
   }
   return true;
}

static bool
fold_impl(nir_function_impl *impl)
{
   bool progress = false;
   struct set *seen = _mesa_pointer_set_create(NULL);
   nir_builder b = nir_builder_at(nir_before_impl(impl));

   nir_foreach_block(block, impl) {
      nir_foreach_phi_safe(phi, block) {
         if (phi->def.num_components != 1 || nir_def_is_unused(&phi->def))
            continue;

         struct leaf leaf = {0};
         _mesa_set_clear(seen, NULL);
         if (!single_constant(&phi->def, seen, &leaf) || !leaf.found)
            continue;

         nir_def *value = nir_imm_intN_t(&b, leaf.bits, leaf.bit_size);
         nir_def_rewrite_uses(&phi->def, value);
         progress = true;
      }
   }

   _mesa_set_destroy(seen, NULL);
   return nir_progress(progress, impl, nir_metadata_control_flow);
}

bool
mettle_fold_phi_cycles(nir_shader *nir)
{
   bool progress = false;
   nir_foreach_function_impl(impl, nir)
      progress |= fold_impl(impl);
   return progress;
}
