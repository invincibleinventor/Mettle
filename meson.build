# Copyright © 2026 invincibleinventor
# SPDX-License-Identifier: MIT

inc_mettle = include_directories('include')

mettle_deps = [
  idep_air, idep_nir, idep_mesautil, idep_xmlconfig, dep_libdrm,
  idep_agx_pack, idep_libagx, idep_libagx_shaders_h,
]

libmettle = static_library(
  'mettle',
  files('src/mettle.c'),
  include_directories : [
    inc_mettle, inc_include, inc_src, inc_gallium, inc_gallium_aux,
    inc_gallium_drivers, inc_gallium_winsys,
  ],
  dependencies : mettle_deps,
  build_by_default : false,
)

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
