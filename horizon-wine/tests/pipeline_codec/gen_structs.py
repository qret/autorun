#!/usr/bin/env python3
"""Writes dlls/win32u/nx_pipeline_structs.h: the field lists the pipeline codec
(nx_pipeline_codec.c) copies structures by.

A structure whose members after sType/pNext are all plain values (no pointer,
no handle) is copied member by member, never as raw bytes: padding a game left
uninitialised would make the same state hash differently every run.

Two sources, both Wine's own, as the codec builds against them:
  include/wine/vulkan.h            -- the structures and their members
  dlls/winevulkan/vulkan_thunks.c  -- which structures winevulkan passes in a
                                      VkDeviceCreateInfo chain to the host
                                      (convert_VkDeviceCreateInfo_win64_to_host):
                                      the only ones win32u can see there.

Usage: gen_structs.py [root] [--check]
"""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith('--') else Path(__file__).resolve().parents[3]
check = '--check' in sys.argv
header = (root / 'include/wine/vulkan.h').read_text()
thunks = (root / 'dlls/winevulkan/vulkan_thunks.c').read_text()
out_path = root / 'dlls/win32u/nx_pipeline_structs.h'

SCALARS = {'uint8_t', 'int8_t', 'uint16_t', 'int16_t', 'uint32_t', 'int32_t', 'uint64_t', 'int64_t',
           'float', 'double', 'size_t', 'char', 'VkBool32', 'VkDeviceSize', 'VkDeviceAddress',
           'VkSampleMask', 'VkFlags', 'VkFlags64'}
handles = set(re.findall(r'^VK_DEFINE(?:_NON_DISPATCHABLE)?_HANDLE\((\w+)\)', header, re.M))
for m in re.finditer(r'^typedef enum (\w+)', header, re.M):
    SCALARS.add(m.group(1))
for m in re.finditer(r'^typedef (?:VkFlags|VkFlags64|uint32_t|uint64_t|int32_t) (\w+);', header, re.M):
    SCALARS.add(m.group(1))

aggregates = {}   # name -> (kind, [(type, name, array, pointer)])
member_re = re.compile(r'^\s*(?:const\s+)?(\w+)\s*(?:WINE_VK_ALIGN\(\d+\)\s*)?(\*?)\s*(?:const\b\s*)?(\*?)\s*(\w+)\s*(\[[^\]]+\])?\s*(:\s*\d+)?;\s*$')
for m in re.finditer(r'^typedef (struct|union) (\w+)\n\{\n(.*?)\n\} (\w+);', header, re.M | re.S):
    kind, name, body = m.group(1), m.group(2), m.group(3)
    members = []
    for line in body.split('\n'):
        mm = member_re.match(line)
        if not mm:
            members = None
            break
        mtype, p1, p2, mname, array, bits = mm.groups()
        members.append((mtype, mname, array, bool(p1 or p2), bool(bits)))
    aggregates[name] = (kind, members)
aliases = {}
for m in re.finditer(r'^typedef (\w+) ([\w, ]+);', header, re.M):
    for alias in m.group(2).split(','):
        aliases[alias.strip()] = m.group(1)
for alias, target in aliases.items():
    if target in aggregates and alias not in aggregates:
        aggregates[alias] = aggregates[target]


def flat_type(t, seen=()):
    if t in SCALARS:
        return True
    if t in handles or t not in aggregates or t in seen:
        return False
    kind, members = aggregates[t]
    if members is None:
        return False
    for mtype, mname, array, pointer, bits in members:
        if mname in ('sType', 'pNext'):
            return False          # a nested chained structure is not a plain value
        if pointer or bits or not flat_type(mtype, seen + (t,)):
            return False
    return True


def fields(t, prefix=''):
    """Member paths of a flat aggregate, nested structures opened up, unions whole."""
    kind, members = aggregates[t]
    result = []
    for mtype, mname, array, pointer, bits in members:
        if not prefix and mname in ('sType', 'pNext'):
            continue
        path = prefix + mname
        if mtype in aggregates and aggregates[mtype][0] == 'struct' and not array:
            result += fields(mtype, path + '.')
        else:
            result.append(path)
    return result


def chained_flat(t):
    """A structure of a pNext chain: sType, pNext, then plain members only."""
    if t not in aggregates or aggregates[t][1] is None:
        return False
    members = aggregates[t][1]
    if [m[1] for m in members[:2]] != ['sType', 'pNext']:
        return False
    return all(not p and not b and flat_type(mt) for mt, mn, a, p, b in members[2:])


def stype_of(t):
    """The sType enumerant of a structure, from the thunks' cases or by name."""
    m = re.search(r'case (VK_STRUCTURE_TYPE_\w+):\s*\{\s*\n\s*(?:const )?' + re.escape(t) + r' \*', thunks)
    return m.group(1) if m else None


# The VkDeviceCreateInfo chain, as winevulkan hands it to the host.
start = thunks.index('static void convert_VkDeviceCreateInfo_win64_to_host(')
end = thunks.index('\n}\n', start)
device = []
for m in re.finditer(r'case (VK_STRUCTURE_TYPE_\w+):\s*\{\s*\n\s*(\w+) \*out_ext', thunks[start:end]):
    stype, t = m.groups()
    if chained_flat(t):
        device.append((stype, t))
device.sort()

