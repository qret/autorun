#!/usr/bin/env python3
"""The recorded pipelines' codec: Vulkan create-infos
<-> bytes by a white list of structures.

1. nx_pipeline_structs.h is what gen_structs.py makes of Wine's vulkan.h and
   winevulkan's thunks now.
2. tests/pipeline_codec/codec_test.c against dlls/win32u/nx_pipeline_codec.c,
   under ASan and UBSan: round trip of every record type with the chains of
   DXVK 3.1.1 (GPL libraries, LTO, descriptor buffers, identifiers) and
   VKD3D-Proton 3.2 (mutable descriptors, subgroup sizes); padding left dirty
   gives the same key; garbage pointers where Vulkan says a member is
   ignored (dynamic viewports, rasterizer discard, GPL parts a library does
   not define, dynamic sample mask, blend attachments, colour write enables,
   sample locations, vertex input, formats without fragment output) are never
   read and give the clean create-info's key; unknown structures, handles and identifiers stop
   encoding with their reason; every payload cut, flipped and filled with
   noise is refused without a crash; the file scan stops at the first torn,
   bad-crc or out-of-sequence record.
3. The header's CRC32C instructions path (aarch64, the Switch's) under qemu,
   when the cross compiler and qemu are there.
4. Mutants of the codec, each of which must fail.
"""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
win32u = root / 'dlls/win32u'
here = root / 'horizon-wine/tests/pipeline_codec'
codec = (win32u / 'nx_pipeline_codec.c').read_text()
cc = os.environ.get('WINE_NX_HOST_CC', 'clang' if shutil.which('clang') else 'cc')

subprocess.run([sys.executable, str(here / 'gen_structs.py'), str(root), '--check'], check=True)

# The codec is win32u's: Wine's headers, no Mesa, zstd as the runtime links it.
assert '#include "wine/vulkan.h"' in codec
assert '#include <zstd.h>' in codec
for name in ('nx_pipeline.h', 'nx_pipeline_structs.h'):
    assert f'#include "{name}"' in codec, name


def build(directory, source, name):
    exe = directory / name
    (directory / 'nx_pipeline_codec.c').write_text(source)
    subprocess.run([cc, '-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-Wno-missing-field-initializers', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-D__SWITCH__', '-D_WIN64', '-DWINE_UNIX_LIB', '-D__WINESRC__',
                    '-I', str(directory), '-I', str(win32u), '-I', str(root / 'include'),
                    str(here / 'codec_test.c'), str(directory / 'nx_pipeline_codec.c'), '-lzstd', '-o', str(exe)],
                   check=True)
    return exe


def run(exe):
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)


