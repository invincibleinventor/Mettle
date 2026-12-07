/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

#include "asahi/agx_state.h"
#include "asahi/drm/asahi_drm_public.h"
#include "compiler/glsl_types.h"
#include "nir.h"
#include "nir_air.h"
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/blob.h"
#include "util/disk_cache.h"
#include "util/driconf.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/ralloc.h"
#include "util/simple_mtx.h"
#include "util/u_inlines.h"
#include "util/u_upload_mgr.h"
#include "util/xmlconfig.h"

#include "mettle.h"
#include "msl.h"
#include "passes.h"

#define METTLE_ERROR_SIZE 512
#define METTLE_MAX_THREADS 1024
#define METTLE_MAX_BYTES 4096
#define METTLE_MAX_THREADGROUP_MEMORY 32768

struct mettle_device {
   struct pipe_screen *screen;
   struct pipe_context *pipe;
   const nir_shader_compiler_options *nir_options;
   bool wide_matrix_accumulators;
   bool wide_shifts;
   struct disk_cache *msl_cache;
   driOptionCache option_info;
   driOptionCache option_cache;
   simple_mtx_t lock;
};

struct mettle_buffer {
   struct mettle_device *dev;
   struct pipe_resource *res;
   struct pipe_transfer *transfer;
   void *map;
   size_t length;
};

struct mettle_library {
   struct mettle_device *dev;
   void *mem_ctx;
   struct air_metallib lib;
};

struct mettle_pipeline {
   struct mettle_device *dev;
   void *mem_ctx;
   struct air_shader_info info;
   void *cso;
   unsigned max_threads;
   unsigned simd_width;
   bool uses_threadgroup_buffer;
   uint32_t used_buffers;
};

struct mettle_binding {
   struct pipe_resource *res;
   void *map;
   size_t offset;
   size_t length;
};

struct mettle_commands {
   struct mettle_device *dev;
   struct mettle_pipeline *pipeline;
   struct mettle_binding buffers[METTLE_MAX_BUFFERS];
   unsigned threadgroup_length;
   struct pipe_fence_handle *fence;
};

static _Thread_local char last_error[METTLE_ERROR_SIZE];

static bool
fail(struct mettle_device *dev, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   (void)dev;
   vsnprintf(last_error, METTLE_ERROR_SIZE, fmt, ap);
   va_end(ap);
   return false;
}

static int
open_render_node(void)
{
   for (int minor = 128; minor < 192; minor++) {
      char path[32];
      snprintf(path, sizeof(path), "/dev/dri/renderD%d", minor);

      int fd = open(path, O_RDWR | O_CLOEXEC);
      if (fd < 0)
         continue;

      drmVersionPtr version = drmGetVersion(fd);
      bool apple = version && (!strcmp(version->name, "asahi") ||
                               !strcmp(version->name, "aurora"));
      drmFreeVersion(version);

      if (apple)
         return fd;

      close(fd);
   }

   return -1;
}

struct mettle_device *
mettle_device_create(void)
{
   static const driOptionDescription options[] = {
#include "asahi/driinfo_asahi.h"
   };

   int fd = open_render_node();
   if (fd < 0) {
      fail(NULL, "no Apple GPU render node");
      return NULL;
   }

   struct mettle_device *dev = calloc(1, sizeof(*dev));
   if (!dev) {
      close(fd);
      fail(NULL, "out of memory");
      return NULL;
   }

   glsl_type_singleton_init_or_ref();

   driParseOptionInfo(&dev->option_info, options, ARRAY_SIZE(options));
   struct pipe_screen_config config = {
      .options = &dev->option_cache,
      .options_info = &dev->option_info,
   };

   dev->screen = asahi_drm_screen_create(fd, &config);
   close(fd);

   if (!dev->screen) {
      fail(NULL, "the Asahi driver did not create a screen");
      goto err;
   }

   simple_mtx_init(&dev->lock, mtx_plain);
   dev->pipe = dev->screen->context_create(dev->screen, NULL, 0);
   if (!dev->pipe) {
      fail(NULL, "the Asahi driver did not create a context");
      goto err;
   }

   dev->nir_options = dev->screen->nir_options[MESA_SHADER_COMPUTE];
   enum agx_isa_encoding encoding = agx_chip_isa_encoding(agx_device(dev->screen)->chip);
   dev->wide_matrix_accumulators =
      encoding == AGX_ISA_ENCODING_AGX3C || encoding == AGX_ISA_ENCODING_AGX3D;
   dev->wide_shifts = encoding != AGX_ISA_ENCODING_AGX2;

   blake3_hash id;
   char hex[BLAKE3_HEX_LEN];
   msl_compiler_id(id);
   _mesa_blake3_format(hex, id);
   dev->msl_cache = disk_cache_create("mettle_msl", hex, 0);
   return dev;

err:
   mettle_device_destroy(dev);
   return NULL;
}

