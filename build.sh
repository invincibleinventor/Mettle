#!/bin/sh
set -eu

root=$(cd "$(dirname "$0")" && pwd)
mesa_url=${METTLE_MESA_URL:-https://github.com/aurora-silicon/mesa.git}
mesa_rev=${METTLE_MESA_REV:-932669a560f}
src=$root/build/mesa
out=$root/build/out

if [ ! -d "$src/.git" ]; then
   mkdir -p "$root/build"
   git clone --filter=blob:none --no-checkout "$mesa_url" "$src"
fi

if [ "$(git -C "$src" rev-parse HEAD 2>/dev/null)" != "$(git -C "$src" rev-parse "$mesa_rev^{commit}")" ]; then
   git -C "$src" checkout -q -f "$mesa_rev"
fi

ln -sfn "$root/air" "$src/src/compiler/air"
ln -sfn "$root" "$src/src/gallium/frontends/mettle"

grep -q "subdir('air')" "$src/src/compiler/meson.build" ||
   sed -i "/^subdir('spirv')$/a subdir('air')" "$src/src/compiler/meson.build"

grep -q "frontends/mettle" "$src/src/gallium/meson.build" ||
   printf "\nif with_gallium_asahi\n  subdir('frontends/mettle')\nendif\n" >> "$src/src/gallium/meson.build"

if [ ! -d "$out" ]; then
   meson setup "$out" "$src" \
      --buildtype=debugoptimized \
      -Dplatforms= \
      -Dgallium-drivers=asahi \
      -Dvulkan-drivers= \
      -Dglx=disabled \
      -Degl=disabled \
      -Dgbm=disabled \
      -Dgles1=disabled \
      -Dgles2=disabled \
      -Dopengl=false \
      -Dvideo-codecs= \
      -Dllvm=enabled \
      -Dshared-llvm=enabled \
      -Dmesa-clc=enabled \
      -Dprecomp-compiler=enabled
fi

ninja -C "$out" src/gallium/frontends/mettle/mettle-vecadd src/gallium/frontends/mettle/mettle-compile src/gallium/frontends/mettle/mettle-mlx-kernels src/gallium/frontends/mettle/mettle-msl src/compiler/air/air2nir src/gallium/frontends/mettle/libmettle.so

llvm-as "$root/tests/vecadd.ll" -o "$out/vecadd.bc"
python3 "$root/tools/metallib.py" -o "$out/vecadd.metallib" "vecadd=$out/vecadd.bc"

echo "$out/src/gallium/frontends/mettle/mettle-vecadd $out/vecadd.metallib"
