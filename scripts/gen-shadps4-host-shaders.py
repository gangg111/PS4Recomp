# SPDX-License-Identifier: GPL-2.0-or-later
"""Compiles the shadps4-video host shaders to C++ headers with glslc (the NDK ships one in
shader-tools/<host>), with the list and defines of src/video_core/host_shaders/CMakeLists.txt.
Each header is `const uint32_t NAME[] = {...};` with the SPIR-V words, as shadPS4 generates them.

Usage: gen-shadps4-host-shaders.py <3rdparty/shadps4-video/src> <glslc> <out include dir>"""
import os
import struct
import subprocess
import sys

src, glslc, out = sys.argv[1:4]
hs = os.path.join(src, 'video_core', 'host_shaders')
dst = os.path.join(out, 'video_core', 'host_shaders')
os.makedirs(dst, exist_ok=True)
jobs = [
    ('color_to_ms_depth.frag', 'color_to_ms_depth_frag', []),
    ('ms_image_blit.frag', 'ms_image_blit_frag', []),
    ('ms_image_blit.frag', 'ms_image_blit_msaa_frag', ['SRC_MSAA=1']),
    ('fault_buffer_process.comp', 'fault_buffer_process_comp', []),
    ('fs_tri.vert', 'fs_tri_vert', []),
    ('fsr.comp', 'fsr_easu_comp', ['SAMPLE_EASU=1']),
    ('fsr.comp', 'fsr_rcas_comp', ['SAMPLE_RCAS=1']),
    ('post_process.frag', 'post_process_frag', []),
]
for bpp in (8, 16, 32, 64, 96, 128):
    jobs.append(('tiling.comp', f'tiling_micro_{bpp}_comp', [f'BITS_PER_PIXEL={bpp}', 'IS_MACRO_TILED=0']))
    jobs.append(('tiling.comp', f'tiling_macro_{bpp}_comp', [f'BITS_PER_PIXEL={bpp}', 'IS_MACRO_TILED=1']))
for fn, name, defs in jobs:
    spv = os.path.join(dst, name + '.spv')
    cmd = [glslc, '--target-env=vulkan1.3', '-o', spv, os.path.join(hs, fn)] + ['-D' + d for d in defs]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{name}: {r.stderr}')
    data = open(spv, 'rb').read()
    os.remove(spv)
    words = struct.unpack(f'<{len(data) // 4}I', data)
    body = ',\n'.join(', '.join(f'0x{w:08x}' for w in words[i:i + 8]) for i in range(0, len(words), 8))
    with open(os.path.join(dst, name + '.h'), 'w', newline='\n') as f:
        f.write(f'#pragma once\n#include <cstdint>\nconst uint32_t {name.upper()}[] = {{\n{body}\n}};\n')
    print(name, len(words))