void
mettle_device_destroy(struct mettle_device *dev)
{
   if (!dev)
      return;

   disk_cache_destroy(dev->msl_cache);
   if (dev->pipe)
      dev->pipe->destroy(dev->pipe);
   if (dev->screen)
      dev->screen->destroy(dev->screen);

   driDestroyOptionCache(&dev->option_cache);
   driDestroyOptionInfo(&dev->option_info);
   glsl_type_singleton_decref();
   free(dev);
}

const char *
mettle_device_name(struct mettle_device *dev)
{
   return dev->screen->get_name(dev->screen);
}

const char *
mettle_error(struct mettle_device *dev)
{
   (void)dev;
   return last_error;
}

struct mettle_buffer *
mettle_buffer_create(struct mettle_device *dev, size_t length)
{
   if (!length || length > UINT32_MAX) {
      fail(dev, "buffer length %zu is out of range", length);
      return NULL;
   }

   struct mettle_buffer *buf = calloc(1, sizeof(*buf));
   if (!buf) {
      fail(dev, "out of memory");
      return NULL;
   }

   struct pipe_resource templ = {
      .target = PIPE_BUFFER,
      .format = PIPE_FORMAT_R8_UNORM,
      .width0 = length,
      .height0 = 1,
      .depth0 = 1,
      .array_size = 1,
      .bind = PIPE_BIND_SHADER_BUFFER | PIPE_BIND_CONSTANT_BUFFER,
      .usage = PIPE_USAGE_DEFAULT,
      .flags = PIPE_RESOURCE_FLAG_MAP_PERSISTENT |
               PIPE_RESOURCE_FLAG_MAP_COHERENT,
   };

   buf->dev = dev;
   buf->length = length;
   buf->res = dev->screen->resource_create(dev->screen, &templ);
   if (!buf->res) {
      fail(dev, "could not allocate %zu bytes", length);
      free(buf);
      return NULL;
   }

   simple_mtx_lock(&dev->lock);
   buf->map = pipe_buffer_map_range(
      dev->pipe, buf->res, 0, length,
      PIPE_MAP_READ | PIPE_MAP_WRITE | PIPE_MAP_PERSISTENT |
         PIPE_MAP_COHERENT | PIPE_MAP_UNSYNCHRONIZED,
      &buf->transfer);
   simple_mtx_unlock(&dev->lock);
   if (!buf->map) {
      fail(dev, "could not map %zu bytes", length);
      pipe_resource_reference(&buf->res, NULL);
      free(buf);
      return NULL;
   }

   return buf;
}

void
mettle_buffer_destroy(struct mettle_buffer *buf)
{
   if (!buf)
      return;

   simple_mtx_lock(&buf->dev->lock);
   pipe_buffer_unmap(buf->dev->pipe, buf->transfer);
   pipe_resource_reference(&buf->res, NULL);
   simple_mtx_unlock(&buf->dev->lock);
   free(buf);
}

void *
mettle_buffer_contents(struct mettle_buffer *buf)
{
   return buf->map;
}

size_t
mettle_buffer_length(struct mettle_buffer *buf)
{
   return buf->length;
}

