/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "mettle.h"

#define COUNT (1u << 20)
#define THREADS 256

static void *
read_file(const char *path, size_t *size)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;

   fseek(f, 0, SEEK_END);
   long len = ftell(f);
   fseek(f, 0, SEEK_SET);

   void *data = len > 0 ? malloc(len) : NULL;
   if (data && fread(data, 1, len, f) != (size_t)len) {
      free(data);
      data = NULL;
   }

   fclose(f);
   *size = data ? (size_t)len : 0;
   return data;
}

static double
now_ms(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int
main(int argc, char **argv)
{
   if (argc != 2) {
      fprintf(stderr, "usage: %s vecadd.metallib\n", argv[0]);
      return 2;
   }

   size_t size;
   void *data = read_file(argv[1], &size);
   if (!data) {
      fprintf(stderr, "cannot read %s\n", argv[1]);
      return 1;
   }

   struct mettle_device *dev = mettle_device_create();
   if (!dev) {
      fprintf(stderr, "device: %s\n", mettle_error(NULL));
      return 1;
   }
   printf("device: %s\n", mettle_device_name(dev));

   struct mettle_library *lib = mettle_library_create(dev, data, size);
   free(data);
   if (!lib) {
      fprintf(stderr, "library: %s\n", mettle_error(dev));
      return 1;
   }

   struct mettle_pipeline *pipeline = mettle_pipeline_create(lib, "vecadd");
   if (!pipeline) {
      fprintf(stderr, "pipeline: %s\n", mettle_error(dev));
      return 1;
   }

   struct mettle_buffer *a = mettle_buffer_create(dev, COUNT * sizeof(float));
   struct mettle_buffer *b = mettle_buffer_create(dev, COUNT * sizeof(float));
   struct mettle_buffer *out = mettle_buffer_create(dev, COUNT * sizeof(float));
   if (!a || !b || !out) {
      fprintf(stderr, "buffer: %s\n", mettle_error(dev));
      return 1;
   }

   float *pa = mettle_buffer_contents(a);
   float *pb = mettle_buffer_contents(b);
   float *po = mettle_buffer_contents(out);
   for (unsigned i = 0; i < COUNT; i++) {
      pa[i] = (float)i;
      pb[i] = (float)(COUNT - i) * 0.5f;
      po[i] = -1.0f;
   }

   const unsigned n = COUNT - 7;
   struct mettle_commands *cmd = mettle_commands_create(dev);
   mettle_set_pipeline(cmd, pipeline);
   mettle_set_buffer(cmd, a, 0, 0);
   mettle_set_buffer(cmd, b, 0, 1);
   mettle_set_buffer(cmd, out, 0, 2);

   double start = now_ms();
   if (!mettle_set_bytes(cmd, &n, sizeof(n), 3) ||
       !mettle_dispatch_threadgroups(cmd,
                                     (struct mettle_size){COUNT / THREADS, 1, 1},
                                     (struct mettle_size){THREADS, 1, 1}) ||
       !mettle_commit(cmd) || !mettle_wait(cmd)) {
      fprintf(stderr, "dispatch: %s\n", mettle_error(dev));
      return 1;
   }
   double elapsed = now_ms() - start;

   unsigned bad = 0;
   for (unsigned i = 0; i < COUNT; i++) {
      float want = i < n ? pa[i] + pb[i] : -1.0f;
      if (po[i] != want) {
         if (bad < 8)
            printf("out[%u] = %f, want %f\n", i, po[i], want);
         bad++;
      }
   }

   printf("%u of %u correct, %.3f ms\n", COUNT - bad, COUNT, elapsed);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(out);
   mettle_buffer_destroy(b);
   mettle_buffer_destroy(a);
   mettle_pipeline_destroy(pipeline);
   mettle_library_destroy(lib);
   mettle_device_destroy(dev);
   return bad ? 1 : 0;
}
