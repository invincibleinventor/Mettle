/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef AIR_PRIVATE_H
#define AIR_PRIVATE_H

#include "air_module.h"
#include "nir_air.h"

#include "nir.h"
#include "nir_builder.h"

enum air_ptr_class {
   AIR_PTR_NONE,
   AIR_PTR_UBO,
   AIR_PTR_SSBO,
   AIR_PTR_GLOBAL,
   AIR_PTR_SHARED,
   AIR_PTR_SCRATCH,
   AIR_PTR_CONSTANT_DATA,
   AIR_PTR_FUNCTION_CONSTANT,
   AIR_PTR_TEXTURE,
   AIR_PTR_SAMPLER,

   AIR_PTR_ARGBUF,
};

struct air_ptr {
   enum air_ptr_class class;
   unsigned binding;
   bool is_image;
   nir_def *offset;
   const struct air_type *pointee;
};

enum air_val_kind {
   AIR_VAL_NONE,
   AIR_VAL_SSA,
   AIR_VAL_AGG,
   AIR_VAL_PTR,

   AIR_VAL_PTR_SELECT,

   AIR_VAL_FUNC,
   AIR_VAL_FTABLE,
   AIR_VAL_FTABLE_ELEM,
   AIR_VAL_FUNC_SELECT,
};

struct air_ftable {
   unsigned n;
   const struct air_value *entries[64];
};

struct air_val {
   enum air_val_kind kind;
   nir_def *def;
   struct air_ptr ptr;
   unsigned num_elems;
   struct air_val **elems;
   const struct air_value *fnv;
   struct air_ftable *table;
};

struct air_argbuf_member {
   uint64_t offset;
   enum air_resource_kind kind;
   unsigned metal_id;
   unsigned index;

   unsigned addrspace;
   bool read, write;
   const char *name, *type_name;
   const struct air_md *node;
};

struct air_argbuf {
   unsigned metal_index;
   unsigned size;
   unsigned param;
   const char *name, *type_name;
   unsigned num_members;
   struct air_argbuf_member *members;
};

struct air_ctx {
   void *mem_ctx;
   const struct air_module *m;
   const struct air_function *fn;
   nir_shader *nir;
   nir_builder b;

   const struct air_to_nir_options *options;
   struct air_shader_info *info;

   struct hash_table *values;

   struct hash_table *blocks;

   struct hash_table *phi_cursors;

   struct hash_table *phi_regs;

   struct hash_table *sc_memo;
   bool has_imageblock;
   struct hash_table *sc_known;
   bool sc_known_ok;
   unsigned pk_used[2];

   nir_cursor const_cursor;

   bool in_const;

   struct hash_table *fns;
   nir_deref_instr *ret_deref;

   nir_deref_instr **ret_fields;
   unsigned num_ret_fields;

   struct air_global_plan {
      enum air_ptr_class class;
      unsigned binding;
      unsigned offset;
      bool has_offset;
      bool skip;
   } *global_plan;

   unsigned num_params;
   struct air_val **params;

   unsigned num_argbufs;
   struct air_argbuf *argbufs;

   unsigned num_outputs;
   struct {
      unsigned location;
      unsigned index;
      nir_variable *var;
   } *outputs;

   unsigned scratch_size;
   unsigned shared_size;
   nir_load_const_instr *threadgroup_base;

   struct hash_table *globals;

   char error[256];
};

bool air_error(struct air_ctx *c, const char *fmt, ...) PRINTFLIKE(2, 3);

struct air_val *air_val_ssa(struct air_ctx *c, nir_def *def);
struct air_val *air_val_ptr(struct air_ctx *c, struct air_ptr ptr);
struct air_val *air_get(struct air_ctx *c, const struct air_value *v);
void air_set(struct air_ctx *c, const struct air_value *v, struct air_val *val);

nir_def *air_get_ssa(struct air_ctx *c, const struct air_value *v);

unsigned air_nir_bit_size(struct air_ctx *c, const struct air_type *t);
bool air_type_is_bfloat(const struct air_type *t);
nir_def *air_bfloat_to_f32(struct air_ctx *c, nir_def *x);
nir_def *air_f32_to_bfloat(struct air_ctx *c, nir_def *x);
unsigned air_nir_components(const struct air_type *t);

void air_note(struct air_ctx *c, const char *fmt, ...) PRINTFLIKE(2, 3);

nir_def *air_load_ptr(struct air_ctx *c, struct air_ptr ptr, const struct air_type *type,
                      unsigned align);
bool air_store_ptr(struct air_ctx *c, struct air_ptr ptr, nir_def *value, unsigned align);
struct air_resource *air_add_imageblock_resource(struct air_ctx *c, unsigned index, unsigned render_target);
struct air_ptr air_ptr_add(struct air_ctx *c, struct air_ptr ptr, nir_def *bytes);

bool air_translate_call(struct air_ctx *c, const struct air_inst *in, const char *name);

bool air_call_in_module(struct air_ctx *c, const struct air_inst *in, const char *name);

#endif