struct mettle_library *
mettle_library_create(struct mettle_device *dev, const void *data, size_t size)
{
   struct mettle_library *lib = calloc(1, sizeof(*lib));
   if (!lib) {
      fail(dev, "out of memory");
      return NULL;
   }

   lib->dev = dev;
   lib->mem_ctx = ralloc_context(NULL);
   void *copy = ralloc_memdup(lib->mem_ctx, data, size);
   const char *why = NULL;

   if (!copy || !air_metallib_parse(lib->mem_ctx, copy, size, &lib->lib, &why)) {
      fail(dev, "not a metallib: %s", why ? why : "malformed container");
      mettle_library_destroy(lib);
      return NULL;
   }

   return lib;
}

static unsigned
cached_functions(struct disk_cache *cache, const cache_key key, void *mem_ctx,
                 struct msl_function **functions)
{
   size_t size;
   void *data = disk_cache_get(cache, key, &size);
   if (!data)
      return 0;

   struct blob_reader blob;
   blob_reader_init(&blob, data, size);
   unsigned count = blob_read_uint32(&blob);
   if (count > size) {
      free(data);
      return 0;
   }
   struct msl_function *out = ralloc_array(mem_ctx, struct msl_function, MAX2(count, 1));
   for (unsigned i = 0; i < count && !blob.overrun; i++) {
      const char *name = blob_read_string(&blob);
      uint32_t bytes = blob_read_uint32(&blob);
      const void *bitcode = blob_read_bytes(&blob, bytes);
      if (blob.overrun)
         break;
      out[i] = (struct msl_function){
         ralloc_strdup(mem_ctx, name),
         ralloc_memdup(mem_ctx, bitcode, bytes),
         bytes,
      };
   }

   bool ok = count && !blob.overrun && blob.current == blob.end;
   free(data);
   if (!ok) {
      ralloc_free(out);
      return 0;
   }
   *functions = out;
   return count;
}

static void
cache_functions(struct disk_cache *cache, const cache_key key,
                const struct msl_function *functions, unsigned count)
{
   struct blob blob;
   blob_init(&blob);
   blob_write_uint32(&blob, count);
   for (unsigned i = 0; i < count; i++) {
      blob_write_string(&blob, functions[i].name);
      blob_write_uint32(&blob, functions[i].size);
      blob_write_bytes(&blob, functions[i].bitcode, functions[i].size);
   }
   if (!blob.out_of_memory)
      disk_cache_put(cache, key, blob.data, blob.size, NULL);
   blob_finish(&blob);
}

struct mettle_library *
mettle_library_create_from_source(struct mettle_device *dev, const char *source,
                                  bool fast_math)
{
   struct mettle_library *lib = calloc(1, sizeof(*lib));
   if (!lib) {
      fail(dev, "out of memory");
      return NULL;
   }

   lib->dev = dev;
   lib->mem_ctx = ralloc_context(NULL);

   struct msl_function *functions = NULL;
   unsigned count = 0;
   cache_key key;
   if (dev->msl_cache) {
      struct {
         uint8_t fast_math;
         blake3_hash source;
      } id = {fast_math};
      _mesa_blake3_compute(source, strlen(source), id.source);
      disk_cache_compute_key(dev->msl_cache, &id, sizeof(id), key);
      count = cached_functions(dev->msl_cache, key, lib->mem_ctx, &functions);
   }

   if (!functions) {
      const char *why = NULL;
      if (!msl_compile(lib->mem_ctx, source, fast_math, &functions, &count, &why)) {
         fail(dev, "%s", why);
         mettle_library_destroy(lib);
         return NULL;
      }
      if (dev->msl_cache)
         cache_functions(dev->msl_cache, key, functions, count);
   }

   lib->lib.functions = ralloc_array(lib->mem_ctx, struct air_metallib_function, count);
   for (unsigned i = 0; i < count; i++) {
      lib->lib.functions[i] = (struct air_metallib_function){
         .name = functions[i].name,
         .type = 2,
         .bitcode = functions[i].bitcode,
         .bitcode_size = functions[i].size,
      };
   }
   lib->lib.num_functions = count;
   return lib;
}

void
mettle_library_destroy(struct mettle_library *lib)
{
   if (!lib)
      return;

   ralloc_free(lib->mem_ctx);
   free(lib);
}

unsigned
mettle_library_function_count(struct mettle_library *lib)
{
   return lib->lib.num_functions;
}

