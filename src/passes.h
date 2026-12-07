/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_PASSES_H
#define METTLE_PASSES_H

#include "nir.h"

bool mettle_count_loops(nir_shader *nir);
bool mettle_promote_scratch(nir_shader *nir);
bool mettle_fold_phi_cycles(nir_shader *nir);
bool mettle_widen_matrix_accumulators(nir_shader *nir);
bool mettle_widen_small_shifts(nir_shader *nir);

#endif
