# Copyright 2026 Philip Meulengracht
# SPDX-License-Identifier: MIT

# The V3D device layer for Vali, and the graphics client bindings it calls.
#
# The bindings are generated from the contract files and the Gracht generator
# that the Vali SDK installs. The cross file names the SDK in the vali_sdk
# property (cmake/meson/vali-aarch64.ini in the Vali repository).

vali_sdk = meson.get_external_property('vali_sdk', '')
if vali_sdk == ''
  error('The V3D device layer for Vali needs the vali_sdk property in the cross file')
endif

vali_gracht_generator = files(vali_sdk / 'share/gracht/parser.py')
vali_protocols = vali_sdk / 'share/vali/protocols'

# The graphics contract: the client functions and the types they use.
v3d_vali_graphics_bindings = custom_target(
  'v3d_vali_graphics_bindings',
  input : files(vali_protocols / 'contracts/graphics.gr'),
  output : [
    'ctt_graphics_service.h',
    'ctt_graphics_service_client.h',
    'ctt_graphics_service_client.c',
  ],
  command : [
    prog_python, '-B', vali_gracht_generator, '--service', '@INPUT@',
    '--out', '@OUTDIR@', '--lang-c', '--client',
  ],
  depend_files : files(
    vali_protocols / 'contracts/graphics_types.gr',
    vali_protocols / 'types.gr',
  ),
)

# The V3D extension of the graphics contract: describe_gpu and submit_cl.
v3d_vali_graphics_v3d_bindings = custom_target(
  'v3d_vali_graphics_v3d_bindings',
  input : files(vali_protocols / 'contracts/graphics_v3d.gr'),
  output : [
    'ctt_graphics_v3d_service.h',
    'ctt_graphics_v3d_service_client.h',
    'ctt_graphics_v3d_service_client.c',
  ],
  command : [
    prog_python, '-B', vali_gracht_generator, '--service', '@INPUT@',
    '--out', '@OUTDIR@', '--lang-c', '--client',
  ],
  depend_files : files(
    vali_protocols / 'contracts/graphics_types.gr',
    vali_protocols / 'types.gr',
  ),
)

# Only the types of the process contract. os/convert/grants.h needs them to
# convert the view token the graphics service sends.
v3d_vali_process_types = custom_target(
  'v3d_vali_process_types',
  input : files(vali_protocols / 'process.gr'),
  output : 'sys_process_service.h',
  command : [
    prog_python, '-B', vali_gracht_generator, '--service', '@INPUT@',
    '--include', 'process', '--out', '@OUTDIR@', '--lang-c',
  ],
  depend_files : files(vali_protocols / 'types.gr'),
)

# The device manager's contract: the client functions and the event table
# the driver search registers (v3d_vali_discovery.c).
v3d_vali_device_bindings = custom_target(
  'v3d_vali_device_bindings',
  input : files(vali_protocols / 'device.gr'),
  output : [
    'sys_device_service.h',
    'sys_device_service_client.h',
    'sys_device_service_client.c',
  ],
  command : [
    prog_python, '-B', vali_gracht_generator, '--service', '@INPUT@',
    '--out', '@OUTDIR@', '--lang-c', '--client',
  ],
  depend_files : files(vali_protocols / 'types.gr'),
)

# The Gracht runtime of the SDK. The generated client functions and the Vali
# transport call it. A static library does not link it, so the dependency is
# passed on to whatever links the layer.
vali_gracht_library = vali_sdk / 'lib/gracht.dll.lib'
if not import('fs').is_file(vali_gracht_library)
  error('The V3D device layer for Vali needs @0@ in the SDK'.format(vali_gracht_library))
endif
dep_v3d_vali_gracht = declare_dependency(link_args : vali_gracht_library)

# Generated code. It has unused helper functions and parameters, which are not
# ours to change, so these warnings are off for this library only.
libv3d_vali_graphics_client = static_library(
  'v3d_vali_graphics_client',
  [v3d_vali_graphics_bindings, v3d_vali_graphics_v3d_bindings,
   v3d_vali_device_bindings, v3d_vali_process_types],
  c_args : cc.get_supported_arguments([
    '-Wno-unused-function', '-Wno-unused-parameter', '-Wno-sign-compare',
  ]),
  gnu_symbol_visibility : 'hidden',
  dependencies : dep_v3d_vali_gracht,
  build_by_default : false,
)

# The generated headers are written to the build directory of this folder.
inc_v3d_vali = include_directories('.')

files_v3d_vali = files(
  'v3d_vali_buffer.c',
  'v3d_vali_call.c',
  'v3d_vali_completion.c',
  'v3d_vali_convert.c',
  'v3d_vali_device.c',
  'v3d_vali_discovery.c',
  'v3d_vali_handles.c',
  'v3d_vali_ioctl.c',
  'v3d_vali_param.c',
  'v3d_vali_service.c',
  'v3d_vali_service_v3d.c',
  'v3d_vali_submit.c',
  'v3d_vali_sync_file.c',
  'v3d_vali_syncobj.c',
  'v3d_vali_transport.c',
)

# The headers the layer includes. Listing them as sources makes them exist
# before the layer is compiled.
files_v3d_vali_generated = [
  v3d_vali_graphics_bindings[0],
  v3d_vali_graphics_bindings[1],
  v3d_vali_graphics_v3d_bindings[0],
  v3d_vali_graphics_v3d_bindings[1],
  v3d_vali_device_bindings[0],
  v3d_vali_device_bindings[1],
  v3d_vali_process_types,
]
