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

#include "asahi/drm/asahi_drm_public.h"
#include "compiler/glsl_types.h"
#include "nir.h"
#include "nir_air.h"
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/driconf.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/ralloc.h"
#include "util/u_inlines.h"
#include "util/xmlconfig.h"

#include "mettle.h"

#define METTLE_ERROR_SIZE 512
#define METTLE_MAX_THREADS 1024
#define METTLE_MAX_BYTES 4096

struct mettle_device {
   struct pipe_screen *screen;
   struct pipe_context *pipe;
   const nir_shader_compiler_options *nir_options;
   driOptionCache option_info;
   driOptionCache option_cache;
   char error[METTLE_ERROR_SIZE];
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
   nir_shader *nir;
   struct air_shader_info info;
   void *cso;
   struct mettle_size cso_threads;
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
   struct pipe_fence_handle *fence;
};

static _Thread_local char last_error[METTLE_ERROR_SIZE];

static bool
fail(struct mettle_device *dev, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(dev ? dev->error : last_error, METTLE_ERROR_SIZE, fmt, ap);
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

   dev->pipe = dev->screen->context_create(dev->screen, NULL, 0);
   if (!dev->pipe) {
      fail(NULL, "the Asahi driver did not create a context");
      goto err;
   }

   dev->nir_options = dev->screen->nir_options[MESA_SHADER_COMPUTE];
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
   return dev ? dev->error : last_error;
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

   buf->map = pipe_buffer_map_range(
      dev->pipe, buf->res, 0, length,
      PIPE_MAP_READ | PIPE_MAP_WRITE | PIPE_MAP_PERSISTENT |
         PIPE_MAP_COHERENT | PIPE_MAP_UNSYNCHRONIZED,
      &buf->transfer);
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

   pipe_buffer_unmap(buf->dev->pipe, buf->transfer);
   pipe_resource_reference(&buf->res, NULL);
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

static bool
resource_supported(const struct air_resource *r)
{
   return r->kind == AIR_RESOURCE_DEVICE_BUFFER ||
          r->kind == AIR_RESOURCE_CONSTANT_BUFFER;
}

struct mettle_pipeline *
mettle_pipeline_create(struct mettle_library *lib, const char *function)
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

   const struct air_to_nir_options options = {0};
   const char *why = NULL;
   p->nir = air_to_nir(p->mem_ctx, fn->bitcode, fn->bitcode_size, function,
                       &options, dev->nir_options, &p->info, &why);

   if (!p->nir) {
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
   }

   return p;

err:
   mettle_pipeline_destroy(p);
   return NULL;
}

void
mettle_pipeline_destroy(struct mettle_pipeline *p)
{
   if (!p)
      return;

   if (p->cso)
      p->dev->pipe->delete_compute_state(p->dev->pipe, p->cso);

   ralloc_free(p->mem_ctx);
   free(p);
}

static void *
compute_state(struct mettle_pipeline *p, struct mettle_size threads)
{
   struct pipe_context *pipe = p->dev->pipe;

   if (p->cso && !memcmp(&p->cso_threads, &threads, sizeof(threads)))
      return p->cso;

   nir_shader *nir = nir_shader_clone(NULL, p->nir);
   nir->info.workgroup_size[0] = threads.width;
   nir->info.workgroup_size[1] = threads.height;
   nir->info.workgroup_size[2] = threads.depth;
   nir->info.workgroup_size_variable = false;

   const nir_lower_compute_system_values_options cs_options = {0};
   NIR_PASS(_, nir, nir_lower_system_values);
   NIR_PASS(_, nir, nir_lower_compute_system_values, &cs_options);

   const struct pipe_compute_state state = {
      .ir_type = PIPE_SHADER_IR_NIR,
      .prog = nir,
      .static_shared_mem = nir->info.shared_size,
   };

   void *cso = pipe->create_compute_state(pipe, &state);
   if (!cso)
      return NULL;

   pipe->bind_compute_state(pipe, cso);
   if (p->cso)
      pipe->delete_compute_state(pipe, p->cso);

   p->cso = cso;
   p->cso_threads = threads;
   return cso;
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

   struct pipe_resource *res = pipe_buffer_create_with_data(
      cmd->dev->pipe, PIPE_BIND_SHADER_BUFFER | PIPE_BIND_CONSTANT_BUFFER,
      PIPE_USAGE_IMMUTABLE, size, data);
   if (!res)
      return fail(cmd->dev, "could not allocate %zu bytes", size);

   struct mettle_binding *b = &cmd->buffers[index];
   pipe_resource_reference(&b->res, NULL);
   b->res = res;
   b->map = NULL;
   b->offset = 0;
   b->length = size;
   return true;
}

