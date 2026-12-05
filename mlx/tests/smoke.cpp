/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "mlx/mlx.h"

namespace mx = mlx::core;

static int failures = 0;

static void
check(const char *name, bool ok)
{
   std::printf("%-4s %s\n", ok ? "ok" : "FAIL", name);
   failures += !ok;
}

int
main()
{
   std::printf("device: %s\n", mx::default_device() == mx::Device::gpu ? "gpu" : "cpu");

   const int m = 257, k = 300, n = 129;
   std::vector<float> ha(m * k), hb(k * n);
   for (int i = 0; i < m * k; i++)
      ha[i] = std::sin(0.01f * i);
   for (int i = 0; i < k * n; i++)
      hb[i] = std::cos(0.02f * i);

   mx::array a(ha.data(), {m, k}, mx::float32);
   mx::array b(hb.data(), {k, n}, mx::float32);

   mx::array c = mx::matmul(a, b);
   mx::eval(c);
   const float *pc = c.data<float>();
   int bad = 0;
   for (int i = 0; i < m; i++) {
      for (int j = 0; j < n; j++) {
         double want = 0;
         for (int x = 0; x < k; x++)
            want += (double)ha[i * k + x] * hb[x * n + j];
         bad += std::fabs(pc[i * n + j] - want) > 1e-3 * std::fmax(1.0, std::fabs(want));
      }
   }
   check("matmul 257x300 @ 300x129", bad == 0);

   mx::array s = mx::softmax(c, -1);
   mx::array total = mx::sum(s, -1);
   mx::eval(total);
   const float *pt = total.data<float>();
   bad = 0;
   for (int i = 0; i < m; i++)
      bad += std::fabs(pt[i] - 1.0f) > 1e-4f;
   check("softmax rows sum to one", bad == 0);

   mx::array e = mx::exp(mx::multiply(a, mx::array(0.5f)));
   mx::array mean = mx::mean(e);
   mx::eval(mean);
   double want = 0;
   for (float v : ha)
      want += std::exp(0.5f * v);
   want /= ha.size();
   check("mean(exp(0.5 a))", std::fabs(mean.item<float>() - want) < 1e-4 * want);

   mx::array big = mx::ones({2048, 2048});
   mx::array prod = mx::matmul(big, big);
   mx::eval(prod);
   auto t0 = std::chrono::steady_clock::now();
   for (int i = 0; i < 10; i++) {
      prod = mx::matmul(big, prod);
      prod = mx::multiply(prod, mx::array(1.0f / 2048));
   }
   mx::eval(prod);
   double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
   check("chained 2048 matmuls stay at one", std::fabs(prod.data<float>()[12345] - 2048.0f) < 1e-2f);
   std::printf("     10 x 2048^3 matmul: %.1f ms, %.0f GFLOP/s\n", ms,
               10 * 2.0 * 2048.0 * 2048 * 2048 / ms / 1e6);

   std::printf("%s\n", failures ? "FAILED" : "all passed");
   return failures != 0;
}
