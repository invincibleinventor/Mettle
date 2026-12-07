# Copyright © 2026 invincibleinventor
# SPDX-License-Identifier: MIT

inc_mettle = include_directories('include')

mettle_deps = [
  idep_air, idep_nir, idep_mesautil, idep_xmlconfig, dep_libdrm,
  idep_agx_pack, idep_libagx, idep_libagx_shaders_h,
]

libmettle = static_library(
  'mettle',
  files('src/mettle.c', 'src/scratch.c', 'src/phis.c', 'src/widen.c', 'src/msl.c'),
  c_args : ['-DMETTLE_MSL_INCLUDE="@0@"'.format(
    get_option('prefix') / get_option('datadir') / 'mettle/msl/include')],
  include_directories : [
    inc_mettle, inc_include, inc_src, inc_gallium, inc_gallium_aux,
    inc_gallium_drivers, inc_gallium_winsys, inc_asahi, inc_virtio_gpu, inc_virtio_vdrm,
  ],
  dependencies : mettle_deps,
  build_by_default : false,
)

libmettle_shared = shared_library(
  'mettle',
  link_whole : libmettle,
  link_with : [
    libasahi, libasahiwinsys, libasahi_compiler, libasahi_lib,
    libasahi_layout, libasahi_decode, libgallium, libgalliumvl_stub,
  ],
  dependencies : [idep_air, idep_nir, idep_mesautil, idep_xmlconfig, dep_libdrm],
  link_args : ['-Wl,--version-script,' + meson.current_source_dir() / 'src/mettle.sym'],
  link_depends : files('src/mettle.sym'),
  version : '0.1.0',
  soversion : '0',
  build_by_default : false,
  install : true,
  install_tag : 'mettle',
)

install_headers('include/mettle.h', install_tag : 'mettle')
install_subdir('msl/include', install_dir : get_option('datadir') / 'mettle/msl',
               install_tag : 'mettle')

idep_mettle = declare_dependency(
  include_directories : inc_mettle,
  dependencies : mettle_deps,
  link_with : [
    libmettle, libasahi, libasahiwinsys, libasahi_compiler, libasahi_lib,
    libasahi_layout, libasahi_decode, libgallium, libgalliumvl_stub,
  ],
)

executable(
  'mettle-vecadd',
  files('tests/vecadd.c'),
  dependencies : idep_mettle,
  build_by_default : false,
)

executable(
  'mettle-compile',
  files('tests/compile_all.c'),
  dependencies : idep_mettle,
  build_by_default : false,
)

executable(
  'mettle-mlx-kernels',
  files('tests/mlx_kernels.c'),
  dependencies : [idep_mettle, dep_m],
  build_by_default : false,
)

executable(
  'mettle-msl',
  files('tests/msl_compile.c'),
  dependencies : [idep_mettle],
  build_by_default : false,
)