with tempfile.TemporaryDirectory(prefix='wine-nx-pipeline-codec-') as d:
    directory = Path(d)
    exe = build(directory, codec, 'test')
    result = run(exe)
    sys.stdout.write(result.stdout)
    if result.returncode:
        sys.stderr.write(result.stderr)
        raise SystemExit('pipeline codec test failed')

    # The Switch's CRC32C: ARMv8 CRC instructions, the same values as the table.
    cross = shutil.which('aarch64-linux-gnu-gcc')
    qemu = shutil.which('qemu-aarch64-static') or shutil.which('qemu-aarch64')
    if cross and qemu:
        (directory / 'crc.c').write_text(r'''
#include <stdio.h>
#include "nx_pipeline.h"
int main(void) {
#if defined(__aarch64__) && !defined(__ARM_FEATURE_CRC32)
    return 3;
#endif
    unsigned char b[1000]; unsigned i, n;
    for (i = 0; i < sizeof(b); i++) b[i] = i * 31 + 7;
    if (nxp_crc32c(0, "123456789", 9) != 0xe3069283) return 1;
    for (n = 0; n < sizeof(b); n += 37) printf("%08x\n", nxp_crc32c(nxp_crc32c(0, b, n / 2), b + n / 2, n - n / 2));
    printf("%016llx\n", (unsigned long long)nxp_hash64(b, sizeof(b), 5));
    return 0; }
''')
        subprocess.run([cross, '-std=gnu11', '-O2', '-march=armv8-a+crc', '-static', '-I', str(win32u),
                        str(directory / 'crc.c'), '-o', str(directory / 'crc-arm')], check=True)
        subprocess.run([cc, '-std=gnu11', '-O2', '-I', str(win32u), str(directory / 'crc.c'),
                        '-o', str(directory / 'crc-host')], check=False)
        arm = subprocess.run([qemu, str(directory / 'crc-arm')], capture_output=True, text=True, timeout=60)
        host = subprocess.run([str(directory / 'crc-host')], capture_output=True, text=True, timeout=60)
        assert arm.returncode == 0, ('aarch64 crc32c', arm.returncode)
        assert arm.stdout == host.stdout and arm.stdout.count('\n') > 20, 'aarch64 crc32c differs from the table'
        print('pipeline codec: aarch64 CRC32C instructions agree with the table')
    else:
        print('pipeline codec: no aarch64 cross compiler or qemu, CRC32C instructions not run')

    mutants = {
        'FAIL_ON_PIPELINE_COMPILE_REQUIRED kept in the flags':
            ('#define NXP_FLAGS_DROPPED ((uint64_t)(VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT | \\',
             '#define NXP_FLAGS_DROPPED ((uint64_t)(0 | \\'),
        'creation feedback not dropped':
            ('return stype == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO ||',
             'return 0 &&'),
        'stage code taken as a chain structure':
            ('        return !!(in & NXP_IN_STAGE);', '        return 0;'),
        'a plain chained structure written without its members':
            ('            put_u32( e->buf, s->sType );\n            put_fields( e->buf, s, flat->fields, flat->count );',
             '            put_u32( e->buf, s->sType );'),
        'immutable samplers read for any descriptor type':
            ('int samplers = immutable_samplers( b->descriptorType ) && b->pImmutableSamplers',
             'int samplers = b->pImmutableSamplers'),
        'fast-linked pipelines recorded':
            ('if (*kind == NXP_PIPE_LINKED_FAST && !(e->ctx', 'if (0 && !(e->ctx'),
        'LTO not told from fast linking':
            ('? NXP_PIPE_LINKED_LTO : NXP_PIPE_LINKED_FAST', '? NXP_PIPE_LINKED_FAST : NXP_PIPE_LINKED_FAST'),
        'trailing bytes accepted':
            ('    if (!d.status && d.p != d.end) d.status = NXP_CORRUPT;\n    if (!d.status) *create_info = info;\n    return d.status;\n}\n\nint nxp_inspect',
             '    if (!d.status) *create_info = info;\n    return d.status;\n}\n\nint nxp_inspect'),
        'scan ignores the crc':
            ('            rec.crc32c != nxp_record_crc( &rec, payload ))', '            0)'),
        'scan ignores the sequence':
            ('if (rec.seq != seq || !rec.type', 'if (!rec.type'),
        'unknown handle written as key 0':
            ('    if (!key && !e->status)\n    {\n        e->status = NXP_UNKNOWN_HANDLE;',
             '    if (0)\n    {\n        e->status = NXP_UNKNOWN_HANDLE;'),
        'device features copied raw, padding included':
            ('            put_u32( out, s->sType );\n            put_fields( out, s, flat->fields, flat->count );',
             '            put_u32( out, s->sType );\n            put( out, (const char *)s + 16, flat->size - 16 );'),
        'an identifier stage decoded without its code':
            ('        if (d->ctx && (d->ctx->flags & NXP_DECODE_IDENTIFIERS) && !d->inspect)',
             '        if (!d->inspect)'),
        # What Vulkan lets be garbage: reading it crashes,
        # keeping it changes the key.
        'dynamic viewports read':
            ('u->viewports = u->vp && !(dyn & DYN_VIEWPORT);', 'u->viewports = u->vp;'),
        'dynamic viewport count kept':
            ('u->viewport_count = u->vp && !(dyn & DYN_VIEWPORT_COUNT);', 'u->viewport_count = u->vp;'),
        'dynamic scissors read':
            ('u->scissors = u->vp && !(dyn & DYN_SCISSOR);', 'u->scissors = u->vp;'),
        'states read under rasterizer discard':
            ('discard = u->rs && info->pRasterizationState->rasterizerDiscardEnable && !(dyn & DYN_DISCARD);',
             'discard = 0;'),
        'fragment parts of a complete pipeline kept under discard':
            ('if ((dyn & DYN_DISCARD) || !info->pRasterizationState || !info->pRasterizationState->rasterizerDiscardEnable)',
             'if (1)'),
        'library parts taken as a complete pipeline':
            ('if (gpl) u->parts = gpl->flags;', 'if (gpl) u->parts = 0xf;'),
        'library parts not taken at all':
            ('if (gpl) u->parts = gpl->flags;', 'if (0) u->parts = gpl->flags;'),
        'dynamic vertex input read':
            ('info->pVertexInputState && !(dyn & DYN_VERTEX_INPUT);', 'info->pVertexInputState;'),
        'tessellation state read without tessellation stages':
            ('(stages & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT));',
             '1;'),
        'blend state read without colour attachments':
            ('rendering && rendering->colorAttachmentCount;', '(rendering || 1);'),
        'dynamic sample mask read':
            ('u->sample_mask = u->ms && !(dyn & DYN_SAMPLE_MASK);', 'u->sample_mask = u->ms;'),
        'dynamic blend attachments read':
            ('u->cb_attachments = u->cb && (~dyn & (DYN_BLEND_ENABLE | DYN_BLEND_EQUATION | DYN_WRITE_MASK));',
             'u->cb_attachments = u->cb;'),
        'dynamic colour write enables read':
            ('u->color_write = !(dyn & DYN_COLOR_WRITE);', 'u->color_write = 1;'),
        'dynamic sample locations read':
            ('u->sample_locations = !(dyn & DYN_SAMPLE_LOCATIONS);', 'u->sample_locations = 1;'),
        'sample locations read when off':
            ('(!m->sampleLocationsEnable && !e->gfx->sample_locations_enable_dynamic)))', '0))'),
        'attachment formats read without fragment output':
            ('u->formats = !!(u->parts & GPL_OUTPUT);', 'u->formats = 1;'),
        'stages read for a library without shader parts':
            ('u->stages = !library || (gpl && (gpl->flags & (GPL_PRE_RASTER | GPL_FRAGMENT)));', 'u->stages = 1;'),
        'layout read for a library without shader parts':
            ('u->layout = u->stages;', 'u->layout = 1;'),
        'render pass refused where it is ignored':
            ('if (use.render_pass && info->renderPass)', 'if (info->renderPass)'),
    }
    for name, (old, new) in mutants.items():
        assert codec.count(old) == 1, f'mutant did not apply: {name}'
        mutant = codec.replace(old, new)
        try:
            exe = build(directory, mutant, 'mutant')
        except subprocess.CalledProcessError:
            print(f'mutant fails as it should (build): {name}')
            continue
        result = run(exe)
        assert result.returncode != 0, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
print('check_pipeline_codec: ok')