const char *
mettle_library_function_name(struct mettle_library *lib, unsigned index)
{
   return index < lib->lib.num_functions ? lib->lib.functions[index].name
                                         : NULL;
}

unsigned
mettle_library_function_constants(struct mettle_library *lib, unsigned index,
                                  struct mettle_constant *constants,
                                  unsigned max)
{
   if (index >= lib->lib.num_functions)
      return 0;

   const struct air_metallib_function *fn = &lib->lib.functions[index];
   struct air_constant_value *values = NULL;
   void *mem_ctx = ralloc_context(NULL);
   unsigned count = air_module_function_constants(mem_ctx, fn->bitcode,
                                                  fn->bitcode_size, &values);

   for (unsigned i = 0; i < count && i < max; i++)
      constants[i] = (struct mettle_constant){values[i].index, values[i].bits};

   ralloc_free(mem_ctx);
   return count;
}

static bool
resource_supported(const struct air_resource *r)
{
   return r->kind == AIR_RESOURCE_DEVICE_BUFFER ||
          r->kind == AIR_RESOURCE_CONSTANT_BUFFER ||
          r->kind == AIR_RESOURCE_THREADGROUP_BUFFER;
}

static uint32_t
used_buffers(nir_shader *nir)
{
   uint32_t used = 0;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_ssbo_address)
               continue;
            if (!nir_src_is_const(intr->src[0]))
               return ~0u;
            used |= BITFIELD_BIT(nir_src_as_uint(intr->src[0]) & 31);
         }
      }
   }
   return used;
}

static void
optimize(nir_shader *nir)
{
   bool progress;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_lower_vars_to_ssa);
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
      NIR_PASS(progress, nir, mettle_fold_phi_cycles);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_cse);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
      NIR_PASS(progress, nir, nir_opt_undef);
      if (nir->scratch_size) {
         NIR_PASS(progress, nir, mettle_count_loops);
         NIR_PASS(progress, nir, nir_opt_loop_unroll);
      }
   } while (progress);
}

static bool
compile_pipeline(struct mettle_pipeline *p, nir_shader *nir)
{
   struct pipe_context *pipe = p->dev->pipe;

   nir->info.workgroup_size_variable = true;

   const nir_lower_compute_system_values_options cs_options = {0};
   NIR_PASS(_, nir, nir_lower_system_values);
   NIR_PASS(_, nir, nir_lower_compute_system_values, &cs_options);

   optimize(nir);
   if (mettle_promote_scratch(nir))
      optimize(nir);
   if (p->dev->wide_matrix_accumulators)
      NIR_PASS(_, nir, mettle_widen_matrix_accumulators);
   if (p->dev->wide_shifts)
      NIR_PASS(_, nir, mettle_widen_small_shifts);
   p->used_buffers = used_buffers(nir);

   const struct pipe_compute_state state = {
      .ir_type = PIPE_SHADER_IR_NIR,
      .prog = nir,
      .static_shared_mem = nir->info.shared_size,
   };

   p->cso = pipe->create_compute_state(pipe, &state);
   if (!p->cso)
      return false;

   struct pipe_compute_state_object_info info = {0};
   pipe->get_compute_state_info(pipe, p->cso, &info);
   p->max_threads = MIN2(info.max_threads, METTLE_MAX_THREADS);
   p->simd_width = info.preferred_simd_size;
   return p->max_threads > 0;
}

struct mettle_pipeline *
mettle_pipeline_create(struct mettle_library *lib, const char *function)
{
   return mettle_pipeline_create_specialized(lib, function, NULL, 0);
}

