# Copyright 2026 Philip Meulengracht
# SPDX-License-Identifier: MIT

libv3dwinsys = static_library(
  'v3dwinsys',
  files('v3d_vali_winsys.c'),
  include_directories : [
    inc_src, inc_include,
    inc_gallium, inc_gallium_aux, inc_gallium_drivers, inc_broadcom,
  ],
  gnu_symbol_visibility : 'hidden',
  dependencies : idep_mesautil,
)
