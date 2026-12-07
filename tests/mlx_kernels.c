/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mettle.h"

struct context {
   struct mettle_device *dev;
   struct mettle_library *lib;
   unsigned passed, failed;
};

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

static float
lcg(unsigned *state)
{
   *state = *state * 1664525u + 1013904223u;
   return (float)(*state >> 8) / (float)(1u << 24) * 4.0f - 2.0f;
}

static bool
close_enough(float got, float want, float tolerance)
{
   if (isnan(want))
      return isnan(got);
   return fabsf(got - want) <= tolerance * fmaxf(1.0f, fabsf(want));
}

static void
report(struct context *ctx, const char *name, unsigned bad, unsigned total)
{
   if (bad) {
      printf("FAIL  %-32s %u of %u wrong\n", name, bad, total);
      ctx->failed++;
   } else {
      printf("ok    %-32s %u values\n", name, total);
      ctx->passed++;
   }
}

static struct mettle_pipeline *
pipeline(struct context *ctx, const char *name)
{
   struct mettle_pipeline *p = mettle_pipeline_create(ctx->lib, name);
   if (!p) {
      printf("FAIL  %-32s %s\n", name, mettle_error(ctx->dev));
      ctx->failed++;
   }
   return p;
}

static bool
run(struct context *ctx, struct mettle_commands *cmd, uint32_t groups,
    uint32_t threads)
{
   if (mettle_dispatch_threadgroups(cmd, (struct mettle_size){groups, 1, 1},
                                    (struct mettle_size){threads, 1, 1}) &&
       mettle_commit(cmd) && mettle_wait(cmd))
      return true;

   printf("      dispatch: %s\n", mettle_error(ctx->dev));
   return false;
}

static void
test_binary_add(struct context *ctx)
{
   const char *name = "vv_Addfloat32";
   const uint32_t n = 1 << 16;
   struct mettle_pipeline *p = pipeline(ctx, name);
   if (!p)
      return;

   struct mettle_buffer *a = mettle_buffer_create(ctx->dev, n * 4);
   struct mettle_buffer *b = mettle_buffer_create(ctx->dev, n * 4);
   struct mettle_buffer *c = mettle_buffer_create(ctx->dev, n * 4);
   float *pa = mettle_buffer_contents(a), *pb = mettle_buffer_contents(b);
   float *pc = mettle_buffer_contents(c);

   unsigned seed = 1;
   for (uint32_t i = 0; i < n; i++) {
      pa[i] = lcg(&seed);
      pb[i] = lcg(&seed);
   }

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, a, 0, 0);
   mettle_set_buffer(cmd, b, 0, 1);
   mettle_set_buffer(cmd, c, 0, 2);
   mettle_set_bytes(cmd, &n, sizeof(n), 3);

   unsigned bad = n;
   if (run(ctx, cmd, n / 256, 256)) {
      bad = 0;
      for (uint32_t i = 0; i < n; i++)
         bad += pc[i] != pa[i] + pb[i];
   }
   report(ctx, name, bad, n);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(c);
   mettle_buffer_destroy(b);
   mettle_buffer_destroy(a);
   mettle_pipeline_destroy(p);
}

static void
test_binary_add_half(struct context *ctx)
{
   const char *name = "vv_Addfloat16";
   const uint32_t n = 1 << 16;
   struct mettle_pipeline *p = pipeline(ctx, name);
   if (!p)
      return;

   struct mettle_buffer *a = mettle_buffer_create(ctx->dev, n * 2);
   struct mettle_buffer *b = mettle_buffer_create(ctx->dev, n * 2);
   struct mettle_buffer *c = mettle_buffer_create(ctx->dev, n * 2);
   _Float16 *pa = mettle_buffer_contents(a), *pb = mettle_buffer_contents(b);
   _Float16 *pc = mettle_buffer_contents(c);

   unsigned seed = 2;
   for (uint32_t i = 0; i < n; i++) {
      pa[i] = (_Float16)lcg(&seed);
      pb[i] = (_Float16)lcg(&seed);
   }

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, a, 0, 0);
   mettle_set_buffer(cmd, b, 0, 1);
   mettle_set_buffer(cmd, c, 0, 2);
   mettle_set_bytes(cmd, &n, sizeof(n), 3);

   unsigned bad = n;
   if (run(ctx, cmd, n / 256, 256)) {
      bad = 0;
      for (uint32_t i = 0; i < n; i++)
         bad += pc[i] != (_Float16)(pa[i] + pb[i]);
   }
   report(ctx, name, bad, n);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(c);
   mettle_buffer_destroy(b);
   mettle_buffer_destroy(a);
   mettle_pipeline_destroy(p);
}