struct mettle_pipeline *
mettle_pipeline_create_specialized(struct mettle_library *lib,
                                   const char *function,
                                   const struct mettle_constant *constants,
                                   unsigned num_constants)
{
   struct mettle_device *dev = lib->dev;
   const struct air_metallib_function *fn = NULL;

   for (unsigned i = 0; i < lib->lib.num_functions; i++) {
      if (!strcmp(lib->lib.functions[i].name, function))
         fn = &lib->lib.functions[i];
   }

   if (!fn) {
      fail(dev, "no function %s in the library", function);
      return NULL;
   }

   struct mettle_pipeline *p = calloc(1, sizeof(*p));
   if (!p) {
      fail(dev, "out of memory");
      return NULL;
   }

   p->dev = dev;
   p->mem_ctx = ralloc_context(NULL);

   struct air_constant_value *values =
      ralloc_array(p->mem_ctx, struct air_constant_value, MAX2(num_constants, 1));
   for (unsigned i = 0; i < num_constants; i++)
      values[i] = (struct air_constant_value){constants[i].index, constants[i].bits};

   const struct air_to_nir_options options = {
      .constants = values,
      .num_constants = num_constants,
   };
   const char *why = NULL;
   nir_shader *nir = air_to_nir(p->mem_ctx, fn->bitcode, fn->bitcode_size,
                                function, &options, dev->nir_options,
                                &p->info, &why);

   if (!nir) {
      fail(dev, "%s: %s", function, why ? why : "translation failed");
      goto err;
   }

   if (p->info.stage != MESA_SHADER_COMPUTE) {
      fail(dev, "%s is not a kernel", function);
      goto err;
   }

   for (unsigned i = 0; i < p->info.num_resources; i++) {
      const struct air_resource *r = &p->info.resources[i];

      if (!resource_supported(r)) {
         fail(dev, "%s: argument %s is not supported yet", function,
              r->name ? r->name : "?");
         goto err;
      }

      if (r->index >= METTLE_MAX_BUFFERS) {
         fail(dev, "%s: buffer index %u is out of range", function, r->index);
         goto err;
      }

      if (r->kind == AIR_RESOURCE_THREADGROUP_BUFFER)
         p->uses_threadgroup_buffer = true;
   }

   simple_mtx_lock(&dev->lock);
   bool compiled = compile_pipeline(p, nir_shader_clone(NULL, nir));
   simple_mtx_unlock(&dev->lock);
   if (!compiled) {
      fail(dev, "%s: the driver did not compile the kernel", function);
      goto err;
   }

   ralloc_free(nir);
   return p;

err:
   mettle_pipeline_destroy(p);
   return NULL;
}

uint32_t
mettle_pipeline_max_threads(struct mettle_pipeline *p)
{
   return p->max_threads;
}

uint32_t
mettle_pipeline_simd_width(struct mettle_pipeline *p)
{
   return p->simd_width;
}

void
mettle_pipeline_destroy(struct mettle_pipeline *p)
{
   if (!p)
      return;

   if (p->cso) {
      simple_mtx_lock(&p->dev->lock);
      p->dev->pipe->delete_compute_state(p->dev->pipe, p->cso);
      simple_mtx_unlock(&p->dev->lock);
   }

   ralloc_free(p->mem_ctx);
   free(p);
}

struct mettle_commands *
mettle_commands_create(struct mettle_device *dev)
{
   struct mettle_commands *cmd = calloc(1, sizeof(*cmd));
   if (!cmd) {
      fail(dev, "out of memory");
      return NULL;
   }

   cmd->dev = dev;
   return cmd;
}

void
mettle_commands_destroy(struct mettle_commands *cmd)
{
   if (!cmd)
      return;

   for (unsigned i = 0; i < METTLE_MAX_BUFFERS; i++)
      pipe_resource_reference(&cmd->buffers[i].res, NULL);

   if (cmd->fence)
      cmd->dev->screen->fence_reference(cmd->dev->screen, &cmd->fence, NULL);

   free(cmd);
}

void
mettle_set_pipeline(struct mettle_commands *cmd,
                    struct mettle_pipeline *pipeline)
{
   cmd->pipeline = pipeline;
}

void
mettle_set_buffer(struct mettle_commands *cmd, struct mettle_buffer *buf,
                  size_t offset, unsigned index)
{
   if (index >= METTLE_MAX_BUFFERS)
      return;

   struct mettle_binding *b = &cmd->buffers[index];
   pipe_resource_reference(&b->res, buf ? buf->res : NULL);
   b->map = buf ? buf->map : NULL;
   b->offset = offset;
   b->length = buf ? buf->length : 0;
}

