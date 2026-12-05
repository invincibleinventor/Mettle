# Mettle

METAL for Linux on Silicon.

Mettle is a native Metal implementation for Apple Silicon machines running
Linux (Asahi, Aurora, Omarchy). Metal calls go straight to Mesa's Apple GPU
driver, and Metal shaders (AIR) are compiled to AGX machine code through NIR.
There is no Vulkan or other API layer in between.

## Status

Early. Compute kernels with device and constant buffers run on the GPU.

| Area | State |
| --- | --- |
| Device, buffers, command submission | working |
| metallib loading, AIR to NIR | working for simple kernels |
| Compute pipelines | working |
| Textures, samplers, threadgroup memory | not started |
| Render pipelines | not started |
| Objective-C Metal API | not started |

## Building

Mettle builds inside a Mesa tree. `build.sh` fetches the Mesa revision it
targets, links Mettle into it and builds the tests.

Arch Linux ARM packages needed:

    meson ninja python-mako python-yaml python-ply python-packaging
    clang llvm libclc spirv-llvm-translator spirv-tools glslang libdrm

Then:

    ./build.sh
    build/out/src/gallium/frontends/mettle/mettle-vecadd build/out/vecadd.metallib

## Layout

    include/   public C API
    src/       runtime over Gallium and the Asahi driver
    air/       AIR (Metal shader bitcode) to NIR
    tests/     kernels and test programs
    tools/     metallib packer

## License

MIT. See LICENSE and NOTICE.
