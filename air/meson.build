# Copyright © 2026 Darwin on redwood contributors
# SPDX-License-Identifier: MIT

libair = static_library(
  'air',
  files(
    'air_bitcode.c',
    'air_intrinsics.c',
    'air_layout.c',
    'air_metallib.c',
    'air_module.c',
    'air_print.c',
    'air_to_nir.c',
  ),
  include_directories : [inc_include, inc_src],
  c_args : [no_override_init_args],
  gnu_symbol_visibility : 'hidden',
  dependencies : [idep_nir, idep_mesautil],
  build_by_default : false,
)

idep_air = declare_dependency(
  dependencies : [idep_nir, idep_mesautil],
  link_with : libair,
  include_directories : include_directories('.'),
)

air2nir = executable(
  'air2nir',
  files('air2nir.c'),
  dependencies : [dep_m, idep_air],
  include_directories : [inc_include, inc_src],
  build_by_default : false,
  install : false,
)
