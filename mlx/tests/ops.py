# Copyright © 2026 invincibleinventor
# SPDX-License-Identifier: MIT

import sys

import mlx.core as mx

failures = 0


def check(name, ok):
    global failures
    print(("ok   " if ok else "FAIL ") + name)
    failures += not ok


def close(a, b, tol):
    a = a.astype(mx.float32)
    b = b.astype(mx.float32)
    return (mx.abs(a - b).max() / mx.maximum(mx.abs(b).max(), 1e-6)).item() < tol


mx.random.seed(0)
check("gpu is the default device", mx.default_device() == mx.gpu and mx.metal.is_available())

a = mx.random.normal((300, 257))
b = mx.random.normal((257, 129))
ref = a @ b
check("float16 matmul", close(a.astype(mx.float16) @ b.astype(mx.float16), ref, 1e-2))
check("bfloat16 matmul", close(a.astype(mx.bfloat16) @ b.astype(mx.bfloat16), ref, 2e-2))

x = mx.array([1.5, 2.25, -3.0, 100.0, 1e-3])
y = mx.array([0.5, -2.0, 4.0, 3.0, 7.0])
fused = mx.compile(lambda p, q: mx.sigmoid(p) * p * q + 1.5)
for dtype, tol in ((mx.float16, 1e-2), (mx.bfloat16, 2e-2)):
    check(f"fused {dtype}", close(fused(x.astype(dtype), y.astype(dtype)), fused(x, y), tol))

chain = mx.compile(lambda p: (p.astype(mx.float16) * 2).astype(mx.bfloat16).astype(mx.int32))
check("half to bfloat cast in a fused kernel", chain(x.astype(mx.bfloat16)).tolist() == [3, 4, -6, 200, 0])

kernel = mx.fast.metal_kernel(
    name="casts",
    input_names=["a"],
    output_names=["out"],
    source="""
        uint i = thread_position_in_grid.x;
        half h = static_cast<half>(a[i]);
        bfloat b = static_cast<bfloat>(h);
        bfloat4 v = bfloat4(half4(h, -h, h * 2, 0));
        out[i * 3 + 0] = static_cast<float>(b);
        out[i * 3 + 1] = static_cast<float>(static_cast<half>(b));
        out[i * 3 + 2] = static_cast<float>(v.z);
    """,
)
values = mx.array([1.5, -2.75, 100.25])
out = kernel(
    inputs=[values],
    grid=(3, 1, 1),
    threadgroup=(3, 1, 1),
    output_shapes=[(9,)],
    output_dtypes=[mx.float32],
)[0]
check("half and bfloat casts in source kernels", out.tolist() == [1.5, 1.5, 3.0, -2.75, -2.75, -5.5, 100.0, 100.0, 200.0])

h = mx.array([1.0, -1.0, 0.5, 2.0])
want = mx.array([0.88137359, -0.88137359, 0.54930614, 1.31695790])
for dtype, tol in ((mx.float32, 1e-6), (mx.float16, 1e-3), (mx.bfloat16, 1e-2)):
    x = h.astype(dtype)
    got = mx.concatenate([mx.arcsinh(x[:2]), mx.arctanh(x[2:3]), mx.arccosh(x[3:])])
    check(f"inverse hyperbolic {dtype}", close(got, want, tol))

table = mx.random.normal((1000, 64))
ids = mx.array([3, 999, 0, 3, 517])
check("embedding lookup", mx.array_equal(table[ids], mx.stack([table[i] for i in ids.tolist()])))

w = mx.random.normal((256, 512))
v = mx.random.normal((4, 512))
for mode in ("affine", "mxfp4", "mxfp8", "nvfp4"):
    wq, *rest = mx.quantize(w, mode=mode)
    product = mx.quantized_matmul(v, wq, *rest, transpose=True, mode=mode)
    check(f"{mode} quantized matmul", close(product, v @ mx.dequantize(wq, *rest, mode=mode).T, 1e-4))

for bits in (2, 3, 4, 5, 6, 8):
    for rows, k in ((4, 512), (1, 512), (1, 448)):
        wk, x = w[:, :k], v[:rows, :k]
        wq, scales, biases = mx.quantize(wk, bits=bits)
        product = mx.quantized_matmul(x, wq, scales, biases, transpose=True, bits=bits)
        want = x @ mx.dequantize(wq, scales, biases, bits=bits).T
        check(f"{bits}-bit quantized matmul {rows}x{k}", close(product, want, 1e-4))

sys.exit(1 if failures else 0)
