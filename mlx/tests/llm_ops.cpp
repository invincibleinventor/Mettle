/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>

#include "mlx/mlx.h"
#include "mlx/fast.h"

namespace mx = mlx::core;

static int failures = 0;

static void
run(const char *name, std::function<bool()> f)
{
   bool ok = false;
   std::string why;
   try {
      ok = f();
   } catch (const std::exception &e) {
      why = e.what();
   }
   std::printf("%-4s %s%s%s\n", ok ? "ok" : "FAIL", name, why.empty() ? "" : ": ", why.c_str());
   failures += !ok;
}

static bool
close(const mx::array &got, const mx::array &want, float tol)
{
   mx::array diff = mx::max(mx::abs(mx::subtract(mx::astype(got, mx::float32), mx::astype(want, mx::float32))));
   mx::eval(diff);
   float d = diff.item<float>();
   if (d > tol)
      std::printf("     max difference %g\n", d);
   return d <= tol;
}

int
main()
{
   mx::random::seed(3);
   mx::array table = mx::random::normal({1000, 64});
   mx::array ids = mx::array({5, 999, 0, 5, 17}, {5});

   run("embedding take", [&] {
      mx::array rows = mx::take(table, ids, 0);
      mx::eval(rows);
      return close(mx::slice(rows, {1, 0}, {2, 64}), mx::slice(table, {999, 0}, {1000, 64}), 0);
   });

   run("rms_norm", [&] {
      mx::array x = mx::random::normal({4, 512});
      mx::array w = mx::random::normal({512});
      mx::array got = mx::fast::rms_norm(x, w, 1e-5f);
      mx::array want = mx::multiply(mx::multiply(x, mx::rsqrt(mx::add(mx::mean(mx::square(x), -1, true), mx::array(1e-5f)))), w);
      return close(got, want, 1e-4f);
   });

   run("rope", [&] {
      mx::array x = mx::random::normal({1, 4, 8, 64});
      mx::array got = mx::fast::rope(x, 64, false, 10000.0f, 1.0f, 3);
      mx::eval(got);
      return got.shape(3) == 64;
   });

   run("4-bit quantized matmul (qmv)", [&] {
      mx::array w = mx::random::normal({1024, 512});
      auto q = mx::quantize(w, 64, 4);
      mx::array x = mx::random::normal({1, 512});
      mx::array got = mx::quantized_matmul(x, q[0], q[1], q[2], true, 64, 4);
      mx::array deq = mx::dequantize(q[0], q[1], q[2], 64, 4);
      mx::array want = mx::matmul(x, mx::transpose(deq));
      return close(got, want, 1e-2f);
   });

   run("4-bit quantized matmul (qmm)", [&] {
      mx::array w = mx::random::normal({1024, 512});
      auto q = mx::quantize(w, 64, 4);
      mx::array x = mx::random::normal({33, 512});
      mx::array got = mx::quantized_matmul(x, q[0], q[1], q[2], true, 64, 4);
      mx::array want = mx::matmul(x, mx::transpose(mx::dequantize(q[0], q[1], q[2], 64, 4)));
      return close(got, want, 2e-2f);
   });

   run("float16 matmul", [&] {
      mx::array a = mx::random::normal({64, 256});
      mx::array b = mx::random::normal({256, 96});
      mx::array got = mx::matmul(mx::astype(a, mx::float16), mx::astype(b, mx::float16));
      return close(got, mx::matmul(a, b), 0.25f);
   });

   run("sdpa decode", [&] {
      mx::array q = mx::random::normal({1, 8, 1, 64});
      mx::array k = mx::random::normal({1, 8, 100, 64});
      mx::array v = mx::random::normal({1, 8, 100, 64});
      float scale = 0.125f;
      mx::array got = mx::fast::scaled_dot_product_attention(q, k, v, scale, -1, "");
      mx::array s = mx::softmax(mx::multiply(mx::matmul(q, mx::swapaxes(k, -1, -2)), mx::array(scale)), -1);
      return close(got, mx::matmul(s, v), 1e-4f);
   });

   run("sdpa prefill causal", [&] {
      mx::array q = mx::random::normal({1, 8, 37, 64});
      mx::array k = mx::random::normal({1, 8, 37, 64});
      mx::array v = mx::random::normal({1, 8, 37, 64});
      float scale = 0.125f;
      mx::array got = mx::fast::scaled_dot_product_attention(q, k, v, scale, -1, "causal");
      mx::array mask = mx::triu(mx::full({37, 37}, -INFINITY), 1);
      mx::array s = mx::softmax(mx::add(mx::multiply(mx::matmul(q, mx::swapaxes(k, -1, -2)), mx::array(scale)), mask), -1);
      return close(got, mx::matmul(s, v), 1e-3f);
   });

   run("silu and argmax", [&] {
      mx::array x = mx::random::normal({4, 3000});
      mx::array y = mx::multiply(x, mx::sigmoid(x));
      mx::array a = mx::argmax(y, -1);
      mx::eval(a);
      return a.size() == 4;
   });

   run("categorical sample", [&] {
      mx::array logits = mx::random::normal({1, 32000});
      mx::array s = mx::random::categorical(logits);
      mx::eval(s);
      return s.item<uint32_t>() < 32000;
   });

   run("concatenate kv cache", [&] {
      mx::array a = mx::zeros({1, 8, 10, 64});
      mx::array b = mx::ones({1, 8, 1, 64});
      mx::array c = mx::concatenate({a, b}, 2);
      mx::array cache = mx::zeros({1, 8, 256, 64});
      cache = mx::slice_update(cache, b, {0, 0, 10, 0}, {1, 8, 11, 64});
      return close(mx::sum(c), mx::sum(cache), 0);
   });

   std::printf("%s\n", failures ? "FAILED" : "all passed");
   return failures != 0;
}