static void
test_unary_exp(struct context *ctx)
{
   const char *name = "v_Expfloat32float32";
   const uint32_t n = 1 << 16;
   struct mettle_pipeline *p = pipeline(ctx, name);
   if (!p)
      return;

   struct mettle_buffer *in = mettle_buffer_create(ctx->dev, n * 4);
   struct mettle_buffer *out = mettle_buffer_create(ctx->dev, n * 4);
   float *pi = mettle_buffer_contents(in), *po = mettle_buffer_contents(out);

   unsigned seed = 3;
   for (uint32_t i = 0; i < n; i++)
      pi[i] = lcg(&seed) * 8.0f;

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, in, 0, 0);
   mettle_set_buffer(cmd, out, 0, 1);
   mettle_set_bytes(cmd, &n, sizeof(n), 2);

   unsigned bad = n;
   if (run(ctx, cmd, n / 256, 256)) {
      bad = 0;
      for (uint32_t i = 0; i < n; i++)
         bad += !close_enough(po[i], expf(pi[i]), 1e-5f);
   }
   report(ctx, name, bad, n);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(out);
   mettle_buffer_destroy(in);
   mettle_pipeline_destroy(p);
}

static void
test_softmax(struct context *ctx, int axis)
{
   char name[64];
   snprintf(name, sizeof(name), "block_softmax_float32");
   const uint32_t rows = 64;
   struct mettle_pipeline *p = pipeline(ctx, name);
   if (!p)
      return;

   struct mettle_buffer *in = mettle_buffer_create(ctx->dev, rows * axis * 4);
   struct mettle_buffer *out = mettle_buffer_create(ctx->dev, rows * axis * 4);
   float *pi = mettle_buffer_contents(in), *po = mettle_buffer_contents(out);

   unsigned seed = 4;
   for (uint32_t i = 0; i < rows * axis; i++)
      pi[i] = lcg(&seed) * 4.0f;

   uint32_t needed = (axis + 3) / 4;
   uint32_t threads = 32 * ((needed + 31) / 32);

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, in, 0, 0);
   mettle_set_buffer(cmd, out, 0, 1);
   mettle_set_bytes(cmd, &axis, sizeof(axis), 2);

   unsigned bad = rows * axis;
   if (run(ctx, cmd, rows, threads)) {
      bad = 0;
      for (uint32_t r = 0; r < rows; r++) {
         const float *x = pi + r * axis;
         float m = x[0], sum = 0;
         for (int i = 1; i < axis; i++)
            m = fmaxf(m, x[i]);
         for (int i = 0; i < axis; i++)
            sum += expf(x[i] - m);
         for (int i = 0; i < axis; i++)
            bad += !close_enough(po[r * axis + i], expf(x[i] - m) / sum, 1e-4f);
      }
   }

   snprintf(name, sizeof(name), "block_softmax_float32 (%d)", axis);
   report(ctx, name, bad, rows * axis);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(out);
   mettle_buffer_destroy(in);
   mettle_pipeline_destroy(p);
}

struct gemm_params {
   int m, n, k;
   int lda, ldb, ldd;
   int tiles_n, tiles_m;
   int64_t batch_stride_a, batch_stride_b, batch_stride_d;
   int swizzle_log;
   int gemm_k_iterations_aligned;
   int batch_ndim;
};

static float
element(const void *p, size_t i, bool half)
{
   return half ? (float)((const _Float16 *)p)[i] : ((const float *)p)[i];
}

