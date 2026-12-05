/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_H
#define METTLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define METTLE_MAX_BUFFERS 31

struct mettle_device;
struct mettle_buffer;
struct mettle_library;
struct mettle_pipeline;
struct mettle_commands;
struct mettle_fence;

struct mettle_size {
   uint32_t width, height, depth;
};

struct mettle_constant {
   unsigned index;
   uint64_t bits;
};

struct mettle_device *mettle_device_create(void);
void mettle_device_destroy(struct mettle_device *dev);
const char *mettle_device_name(struct mettle_device *dev);
const char *mettle_error(struct mettle_device *dev);

struct mettle_buffer *mettle_buffer_create(struct mettle_device *dev,
                                           size_t length);
void mettle_buffer_destroy(struct mettle_buffer *buf);
void *mettle_buffer_contents(struct mettle_buffer *buf);
size_t mettle_buffer_length(struct mettle_buffer *buf);

struct mettle_library *mettle_library_create(struct mettle_device *dev,
                                             const void *data, size_t size);
struct mettle_library *mettle_library_create_from_source(struct mettle_device *dev,
                                                         const char *source,
                                                         bool fast_math);
void mettle_library_destroy(struct mettle_library *lib);
unsigned mettle_library_function_count(struct mettle_library *lib);
const char *mettle_library_function_name(struct mettle_library *lib,
                                         unsigned index);
unsigned mettle_library_function_constants(struct mettle_library *lib,
                                           unsigned index,
                                           struct mettle_constant *constants,
                                           unsigned max);

struct mettle_pipeline *mettle_pipeline_create(struct mettle_library *lib,
                                               const char *function);
struct mettle_pipeline *
mettle_pipeline_create_specialized(struct mettle_library *lib,
                                   const char *function,
                                   const struct mettle_constant *constants,
                                   unsigned num_constants);
void mettle_pipeline_destroy(struct mettle_pipeline *pipeline);
uint32_t mettle_pipeline_max_threads(struct mettle_pipeline *pipeline);
uint32_t mettle_pipeline_simd_width(struct mettle_pipeline *pipeline);

struct mettle_commands *mettle_commands_create(struct mettle_device *dev);
void mettle_commands_destroy(struct mettle_commands *cmd);
void mettle_set_pipeline(struct mettle_commands *cmd,
                         struct mettle_pipeline *pipeline);
void mettle_set_buffer(struct mettle_commands *cmd, struct mettle_buffer *buf,
                       size_t offset, unsigned index);
bool mettle_set_bytes(struct mettle_commands *cmd, const void *data,
                      size_t size, unsigned index);
bool mettle_set_threadgroup_memory(struct mettle_commands *cmd, size_t length,
                                   unsigned index);
bool mettle_dispatch_threadgroups(struct mettle_commands *cmd,
                                  struct mettle_size groups,
                                  struct mettle_size threads);
bool mettle_dispatch_threads(struct mettle_commands *cmd,
                             struct mettle_size grid,
                             struct mettle_size threads);
bool mettle_commit(struct mettle_commands *cmd);
bool mettle_wait(struct mettle_commands *cmd);

struct mettle_fence *mettle_flush(struct mettle_commands *cmd);
bool mettle_fence_wait(struct mettle_device *dev, struct mettle_fence *fence);
void mettle_fence_destroy(struct mettle_device *dev,
                          struct mettle_fence *fence);

#ifdef __cplusplus
}
#endif

#endif
