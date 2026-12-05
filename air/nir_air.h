/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef NIR_AIR_H
#define NIR_AIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler/shader_enums.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nir_shader nir_shader;
typedef struct nir_shader_compiler_options nir_shader_compiler_options;

struct air_metallib_function {
   const char *name;
   int type;
   const void *bitcode;
   size_t bitcode_size;
};

struct air_metallib {
   unsigned version_major, version_minor;
   unsigned num_functions;
   struct air_metallib_function *functions;
};

bool air_metallib_parse(void *mem_ctx, const void *data, size_t size,
                        struct air_metallib *lib, const char **error);
const char *air_metallib_type_name(int type);

enum air_resource_kind {
   AIR_RESOURCE_CONSTANT_BUFFER,
   AIR_RESOURCE_DEVICE_BUFFER,
   AIR_RESOURCE_THREADGROUP_BUFFER,
   AIR_RESOURCE_TEXTURE,
   AIR_RESOURCE_IMAGE,
   AIR_RESOURCE_SAMPLER,
};

enum air_sampler_address {
   AIR_SAMPLER_CLAMP_TO_ZERO = 0,
   AIR_SAMPLER_CLAMP_TO_EDGE = 1,
   AIR_SAMPLER_REPEAT = 2,
   AIR_SAMPLER_MIRRORED_REPEAT = 3,
   AIR_SAMPLER_CLAMP_TO_BORDER = 4,
};

enum air_sampler_filter {
   AIR_SAMPLER_NEAREST = 0,
   AIR_SAMPLER_LINEAR = 1,
   AIR_SAMPLER_BICUBIC = 2,
};

enum air_sampler_mip_filter {
   AIR_SAMPLER_MIP_NONE = 0,
   AIR_SAMPLER_MIP_NEAREST = 1,
   AIR_SAMPLER_MIP_LINEAR = 2,
};

struct air_sampler_state {
   enum air_sampler_address address[3];
   enum air_sampler_filter mag_filter, min_filter;
   enum air_sampler_mip_filter mip_filter;
   bool pixel_coord;
   unsigned compare_func;
   unsigned max_anisotropy;
   uint16_t lod_min, lod_max;
   unsigned border_color;
   unsigned reduction;
};

struct air_resource {
   enum air_resource_kind kind;
   unsigned index;
   unsigned size;
   bool read, write;
   unsigned param;
   const char *name;
   const char *type_name;

   bool inline_sampler;
   uint64_t sampler_state;
   struct air_sampler_state sampler;

   int raster_order_group;

   unsigned argbuf_set;
   unsigned argbuf_id;
};

struct air_varying {
   const char *name;
   unsigned slot;
   unsigned component;
   unsigned components;
   bool flat, centroid, sample, no_perspective;
};

enum air_attribute_base_type {
   AIR_ATTRIB_FLOAT,
   AIR_ATTRIB_INT,
   AIR_ATTRIB_UINT,
};

struct air_vertex_attribute {
   unsigned index;
   unsigned location;
   unsigned components;

   unsigned driver_location;

   unsigned bit_size;
   enum air_attribute_base_type base_type;

   const char *name;
   const char *type_name;

   bool used;

   const char *function_constant;
};

#define AIR_GRID_SIZE_BUFFER 31

struct air_shader_info {
   mesa_shader_stage stage;
   const char *entry_point;
   unsigned num_resources;
   struct air_resource *resources;
   unsigned num_varyings;
   struct air_varying *varyings;

   unsigned num_vertex_attributes;
   struct air_vertex_attribute *vertex_attributes;

   unsigned vertex_attributes_read;

   unsigned num_render_targets;

   unsigned fbfetch_targets;

   unsigned cb_delta_mask;
   unsigned cb_delta_ubo;

   unsigned raster_order_groups;

   unsigned num_notes;

   int8_t tex_sampler[16];
   bool tex_sampler_init[16];
   const char **notes;

   unsigned threadgroup_bytes;

   unsigned num_imageblock;
   struct air_imageblock_member {
      unsigned render_target;
      unsigned bits;
      unsigned image_index;
   } imageblock[8];
};

struct air_sampler_state air_decode_sampler_state(uint64_t word);

struct air_constant_value {
   unsigned index;
   uint64_t bits;
};

struct air_to_nir_options {
   const struct air_constant_value *constants;
   unsigned num_constants;

   bool library_wrapper;

   unsigned tile_size[2];
};

nir_shader *air_to_nir(void *mem_ctx, const void *bitcode, size_t size,
                       const char *entry_point,
                       const struct air_to_nir_options *options,
                       const nir_shader_compiler_options *nir_options,
                       struct air_shader_info *info, const char **error);

unsigned air_module_function_constants(void *mem_ctx, const void *bitcode, size_t size,
                                       struct air_constant_value **out);

int air_module_stage(void *mem_ctx, const void *bitcode, size_t size, const char **calls,
                     const char **error);

#ifdef __cplusplus
}
#endif

#endif