static void
test_gemm(struct context *ctx, int m, int n, int k, bool half)
{
   const char *kernel = half ? "steel_gemm_fused_nn_float16_float16_bm64_bn64_bk16_wm2_wn2"
                             : "steel_gemm_fused_nn_float32_float32_bm64_bn64_bk16_wm2_wn2";
   const int bm = 64, bn = 64, bk = 16, wm = 2, wn = 2;
   const size_t size = half ? 2 : 4;

   struct mettle_constant constants[] = {
      {10, 0}, {100, 0}, {110, 0},
      {200, m % bm == 0}, {201, n % bn == 0}, {202, k % bk == 0},
   };
   char name[96];
   snprintf(name, sizeof(name), "steel_gemm %s %dx%dx%d", half ? "f16" : "f32", m, n, k);

   struct mettle_pipeline *p = mettle_pipeline_create_specialized(
      ctx->lib, kernel, constants, sizeof(constants) / sizeof(constants[0]));
   if (!p) {
      printf("FAIL  %-32s %s\n", name, mettle_error(ctx->dev));
      ctx->failed++;
      return;
   }

   struct mettle_buffer *a = mettle_buffer_create(ctx->dev, (size_t)m * k * size);
   struct mettle_buffer *b = mettle_buffer_create(ctx->dev, (size_t)k * n * size);
   struct mettle_buffer *d = mettle_buffer_create(ctx->dev, (size_t)m * n * size);
   void *pa = mettle_buffer_contents(a), *pb = mettle_buffer_contents(b);
   void *pd = mettle_buffer_contents(d);

   unsigned seed = 5;
   for (size_t i = 0; i < (size_t)m * k; i++) {
      if (half)
         ((_Float16 *)pa)[i] = (_Float16)lcg(&seed);
      else
         ((float *)pa)[i] = lcg(&seed);
   }
   for (size_t i = 0; i < (size_t)k * n; i++) {
      if (half)
         ((_Float16 *)pb)[i] = (_Float16)lcg(&seed);
      else
         ((float *)pb)[i] = lcg(&seed);
   }
   memset(pd, 0, (size_t)m * n * size);

   struct gemm_params params = {
      .m = m, .n = n, .k = k,
      .lda = k, .ldb = n, .ldd = n,
      .tiles_n = (n + bn - 1) / bn, .tiles_m = (m + bm - 1) / bm,
      .batch_stride_a = (int64_t)m * k, .batch_stride_b = (int64_t)k * n,
      .batch_stride_d = (int64_t)m * n,
      .gemm_k_iterations_aligned = k / bk,
      .batch_ndim = 1,
   };

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, a, 0, 0);
   mettle_set_buffer(cmd, b, 0, 1);
   mettle_set_buffer(cmd, d, 0, 3);
   mettle_set_bytes(cmd, &params, sizeof(params), 4);

   unsigned bad = m * n, total = m * n;
   struct timespec t0, t1;
   clock_gettime(CLOCK_MONOTONIC, &t0);
   bool ran = mettle_dispatch_threadgroups(
                 cmd, (struct mettle_size){params.tiles_n, params.tiles_m, 1},
                 (struct mettle_size){32, wn, wm}) &&
              mettle_commit(cmd) && mettle_wait(cmd);
   clock_gettime(CLOCK_MONOTONIC, &t1);
   double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
   if (ran) {
      bad = 0;
      bool sample = (double)m * n * k > 2e9;
      unsigned checks = sample ? 4096 : (unsigned)(m * n);
      unsigned pick = 7;
      for (unsigned c = 0; c < checks; c++) {
         int i, j;
         if (sample) {
            pick = pick * 1664525u + 1013904223u;
            i = (pick >> 8) % m;
            pick = pick * 1664525u + 1013904223u;
            j = (pick >> 8) % n;
         } else {
            i = c / n;
            j = c % n;
         }
         double want = 0;
         for (int x = 0; x < k; x++)
            want += (double)element(pa, (size_t)i * k + x, half) *
                    element(pb, (size_t)x * n + j, half);
         bad += !close_enough(element(pd, (size_t)i * n + j, half), (float)want,
                              half ? 1e-2f : 1e-3f);
      }
      total = checks;
   } else {
      printf("      dispatch: %s\n", mettle_error(ctx->dev));
   }
   report(ctx, name, bad, total);
   if (ran)
      printf("      %.3f ms, %.1f GFLOP/s\n", ms, 2.0 * m * n * k / ms / 1e6);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(d);
   mettle_buffer_destroy(b);
   mettle_buffer_destroy(a);
   mettle_pipeline_destroy(p);
}