bool
mettle_set_bytes(struct mettle_commands *cmd, const void *data, size_t size,
                 unsigned index)
{
   if (index >= METTLE_MAX_BUFFERS)
      return fail(cmd->dev, "buffer index %u is out of range", index);

   if (!size || size > METTLE_MAX_BYTES)
      return fail(cmd->dev, "%zu bytes is out of range for set_bytes", size);

   struct pipe_resource *res = NULL;
   unsigned offset = 0;
   simple_mtx_lock(&cmd->dev->lock);
   u_upload_data_ref(cmd->dev->pipe->stream_uploader, 0, size, 16, data, &offset, &res);
   simple_mtx_unlock(&cmd->dev->lock);
   if (!res)
      return fail(cmd->dev, "could not allocate %zu bytes", size);

   struct mettle_binding *b = &cmd->buffers[index];
   pipe_resource_reference(&b->res, NULL);
   b->res = res;
   b->map = NULL;
   b->offset = offset;
   b->length = offset + size;
   return true;
}

bool
mettle_set_threadgroup_memory(struct mettle_commands *cmd, size_t length,
                              unsigned index)
{
   if (index != 0)
      return fail(cmd->dev, "threadgroup buffer %u is not supported yet", index);

   if (length > METTLE_MAX_THREADGROUP_MEMORY)
      return fail(cmd->dev, "%zu bytes of threadgroup memory is too many",
                  length);

   cmd->threadgroup_length = ALIGN_POT(length, 16);
   return true;
}

static bool
dispatch(struct mettle_commands *cmd, struct mettle_size groups,
         struct mettle_size threads, struct mettle_size last)
{
   struct mettle_device *dev = cmd->dev;
   struct mettle_pipeline *p = cmd->pipeline;

   if (!p)
      return fail(dev, "dispatch without a pipeline");

   uint64_t per_group = (uint64_t)threads.width * threads.height * threads.depth;
   if (!per_group || per_group > p->max_threads)
      return fail(dev, "%" PRIu64 " threads per threadgroup is out of range",
                  per_group);

   unsigned variable_shared = p->uses_threadgroup_buffer ? cmd->threadgroup_length : 0;
   if (p->info.threadgroup_bytes + variable_shared > METTLE_MAX_THREADGROUP_MEMORY)
      return fail(dev, "%s: %u bytes of threadgroup memory is too many",
                  p->info.entry_point, p->info.threadgroup_bytes + variable_shared);

   if (!groups.width || !groups.height || !groups.depth)
      return true;

   struct pipe_shader_buffer ssbo[AIR_GRID_SIZE_BUFFER + 1] = {0};
   unsigned num_ssbo = 0, writable = 0;

   for (unsigned i = 0; i < p->info.num_resources; i++) {
      const struct air_resource *r = &p->info.resources[i];
      const struct mettle_binding *b = &cmd->buffers[r->index];

      if (r->kind == AIR_RESOURCE_THREADGROUP_BUFFER)
         continue;

      if (!b->res) {
         if (!(p->used_buffers & BITFIELD_BIT(r->index)))
            continue;
         return fail(dev, "%s: buffer %u is not set", p->info.entry_point,
                     r->index);
      }

      if (b->offset >= b->length)
         return fail(dev, "%s: buffer %u offset is past its end",
                     p->info.entry_point, r->index);

      ssbo[r->index] = (struct pipe_shader_buffer){
         .buffer = b->res,
         .buffer_offset = b->offset,
         .buffer_size = b->length - b->offset,
      };
      num_ssbo = MAX2(num_ssbo, r->index + 1);
      if (r->write)
         writable |= BITFIELD_BIT(r->index);
   }

   struct pipe_resource *grid_size = NULL;
   if (p->used_buffers & BITFIELD_BIT(AIR_GRID_SIZE_BUFFER)) {
      uint32_t size[4] = {
         (groups.width - 1) * threads.width + (last.width ? last.width : threads.width),
         (groups.height - 1) * threads.height + (last.height ? last.height : threads.height),
         (groups.depth - 1) * threads.depth + (last.depth ? last.depth : threads.depth),
         0,
      };
      unsigned offset = 0;
      u_upload_data_ref(dev->pipe->stream_uploader, 0, sizeof(size), 16, size, &offset,
                        &grid_size);
      if (!grid_size)
         return fail(dev, "could not allocate the grid size");
      ssbo[AIR_GRID_SIZE_BUFFER] = (struct pipe_shader_buffer){
         .buffer = grid_size,
         .buffer_offset = offset,
         .buffer_size = sizeof(size),
      };
      num_ssbo = AIR_GRID_SIZE_BUFFER + 1;
   }