# Pipeline, layout and sampler chains: the white list,
# checked against DXVK 3.1.1 and VKD3D-Proton 3.2's sources. Parent masks are
# the codec's NXP_IN_* (where the structure may appear).
PIPELINE_FLAT = [
    ('VkGraphicsPipelineLibraryCreateInfoEXT', 'NXP_IN_GFX'),
    ('VkPipelineRobustnessCreateInfo', 'NXP_IN_GFX | NXP_IN_COMPUTE | NXP_IN_STAGE'),
    ('VkPipelineShaderStageRequiredSubgroupSizeCreateInfo', 'NXP_IN_STAGE'),
    ('VkPipelineRasterizationDepthClipStateCreateInfoEXT', 'NXP_IN_RS'),
    ('VkPipelineRasterizationStateStreamCreateInfoEXT', 'NXP_IN_RS'),
    ('VkPipelineRasterizationConservativeStateCreateInfoEXT', 'NXP_IN_RS'),
    ('VkPipelineRasterizationProvokingVertexStateCreateInfoEXT', 'NXP_IN_RS'),
    ('VkPipelineRasterizationLineStateCreateInfo', 'NXP_IN_RS'),
    ('VkDepthBiasRepresentationInfoEXT', 'NXP_IN_RS'),
    ('VkPipelineTessellationDomainOriginStateCreateInfo', 'NXP_IN_TS'),
    ('VkPipelineViewportDepthClipControlCreateInfoEXT', 'NXP_IN_VP'),
    ('VkSamplerReductionModeCreateInfo', 'NXP_IN_SAMPLER'),
    ('VkSamplerCustomBorderColorCreateInfoEXT', 'NXP_IN_SAMPLER'),
    ('VkSamplerBorderColorComponentMappingCreateInfoEXT', 'NXP_IN_SAMPLER'),
]
# Plain structures the codec copies inside its own encoders (no chain of their own).
CORE = [
    'VkSamplerCreateInfo', 'VkPipelineInputAssemblyStateCreateInfo', 'VkPipelineTessellationStateCreateInfo',
    'VkPipelineRasterizationStateCreateInfo', 'VkPipelineDepthStencilStateCreateInfo',
    'VkVertexInputBindingDescription', 'VkVertexInputAttributeDescription', 'VkVertexInputBindingDivisorDescription',
    'VkViewport', 'VkRect2D', 'VkPipelineColorBlendAttachmentState', 'VkPushConstantRange',
    'VkSpecializationMapEntry', 'VkPhysicalDeviceFeatures', 'VkSampleLocationEXT', 'VkExtent2D',
]
STYPE_BY_NAME = {
    'VkPipelineShaderStageRequiredSubgroupSizeCreateInfo': 'VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO',
}


def enumerant(t):
    s = STYPE_BY_NAME.get(t) or stype_of(t)
    if s:
        return s
    # VkPipelineRasterizationLineStateCreateInfo -> VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO
    name = re.sub(r'(EXT|KHR|NV|AMD)$', r'_\1', t[2:])
    name = re.sub(r'([a-z0-9])([A-Z])', r'\1_\2', name).upper()
    s = 'VK_STRUCTURE_TYPE_' + name
    if not re.search(r'\b' + s + r' = ', header):
        raise SystemExit(f'gen_structs: no sType for {t} ({s})')
    return s


lines = ['/* Generated by horizon-wine/tests/pipeline_codec/gen_structs.py from Wine\'s',
         ' * include/wine/vulkan.h and dlls/winevulkan/vulkan_thunks.c -- DO NOT EDIT.',
         ' * Field lists of the plain structures nx_pipeline_codec.c copies member by',
         ' * member (never padding). Included by that file only. */',
         '',
         '#define NXP_FIELD( type, member ) { offsetof(type, member), sizeof(((type *)0)->member) }',
         '']
emitted = set()


def emit(t):
    if t in emitted:
        return
    emitted.add(t)
    if not (chained_flat(t) or flat_type(t)):
        raise SystemExit(f'gen_structs: {t} is not a plain structure')
    body = ', '.join(f'NXP_FIELD( {t}, {f} )' for f in fields(t))
    lines.append(f'static const struct nxp_field nxp_fields_{t}[] = {{ {body} }};')


for t in CORE:
    emit(t)
for t, parents in PIPELINE_FLAT:
    if not chained_flat(t):
        raise SystemExit(f'gen_structs: {t} is not a plain chained structure')
    emit(t)
for stype, t in device:
    emit(t)
lines.append('')
lines.append('#define NXP_FIELDS( type ) nxp_fields_##type, sizeof(nxp_fields_##type) / sizeof(struct nxp_field)')
lines.append('')
lines.append('/* Chained structures of pipelines, layouts and samplers copied as they are. */')
lines.append('static const struct nxp_flat nxp_pipeline_flat[] =')
lines.append('{')
for t, parents in PIPELINE_FLAT:
    lines.append(f'    {{ {enumerant(t)}, sizeof({t}), {parents}, NXP_FIELDS( {t} ) }},')
lines.append('};')
lines.append('')
lines.append(f'/* The {len(device)} plain structures winevulkan passes in a VkDeviceCreateInfo chain:')
lines.append(' * features and a few settings. The others (device groups, private data,')
lines.append(' * callbacks) carry pointers and do not change what NVK compiles. */')
lines.append('static const struct nxp_flat nxp_device_flat[] =')
lines.append('{')
for stype, t in device:
    lines.append(f'    {{ {stype}, sizeof({t}), NXP_IN_DEVICE, NXP_FIELDS( {t} ) }},')
lines.append('};')
text = '\n'.join(lines) + '\n'

if check:
    if not out_path.exists() or out_path.read_text() != text:
        raise SystemExit('gen_structs: dlls/win32u/nx_pipeline_structs.h is not current; run gen_structs.py')
    print(f'gen_structs: current ({len(device)} device structures, {len(PIPELINE_FLAT)} pipeline ones)')
else:
    out_path.write_text(text)
    print(f'gen_structs: wrote {out_path} ({len(device)} device structures, {len(PIPELINE_FLAT)} pipeline ones)')
