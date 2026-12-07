/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_MSL_H
#define METTLE_MSL_H

#include <stdbool.h>
#include <stddef.h>

#include "util/mesa-blake3.h"

struct msl_function {
   const char *name;
   const void *bitcode;
   size_t size;
};

bool msl_compile(void *mem_ctx, const char *source, bool fast_math,
                 struct msl_function **functions, unsigned *count,
                 const char **error);

void msl_compiler_id(blake3_hash id);

#endif
