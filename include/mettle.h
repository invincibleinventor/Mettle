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

struct mettle_size {
   uint32_t width, height, depth;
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
void mettle_library_destroy(struct mettle_library *lib);
unsigned mettle_library_function_count(struct mettle_library *lib);
const char *mettle_library_function_name(struct mettle_library *lib,
                                         unsigned index);

struct mettle_pipeline *mettle_pipeline_create(struct mettle_library *lib,
                                               const char *function);
void mettle_pipeline_destroy(struct mettle_pipeline *pipeline);

struct mettle_commands *mettle_commands_create(struct mettle_device *dev);
void mettle_commands_destroy(struct mettle_commands *cmd);
void mettle_set_pipeline(struct mettle_commands *cmd,
                         struct mettle_pipeline *pipeline);
void mettle_set_buffer(struct mettle_commands *cmd, struct mettle_buffer *buf,
                       size_t offset, unsigned index);
bool mettle_set_bytes(struct mettle_commands *cmd, const void *data,
                      size_t size, unsigned index);
bool mettle_dispatch_threadgroups(struct mettle_commands *cmd,
                                  struct mettle_size groups,
                                  struct mettle_size threads);
bool mettle_commit(struct mettle_commands *cmd);
bool mettle_wait(struct mettle_commands *cmd);

#ifdef __cplusplus
}
#endif

#endif