static bool
bind_constant_buffer(struct mettle_device *dev, unsigned index,
                     const struct mettle_binding *b)
{
   unsigned align = dev->screen->caps.constant_buffer_offset_alignment;
   struct pipe_constant_buffer cb = {
      .buffer = b->res,
      .buffer_offset = b->offset,
      .buffer_size = MIN2(b->length - b->offset, 65536),
   };

   if (align && b->offset % align) {
      if (!b->map)
         return fail(dev, "constant buffer %u has an unaligned offset", index);

      cb.buffer = NULL;
      cb.buffer_offset = 0;
      cb.user_buffer = (const char *)b->map + b->offset;
   }

   dev->pipe->set_constant_buffer(dev->pipe, MESA_SHADER_COMPUTE, index, &cb);
   return true;
}

bool
mettle_dispatch_threadgroups(struct mettle_commands *cmd,
                             struct mettle_size groups,
                             struct mettle_size threads)
{
   struct mettle_device *dev = cmd->dev;
   struct mettle_pipeline *p = cmd->pipeline;

   if (!p)
      return fail(dev, "dispatch without a pipeline");

   uint64_t per_group = (uint64_t)threads.width * threads.height * threads.depth;
   if (!per_group || per_group > METTLE_MAX_THREADS)
      return fail(dev, "%" PRIu64 " threads per threadgroup is out of range",
                  per_group);

   if (!groups.width || !groups.height || !groups.depth)
      return true;

   struct pipe_shader_buffer ssbo[METTLE_MAX_BUFFERS] = {0};
   unsigned num_ssbo = 0, writable = 0;

   for (unsigned i = 0; i < p->info.num_resources; i++) {
      const struct air_resource *r = &p->info.resources[i];
      const struct mettle_binding *b = &cmd->buffers[r->index];

      if (!b->res)
         return fail(dev, "%s: buffer %u is not set", p->info.entry_point,
                     r->index);

      if (b->offset >= b->length)
         return fail(dev, "%s: buffer %u offset is past its end",
                     p->info.entry_point, r->index);

      if (r->kind == AIR_RESOURCE_CONSTANT_BUFFER) {
         if (!bind_constant_buffer(dev, r->index, b))
            return false;
         continue;
      }

      ssbo[r->index] = (struct pipe_shader_buffer){
         .buffer = b->res,
         .buffer_offset = b->offset,
         .buffer_size = b->length - b->offset,
      };
      num_ssbo = MAX2(num_ssbo, r->index + 1);
      if (r->write)
         writable |= BITFIELD_BIT(r->index);
   }

   void *cso = compute_state(p, threads);
   if (!cso)
      return fail(dev, "%s: the driver did not compile the kernel",
                  p->info.entry_point);

   dev->pipe->bind_compute_state(dev->pipe, cso);

   if (num_ssbo)
      dev->pipe->set_shader_buffers(dev->pipe, MESA_SHADER_COMPUTE, 0,
                                    num_ssbo, ssbo, writable);

   const struct pipe_grid_info grid = {
      .work_dim = 3,
      .block = {threads.width, threads.height, threads.depth},
      .grid = {groups.width, groups.height, groups.depth},
   };

   dev->pipe->launch_grid(dev->pipe, &grid);
   dev->pipe->memory_barrier(dev->pipe, PIPE_BARRIER_ALL);
   return true;
}

bool
mettle_commit(struct mettle_commands *cmd)
{
   struct mettle_device *dev = cmd->dev;

   if (cmd->fence)
      dev->screen->fence_reference(dev->screen, &cmd->fence, NULL);

   dev->pipe->flush(dev->pipe, &cmd->fence, 0);
   return cmd->fence ? true : fail(dev, "flush returned no fence");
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