   dev->pipe->bind_compute_state(dev->pipe, p->cso);

   if (num_ssbo)
      dev->pipe->set_shader_buffers(dev->pipe, MESA_SHADER_COMPUTE, 0,
                                    num_ssbo, ssbo, writable);

   const struct pipe_grid_info grid = {
      .work_dim = 3,
      .block = {threads.width, threads.height, threads.depth},
      .grid = {groups.width, groups.height, groups.depth},
      .last_block = {last.width, last.height, last.depth},
      .variable_shared_mem = variable_shared,
   };

   dev->pipe->launch_grid(dev->pipe, &grid);
   pipe_resource_reference(&grid_size, NULL);
   return true;
}

bool
mettle_dispatch_threadgroups(struct mettle_commands *cmd,
                             struct mettle_size groups,
                             struct mettle_size threads)
{
   simple_mtx_lock(&cmd->dev->lock);
   bool ok = dispatch(cmd, groups, threads, (struct mettle_size){0, 0, 0});
   simple_mtx_unlock(&cmd->dev->lock);
   return ok;
}

bool
mettle_dispatch_threads(struct mettle_commands *cmd, struct mettle_size grid,
                        struct mettle_size threads)
{
   if (!threads.width || !threads.height || !threads.depth)
      return fail(cmd->dev, "a threadgroup with no threads");

   struct mettle_size groups = {
      DIV_ROUND_UP(grid.width, threads.width),
      DIV_ROUND_UP(grid.height, threads.height),
      DIV_ROUND_UP(grid.depth, threads.depth),
   };
   struct mettle_size last = {
      grid.width % threads.width,
      grid.height % threads.height,
      grid.depth % threads.depth,
   };

   simple_mtx_lock(&cmd->dev->lock);
   bool ok = dispatch(cmd, groups, threads, last);
   simple_mtx_unlock(&cmd->dev->lock);
   return ok;
}

bool
mettle_commit(struct mettle_commands *cmd)
{
   struct mettle_device *dev = cmd->dev;

   if (cmd->fence)
      dev->screen->fence_reference(dev->screen, &cmd->fence, NULL);

   simple_mtx_lock(&dev->lock);
   dev->pipe->flush(dev->pipe, &cmd->fence, 0);
   simple_mtx_unlock(&dev->lock);
   return cmd->fence ? true : fail(dev, "flush returned no fence");
}

struct mettle_fence *
mettle_flush(struct mettle_commands *cmd)
{
   struct mettle_device *dev = cmd->dev;
   struct pipe_fence_handle *fence = NULL;

   simple_mtx_lock(&dev->lock);
   dev->pipe->flush(dev->pipe, &fence, 0);
   simple_mtx_unlock(&dev->lock);

   if (!fence)
      fail(dev, "flush returned no fence");
   return (struct mettle_fence *)fence;
}

bool
mettle_fence_wait(struct mettle_device *dev, struct mettle_fence *fence)
{
   if (!fence)
      return true;
   return dev->screen->fence_finish(dev->screen, NULL,
                                    (struct pipe_fence_handle *)fence,
                                    OS_TIMEOUT_INFINITE)
             ? true
             : fail(dev, "the GPU did not finish");
}

void
mettle_fence_destroy(struct mettle_device *dev, struct mettle_fence *fence)
{
   struct pipe_fence_handle *f = (struct pipe_fence_handle *)fence;
   dev->screen->fence_reference(dev->screen, &f, NULL);
}

bool
mettle_wait(struct mettle_commands *cmd)
{
   struct mettle_device *dev = cmd->dev;

   if (!cmd->fence)
      return true;

   bool done = dev->screen->fence_finish(dev->screen, NULL, cmd->fence,
                                         OS_TIMEOUT_INFINITE);
   dev->screen->fence_reference(dev->screen, &cmd->fence, NULL);
   return done ? true : fail(dev, "the GPU did not finish");
}