static void
test_scan(struct context *ctx, size_t axis)
{
   const char *kernel = "contig_scan_inclusive_sum_int32_int32";
   const uint32_t rows = 16;
   char name[64];
   snprintf(name, sizeof(name), "cumsum int32 (%zu)", axis);

   struct mettle_pipeline *p = pipeline(ctx, kernel);
   if (!p)
      return;

   struct mettle_buffer *in = mettle_buffer_create(ctx->dev, rows * axis * 4);
   struct mettle_buffer *out = mettle_buffer_create(ctx->dev, rows * axis * 4);
   int32_t *pi = mettle_buffer_contents(in), *po = mettle_buffer_contents(out);

   unsigned seed = 6;
   for (size_t i = 0; i < rows * axis; i++)
      pi[i] = (int32_t)(lcg(&seed) * 1000.0f);

   const uint32_t per_simd = 4 * 32;
   uint32_t max = mettle_pipeline_max_threads(p);
   uint32_t threads = max;
   if (axis <= 4 * 1024)
      threads = (axis + per_simd - 1) / per_simd * 32;
   else if (axis <= 4 * 2048)
      threads = (axis / 2 + per_simd - 1) / per_simd * 32;
   if (threads > max)
      threads = max;

   struct mettle_commands *cmd = mettle_commands_create(ctx->dev);
   mettle_set_pipeline(cmd, p);
   mettle_set_buffer(cmd, in, 0, 0);
   mettle_set_buffer(cmd, out, 0, 1);
   uint64_t size = axis;
   mettle_set_bytes(cmd, &size, sizeof(size), 2);

   unsigned bad = rows * axis;
   if (mettle_dispatch_threadgroups(cmd, (struct mettle_size){1, rows, 1},
                                    (struct mettle_size){threads, 1, 1}) &&
       mettle_commit(cmd) && mettle_wait(cmd)) {
      bad = 0;
      for (uint32_t r = 0; r < rows; r++) {
         int32_t sum = 0;
         for (size_t i = 0; i < axis; i++) {
            sum += pi[r * axis + i];
            bad += po[r * axis + i] != sum;
         }
      }
   } else {
      printf("      dispatch: %s\n", mettle_error(ctx->dev));
   }
   report(ctx, name, bad, rows * axis);

   mettle_commands_destroy(cmd);
   mettle_buffer_destroy(out);
   mettle_buffer_destroy(in);
   mettle_pipeline_destroy(p);
}

int
main(int argc, char **argv)
{
   if (argc != 2) {
      fprintf(stderr, "usage: %s mlx.metallib\n", argv[0]);
      return 2;
   }

   size_t size;
   void *data = read_file(argv[1], &size);
   if (!data) {
      fprintf(stderr, "cannot read %s\n", argv[1]);
      return 1;
   }

   struct context ctx = {0};
   ctx.dev = mettle_device_create();
   if (!ctx.dev) {
      fprintf(stderr, "device: %s\n", mettle_error(NULL));
      return 1;
   }

   ctx.lib = mettle_library_create(ctx.dev, data, size);
   free(data);
   if (!ctx.lib) {
      fprintf(stderr, "library: %s\n", mettle_error(ctx.dev));
      return 1;
   }

   test_binary_add(&ctx);
   test_binary_add_half(&ctx);
   test_unary_exp(&ctx);
   test_softmax(&ctx, 1000);
   test_softmax(&ctx, 37);
   test_softmax(&ctx, 4096);
   test_scan(&ctx, 100);
   test_scan(&ctx, 4096);
   test_scan(&ctx, 6000);
   test_scan(&ctx, 50000);
   test_gemm(&ctx, 128, 128, 64, false);
   test_gemm(&ctx, 256, 192, 512, false);
   test_gemm(&ctx, 100, 70, 50, false);
   test_gemm(&ctx, 300, 129, 257, false);
   test_gemm(&ctx, 1024, 1024, 1024, false);
   test_gemm(&ctx, 2048, 2048, 2048, false);
   test_gemm(&ctx, 4096, 4096, 4096, false);
   test_gemm(&ctx, 128, 128, 64, true);
   test_gemm(&ctx, 300, 128, 256, true);
   test_gemm(&ctx, 256, 129, 257, true);
   test_gemm(&ctx, 300, 128, 257, true);
   test_gemm(&ctx, 100, 70, 50, true);
   test_gemm(&ctx, 128, 128, 17, true);
   test_gemm(&ctx, 2048, 2048, 2048, true);

   printf("%u passed, %u failed\n", ctx.passed, ctx.failed);

   mettle_library_destroy(ctx.lib);
   mettle_device_destroy(ctx.dev);
   return ctx.failed ? 1 : 0;
}
