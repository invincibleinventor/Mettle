# Copyright © 2026 invincibleinventor
# SPDX-License-Identifier: MIT

project(
  'mettle-metal',
  ['c', 'objc'],
  version : '0.1.0',
  license : 'MIT',
  default_options : ['buildtype=debugoptimized', 'warning_level=2'],
)

mettle_root = get_option('mettle_build')

dep_objc = dependency('libobjc')
dep_threads = dependency('threads')
dep_mettle = declare_dependency(
  include_directories : include_directories('../include'),
  link_args : ['-L' + mettle_root, '-lmettle', '-Wl,-rpath,' + mettle_root],
)

objc_args = [
  '-fobjc-runtime=gnustep-2.2',
  '-fblocks',
  '-fno-objc-arc',
  '-Wno-objc-root-class',
  '-Wno-unused-parameter',
]

libmetal = shared_library(
  'Metal',
  files('src/foundation.m', 'src/device.m', 'src/commands.m'),
  objc_args : objc_args,
  dependencies : [dep_objc, dep_threads, dep_mettle],
  install : true,
)

install_subdir('include', install_dir : get_option('includedir') / 'mettle', strip_directory : true)

metal_cpp = get_option('metal_cpp')
if metal_cpp != ''
  add_languages('cpp', native : false)
  executable(
    'metal-cpp-test',
    files('tests/metal_cpp.cpp'),
    cpp_args : ['-std=c++17', '-fblocks', '-D__arm64__=1', '-include', 'math.h'],
    include_directories : include_directories('include', metal_cpp, is_system : true),
    link_with : libmetal,
    dependencies : [dep_objc],
  )
endif
