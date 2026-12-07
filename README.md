# Mettle

Metal for Linux on Apple Silicon.

Mettle implements Apple's Metal compute API on Apple Silicon Macs running
Linux. Metal shaders, either compiled `.metallib` files or Metal Shading
Language source compiled at run time, are translated to NIR and compiled by
Mesa's Apple GPU compiler, then submitted straight to the kernel's GPU driver.
There is no Vulkan or OpenGL layer underneath and no macOS code.

It runs unmodified programs written against Apple's
[metal-cpp](https://developer.apple.com/metal/cpp/), and it runs
[MLX](https://github.com/ml-explore/mlx), Apple's machine learning framework,
with a small build patch. That is enough for
[mlx-lm](https://github.com/ml-explore/mlx-lm) to run language models on the
Mac's GPU under Linux.

Mettle is experimental. It has been tested on one machine, an M4 Pro.

## Numbers

MacBook Pro 14" (M4 Pro, 16-core GPU), Aurora Silicon Linux, on battery,
7 December 2026.

| Workload | Result |
| --- | --- |
| Qwen2.5 7B Instruct 4-bit, generation | 51 tokens/s |
| Qwen2.5 7B Instruct 4-bit, 77-token prompt | 154 tokens/s |
| Qwen2.5 0.5B Instruct 4-bit, generation | 220 tokens/s |
| Qwen2.5 0.5B Instruct 4-bit, 77-token prompt | 740–960 tokens/s |
| MLX matrix multiply, 4096³, f32 / f16 / bf16 | 4.7–4.9 TFLOP/s each |
| MLX kernels in `mlx.metallib` that translate | 17,816 of 17,915 (99.4%) |

Generating a token reads every weight once. The 7B model's weights are
4.28 GB, so 51 tokens/s is about 219 GB/s, or 80% of the M4 Pro's rated
273 GB/s memory bandwidth. The same models on macOS on this machine have not
been measured yet.

The first run of a model is slower, about 45 tokens/s on that prompt, because
MLX compiles some kernels from Metal source on first use. The results are kept
in Mesa's shader cache (under `~/.cache/mesa_shader_cache`), so later runs
skip that step.

## What works

- Devices, buffers, compute pipelines, function constants, threadgroup memory
- SIMD-group functions and `simdgroup_matrix`, on the GPU's matrix hardware
- Command queues and buffers, shared events, completion handlers
- `newLibraryWithSource`: Metal Shading Language compiled at run time through clang
- The Objective-C Metal API that metal-cpp calls, on libobjc2
- MLX from Python and C++, including `mx.compile`, custom Metal kernels, and
  2- to 8-bit quantized models

Not yet: textures, samplers, render pipelines, indirect command buffers. Of
MLX's kernels, min and max over complex numbers, `gated_delta_fused_chunk`,
`argmax` over bool and uint8, and the fences MLX uses to synchronise with the
CPU do not translate yet.

## Hardware

Mettle needs the Apple GPU kernel driver: `asahi` (Asahi Linux kernels) or
`aurora` (Aurora Silicon kernels). It carries its own copy of the Mesa driver
it was built against, so the system's Mesa version does not matter.

Tested on the M4 Pro only. That Mesa driver also covers M1, M2, M3 and M5
GPUs, and Mettle handles the differences between them, but none of them has
been tested yet. Reports are welcome.

## Building

Install the build dependencies. On Arch Linux ARM:

    sudo pacman -S --needed clang llvm libclc spirv-llvm-translator spirv-tools \
        glslang meson ninja cmake patch libdrm zstd expat python-build \
        python-installer python-setuptools python-wheel python-mako python-yaml \
        python-ply python-packaging python-typing_extensions

Other distributions need the same tools under their own package names. Then:

    bin/build
    bin/test

`bin/build` downloads the sources pinned in `bin/sources`, checks their
SHA-256 sums, and builds everything into `build/stage`. Nothing is installed
on the system. `bin/run` runs a command against that staged build:

    bin/run python3 -c "import mlx.core as mx; print(mx.default_device())"

To install under `/usr`, run `sudo bin/install`. Set `PREFIX` before
`bin/build` to install somewhere else, `DESTDIR` to stage the install for
packaging, and `METTLE_DOWNLOADS` to build from sources you already fetched.

## Running a language model

    python -m venv ~/.venvs/mlx
    ~/.venvs/mlx/bin/pip install --no-deps mlx-lm
    ~/.venvs/mlx/bin/pip install numpy transformers sentencepiece protobuf jinja2 pyyaml
    bin/run ~/.venvs/mlx/bin/python -m mlx_lm generate \
        --model mlx-community/Qwen2.5-7B-Instruct-4bit \
        --prompt "Why is the sky blue?"

`--no-deps` keeps pip from replacing Mettle's MLX with the macOS one. After
`sudo bin/install`, use `--system-site-packages` for the venv and drop
`bin/run`.

## Using Metal from C++

    clang++ -std=c++17 app.cpp $(pkg-config --cflags --libs metal) -I path/to/metal-cpp

## How it works

A program's Metal calls go through `libMetal.so`, an Objective-C
implementation of the Metal API, to `libmettle.so`, which drives Mesa's Apple
GPU driver directly. GPU programs are read from AIR, the LLVM bitcode Apple's
compiler produces, translated to NIR, adjusted by Mettle's own passes, and
compiled to machine code by Mesa's Apple GPU compiler.

    air/       Apple's shader bitcode (AIR) to NIR
    src/       the runtime on Mesa's Apple GPU driver, and the MSL compiler
    msl/       the Metal standard library headers the MSL compiler uses
    metal/     libMetal.so, the Objective-C Metal API
    mesa/      fixes to Mesa, applied when it is built
    mlx/       the MLX build patch and MLX tests
    tests/     kernels and test programs
    bin/       build, test, install and run scripts

## Credits

`air/` is the AIR front end of the
[hackios userland](https://github.com/oosexgang/hackios-xnu-userland), as
carried in [Chlorophyll](https://github.com/ry-diffusion/Chlorophyll), which ran
Metal over Mesa on a Qualcomm Adreno GPU. Mettle trims it to compute and
extends it for Apple's GPU and MLX.

Mettle stands on Mesa's Apple GPU driver and compiler, written by the
[Asahi Linux](https://asahilinux.org) developers, through the
[Aurora Silicon](https://github.com/aurora-silicon/mesa) fork that adds M3,
M4 and M5 support, and on GNUstep's [libobjc2](https://github.com/gnustep/libobjc2).

## License

MIT. See LICENSE and NOTICE for the code Mettle builds on.
