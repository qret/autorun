#!/usr/bin/env python3
"""Our DXVK 3.1.1 patch (patches/dxvk-3.1.1, tools/build-dxvk.sh): smaller
copies of large static textures (d3d11.downscaleTextures) and a limit on
the memory allocator's chunks (dxvk.maxChunkSize), with Autorun's summary
line in the log.

The pure part of the downscaling, src/d3d11/d3d11_downscale.{h,cpp} as the
patch adds them, is built on the host with tests/dxvk_downscale.cpp and run:
which textures are picked, the box filter and sRGB, how the application's
mips and regions map to the smaller texture, the byte counts. Mutants of it
must fail the test. The rest of the patch, the device, context and allocator
code that needs DXVK's build, is read from the patch: each hook must be
there, and mutants of the patch text must fail these checks too.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
patches = sorted((hw / 'patches/dxvk-3.1.1').glob('*.patch'))
assert patches, 'no DXVK 3.1.1 patches'
patch = ''.join(p.read_text(encoding='utf-8') for p in patches)
test = (hw / 'tests/dxvk_downscale.cpp').read_text(encoding='utf-8')
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='dxvk-downscale-'))


def new_files(text):
    """The files the patch creates, path to content."""
    files = {}
    for block in re.split(r'(?m)^diff --git ', text)[1:]:
        path = re.match(r'a/(\S+) b/', block).group(1)
        if '\nnew file mode ' not in block.split('@@', 1)[0]:
            continue
        body = block.split('\n@@', 1)[1].split('\n', 1)[1]
        files[path] = ''.join(line[1:] + '\n' for line in body.split('\n') if line.startswith('+'))
    return files


def added(text, path):
    """The lines the patch adds to one file, as one text."""
    for block in re.split(r'(?m)^diff --git ', text)[1:]:
        if block.startswith(f'a/{path} '):
            return ''.join(line[1:] + '\n' for line in block.split('\n')
                           if line.startswith('+') and not line.startswith('+++'))
    raise AssertionError(f'the patch does not change {path}')


def run(name, header, source):
    tree = work / name
    tree.mkdir(parents=True)
    (tree / 'd3d11_downscale.h').write_text(header)
    (tree / 'd3d11_downscale.cpp').write_text(source)
    (tree / 'dxvk_downscale.cpp').write_text(test)
    build = subprocess.run([cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-I{tree}',
                            str(tree / 'dxvk_downscale.cpp'), str(tree / 'd3d11_downscale.cpp'),
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    if build.returncode:
        return build
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True, timeout=120)


def patch_checks(text):
    files = new_files(text)
    assert {'src/d3d11/d3d11_downscale.h', 'src/d3d11/d3d11_downscale.cpp',
            'src/dxvk/dxvk_autorun_stats.h', 'src/dxvk/dxvk_autorun_stats.cpp'} <= set(files), sorted(files)
    assert "  'd3d11_downscale.cpp',\n" in added(text, 'src/d3d11/meson.build')
    assert "  'dxvk_autorun_stats.cpp',\n" in added(text, 'src/dxvk/meson.build')
    # The options, read from dxvk.conf.
    assert 'config.getOption<int32_t>("d3d11.downscaleTextures", 0)' in added(text, 'src/d3d11/d3d11_options.cpp')
    assert 'std::clamp(config.getOption<int32_t>("d3d11.downscaleLevels", 1), 1, 4)' in added(text, 'src/d3d11/d3d11_options.cpp')
    assert 'config.getOption<int32_t> ("dxvk.maxChunkSize",' in added(text, 'src/dxvk/dxvk_options.cpp')
    # Texture creation: only with the option, the state kept, the smaller
    # data uploaded, the savings counted; the plain integers checked
    # against D3D11's values.
    device = added(text, 'src/d3d11/d3d11_device.cpp')
    assert 'if (unlikely(m_d3d11Options.downscaleTextures)) {\n' \
           '      initialData = DownscaleTexture2D(m_d3d11Options.downscaleTextures,' in device
    assert 'D3D11DownscaleMode mode = D3D11SelectDownscale(info, Threshold);' in device
    # As many mips dropped, or box passes, as D3D11DownscaleDropCount says.
    assert device.count('D3D11DownscaleDropCount(info, Threshold, MaxLevels);') == 2
    assert '      pDesc->Width    >>= dropped;\n      pDesc->Height   >>= dropped;\n' \
           '      pDesc->MipLevels -= dropped;\n      return pInitialData + dropped;' in device
    assert '    for (uint32_t i = 0; i < passes; i++) {\n      pDesc->Width  /= 2u;\n      pDesc->Height /= 2u;' in device
    assert '      src = pass.data();\n      srcPitch = size_t(pDesc->Width) * 4u;' in device
    assert 'm_d3d11Options.downscaleLevels, &desc,' in device
    assert '        common->SetDownscale(downscale);' in device
    assert 'DxvkAutorunStats::textureDownscaled(before - after);' in device
    assert '      m_initializer->InitTexture(texture->GetCommonTexture(), initialData);' in device
    assert device.count('static_assert(d3d11_downscale::') == 9
    # Views of a texture that lost mip 0 shift their mips.
    assert '            if (*mostDetailed >= dropped) {\n              *mostDetailed -= dropped;\n' in device
    assert '                *mipLevels = *mipLevels > lost ? *mipLevels - lost : 1u;' in device
    # Later writes go through the translation, each counted.
    context = added(text, 'src/d3d11/d3d11_context.cpp')
    assert 'if (unlikely(textureResource->IsDownscaled())) {\n        UpdateDownscaledTexture(' in context
    assert 'if (unlikely(dstTexture->IsDownscaled() || srcTexture->IsDownscaled())) {\n' \
           '        auto copy = CopyDownscaledSubresource(' in context
    assert 'if (unlikely(dstTexture->IsDownscaled() || srcTexture->IsDownscaled())) {\n' \
           '        CopyDownscaledResource(dstTexture, srcTexture);' in context
    assert context.count('DxvkAutorunStats::textureWrite(handled);') == 2
    # What D3D11 skips anyway (no such subresource, a region starting past
    # a texture, a box past it, resources of other descriptions) is neither
    # counted nor logged; a region reaching past the source is cut off.
    assert '        if (copy != D3D11DownscaledCopy::Ignored)\n' \
           '          DxvkAutorunStats::textureWrite(copy == D3D11DownscaledCopy::Copied);' in context
    assert context.count('return D3D11DownscaledCopy::Ignored;') == 2
    assert '     || DstX >= dstAppExtent.width || DstY >= dstAppExtent.height || DstZ >= dstAppExtent.depth)\n' \
           '      return D3D11DownscaledCopy::Ignored;' in context
    assert '      sx1 = std::min(pSrcBox->right,  sx1);' in context
    assert '    if (dstMip.scale != srcMip.scale)\n      return D3D11DownscaledCopy::Dropped;' in context
    assert '     || dstAppExtent.height != srcAppExtent.height)\n      return;\n' in context
    assert '    if (!pSrcData || !D3D11DownscaleMapMip(state, DstSubresource, &mip))\n      return;' in context
    assert '    if (pDstBox && (pDstBox->right > appExtent.width || pDstBox->bottom > appExtent.height || pDstBox->back > 1u))\n' \
           '      return;' in context
    assert 'D3D11DownscaleBox2x2(pSrcData, SrcRowPitch, data.data(), pitch, w, h,' in context
    assert '    } else if (mip.scale == 2u) {\n      // Texels of a halved mip' in context
    assert 'if (!s_downscaledWriteLogged[uint32_t(Kind)].exchange(true))' in context
    # CopyResource to a texture that dropped mips skips all of them.
    assert '      if (i < pDstTexture->GetDownscale().dropped\n' \
           '       && pDstTexture->GetDownscale().mode == D3D11DownscaleMode::DropMip' in context
    # The allocator: the limit a power of two from the smallest chunk, on
    # both pools and on the host-visible device-local path, which otherwise
    # takes chunks of up to 256 MB.
    memory = added(text, 'src/dxvk/dxvk_memory.cpp')
    assert '      m_maxChunkSize = DxvkMemoryPool::MinChunkSize;\n\n' \
           '      while (m_maxChunkSize < DxvkMemoryPool::MaxChunkSize && 2u * m_maxChunkSize <= limit)\n' \
           '        m_maxChunkSize *= 2u;' in memory
    assert 'type.devicePool.maxChunkSize = std::min(type.devicePool.maxChunkSize, m_maxChunkSize);' in memory
    assert 'type.mappedPool.maxChunkSize = std::min(type.mappedPool.maxChunkSize, m_maxChunkSize);' in memory
    assert '          if (m_maxChunkSize)\n            maxChunkSize = std::min(maxChunkSize, m_maxChunkSize);' in memory
    # Its numbers: counted with each device memory object, the line at each
    # 64 MB more and when the device goes.
    assert '    m_memoryObjects[type.index] += 1u;\n' in memory and 'reportAutorunMemory();' in memory
    assert memory.count('m_memoryObjects[type.index] -= 1u;') + \
        memory.count('m_memoryObjects[allocation->m_type->index] -= 1u;') == 2
    assert '    if (allocated < m_nextMemoryReport)\n      return;' in memory
    assert 'DxvkAutorunStats::log("device destroyed", &summary);' in memory
    # The allocator log lines ask is never destroyed under them: set where
    # no lock is held, only offered (try_lock) under the allocator's lock,
    # cleared before the destructor's own summary.
    assert '    m_nextMemoryReport = DxvkAutorunStats::ReportStep;\n    DxvkAutorunStats::setAllocator(this);' in memory
    assert '    DxvkAutorunStats::claimAllocator(this);\n' in memory and 'DxvkAutorunStats::setAllocator(this);' not in \
        memory.split('void DxvkMemoryAllocator::reportAutorunMemory()', 1)[1]
    assert '    DxvkAutorunStats::clearAllocator(this);\n    std::string summary = getAutorunSummaryLocked();\n' in memory
    # The driver calls: every vkAllocateMemory timed, the longest kept,
    # both vkFreeMemory paths counted.
    assert memory.count('if (allocateAutorunTimed(memoryInfo, &result.memory))') == 2
    assert memory.count('vk->vkAllocateMemory(') == 1
    assert '    while (ns > longest && !m_allocateLongestNs.compare_exchange_weak(longest, ns))' in memory
    assert '    countAutorunFree(start);\n' in memory and '      m_allocator->countAutorunFree(start);\n' in memory
    assert '<< "; vkAllocateMemory " << m_allocateCalls.load() << " calls, "' in memory
    assert '<< "; vkFreeMemory " << m_freeCalls.load() << " calls, "' in memory
    stats = files['src/dxvk/dxvk_autorun_stats.cpp']
    assert 'constexpr static uint64_t ReportStep = 64ull << 20;' in files['src/dxvk/dxvk_autorun_stats.h']
    assert 'DxvkAutorunStats::log("exit", nullptr);' in stats
    assert '      bool wait = std::string(reason) != "exit";\n' in stats
    assert '      if (wait)\n        lock.lock();\n      else\n        lock.try_lock();\n' in stats
    assert '      auto allocator = lock.owns_lock() ? s_allocator.load() : nullptr;\n' in stats
    assert '        memoryPart = allocator->getAutorunSummary(wait);' in stats
    assert stats.count('    std::lock_guard<dxvk::mutex> lock(s_allocatorMutex);\n') == 2
    assert '    if (s_allocator.load() || !s_allocatorMutex.try_lock())\n      return;' in stats
    assert 'if (s_nextReport.compare_exchange_weak(next, (saved / ReportStep + 1u) * ReportStep)) {' in stats
    return files


files = patch_checks(patch)
header, source = files['src/d3d11/d3d11_downscale.h'], files['src/d3d11/d3d11_downscale.cpp']
result = run('original', header, source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    'off when 0 ignored': ('    if (!threshold)\n      return D3D11DownscaleMode::None;\n', ''),
    'arrays taken': ('if (info.arraySize != 1u || ', 'if ('),
    'multisampled taken': ('info.sampleCount != 1u\n', 'false\n'),
    'dynamic taken': ('(info.usage != UsageImmutable && info.usage != UsageDefault)', '(info.usage == 3u)'),
    'default left out': ('(info.usage != UsageImmutable && info.usage != UsageDefault)', '(info.usage != UsageImmutable)'),
    'no initial data taken': ('     || !info.hasInitialData\n', ''),
    'render targets taken': ('info.bindFlags != BindShaderResource', '!(info.bindFlags & BindShaderResource)'),
    'CPU access taken': ('     || info.cpuAccessFlags || info.miscFlags)', '     || info.miscFlags)'),
    'misc flags taken': ('     || info.cpuAccessFlags || info.miscFlags)', '     || info.cpuAccessFlags)'),
    'one side enough': ('if (info.width < threshold || info.height < threshold', 'if (info.width < threshold'),
    'odd sides taken': ('     || !IsEven(info.width) || !IsEven(info.height))', ')'),
    'single mip any format': ('if (info.mipLevels == 1u && D3D11DownscaleFilterable(info.format))', 'if (info.mipLevels == 1u)'),
    'BGRX left out': ('      case FormatB8G8R8X8Unorm:\n', ''),
    'sRGB as UNORM': ('    const SrgbTables* tables = srgb ? &GetSrgbTables() : nullptr;',
                      '    const SrgbTables* tables = nullptr; (void)srgb;'),
    'alpha as sRGB': ('if (tables && c < 3u) {', 'if (tables) {'),
    'no rounding': ('dst[4u * x + c] = uint8_t((sum + 2u) >> 2);', 'dst[4u * x + c] = uint8_t(sum >> 2);'),
    'source pitch ignored': ('auto row1 = row0 + srcPitch;', 'auto row1 = row0 + 8u * dstWidth;'),
    'destination pitch ignored': ('+ size_t(y) * dstPitch;', '+ size_t(y) * 4u * dstWidth;'),
    'sRGB in 8 bits': ('toLinear[i] = uint16_t(std::lround(l * 65535.0));', 'toLinear[i] = uint16_t(std::lround(l * 255.0) * 257);'),
    'dropped mip mapped unscaled': ('D3D11DownscaleMip { 0u, 1u << (state.dropped - appMip) }', 'D3D11DownscaleMip { 0u, 2u }'),
    'mips not shifted': ('D3D11DownscaleMip { appMip - state.dropped, 1u }', 'D3D11DownscaleMip { appMip - 1u, 1u }'),
    'dropped mips counted from 1': ('*result = appMip >= state.dropped', '*result = appMip >= 1u'),
    'drops past the levels': ('while (count < maxLevels && ', 'while ('),
    'drops past the last mip': ('(info.mipLevels == 1u || count + 1u < info.mipLevels)', '(true)'),
    'drops below the threshold': ('&& w >= threshold && h >= threshold && IsEven(w) && IsEven(h)) {', '&& IsEven(w) && IsEven(h) && w > 1u && h > 1u) {'),
    'odd sides halved again': ('&& w >= threshold && h >= threshold && IsEven(w) && IsEven(h)) {', '&& w >= threshold && h >= threshold) {'),
    'box filtered once': ('*result = { 0u, 1u << state.dropped };', '*result = { 0u, 2u };'),
    'mip past the end taken': ('        if (appMip >= state.mipLevels)\n          return false;\n', ''),
    'box mip 1 taken': ('        if (appMip)\n          return false;\n\n        *result = { 0u, 1u << state.dropped };',
                        '        *result = { 0u, 1u << state.dropped };'),
    'odd region halved': ('|| *x0 % scale || *y0 % scale || *x1 % scale || *y1 % scale)', ')'),
    'any scale taken': ('if (!scale || (scale & (scale - 1u))\n', 'if (!scale\n'),
    'quarter scaled as half': ('uint32_t nx0 = *x0 / scale, ny0 = *y0 / scale;', 'uint32_t nx0 = *x0 / 2u, ny0 = *y0 / 2u;'),
    'blocks not checked': ('    if (nx0 % blockWidth || ny0 % blockHeight\n', '    if (false\n'),
    'block end at the edge refused': ('(nx1 % blockWidth && nx1 != mipWidth)', '(nx1 % blockWidth)'),
    'region past the mip taken': ('|| nx1 > mipWidth || ny1 > mipHeight)', ')'),
    'blocks rounded down': ('((w + blockWidth - 1u) / blockWidth)', '(w / blockWidth)'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = run(name.replace(' ', '-'), header, source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

patch_mutants = {
    'option not read': ('config.getOption<int32_t>("d3d11.downscaleTextures", 0)', 'config.getOption<int32_t>("d3d11.other", 0)'),
    'chunk option not read': ('config.getOption<int32_t> ("dxvk.maxChunkSize",', 'config.getOption<int32_t> ("dxvk.other",'),
    'downscaled always': ('if (unlikely(m_d3d11Options.downscaleTextures)) {', 'if (true) {'),
    'mip 0 data uploaded': ('      return pInitialData + dropped;', '      return pInitialData + 1u;'),
    'levels option not read': ('config.getOption<int32_t>("d3d11.downscaleLevels", 1)', 'config.getOption<int32_t>("d3d11.other", 1)'),
    'box pass from the original each time': ('      src = pass.data();\n', ''),
    'quarter scale written as half': ('    } else if (mip.scale == 2u) {', '    } else {'),
    'state not kept': ('        common->SetDownscale(downscale);\n', ''),
    'original data uploaded': ('      m_initializer->InitTexture(texture->GetCommonTexture(), initialData);',
                               '      m_initializer->InitTexture(texture->GetCommonTexture(), pInitialData);'),
    'copy skips one dropped mip': ('      if (i < pDstTexture->GetDownscale().dropped\n', '      if (!i\n'),
    'views not shifted': ('              *mostDetailed -= dropped;\n', ''),
    'views lose one mip only': ('*mipLevels = *mipLevels > lost ? *mipLevels - lost : 1u;', '*mipLevels = *mipLevels > 1u ? *mipLevels - 1u : 1u;'),
    'updates not translated': ('        UpdateDownscaledTexture(textureResource,', '        context->UpdateTexture(textureResource,'),
    'copies of other scale': ('    if (dstMip.scale != srcMip.scale)\n      return D3D11DownscaledCopy::Dropped;', ''),
    'ignored copies counted': ('        if (copy != D3D11DownscaledCopy::Ignored)\n', ''),
    'region past the destination dropped': (
        '|| DstZ >= dstAppExtent.depth)\n      return D3D11DownscaledCopy::Ignored;',
        '|| DstZ >= dstAppExtent.depth)\n      return D3D11DownscaledCopy::Dropped;'),
    'source box not cut off': ('      sx1 = std::min(pSrcBox->right,  sx1);', '      sx1 = pSrcBox->right;'),
    'other descriptions logged': ('     || dstAppExtent.height != srcAppExtent.height)\n      return;\n',
                                  '     || dstAppExtent.height != srcAppExtent.height)\n      { }\n'),
    'update past the texture logged': (
        '|| pDstBox->back > 1u))\n      return;', '|| pDstBox->back > 1u))\n      { }'),
    'allocator set under its own lock': ('    DxvkAutorunStats::claimAllocator(this);\n', '    DxvkAutorunStats::setAllocator(this);\n'),
    'claim waits for the lock': ('|| !s_allocatorMutex.try_lock())', '|| (s_allocatorMutex.lock(), false))'),
    'cleared after the summary': ('    DxvkAutorunStats::clearAllocator(this);\n    std::string summary = getAutorunSummaryLocked();\n',
                                  '    std::string summary = getAutorunSummaryLocked();\n    DxvkAutorunStats::clearAllocator(this);\n'),
    'allocator asked without the lock': ('      auto allocator = lock.owns_lock() ? s_allocator.load() : nullptr;\n',
                                         '      auto allocator = s_allocator.load();\n'),
    'retry not timed': ('      if (allocateAutorunTimed(memoryInfo, &result.memory))',
                        '      if (vk->vkAllocateMemory(vk->device(), &memoryInfo, nullptr, &result.memory))'),
    'longest not kept': ('    while (ns > longest && !m_allocateLongestNs.compare_exchange_weak(longest, ns))\n      continue;\n', ''),
    'own memory frees not counted': ('      m_allocator->countAutorunFree(start);', ''),
    'dropped writes logged each time': ('if (!s_downscaledWriteLogged[uint32_t(Kind)].exchange(true))', 'if (true)'),
    'limit not a power of two': ('2u * m_maxChunkSize <= limit', 'm_maxChunkSize <= limit'),
    'host-visible device-local unlimited': ('          if (m_maxChunkSize)\n            maxChunkSize = std::min(maxChunkSize, m_maxChunkSize);', ''),
    'device pool unlimited': ('type.devicePool.maxChunkSize = std::min(type.devicePool.maxChunkSize, m_maxChunkSize);', ''),
    'objects not counted': ('    m_memoryObjects[type.index] += 1u;\n', ''),
    'memory line every allocation': ('    if (allocated < m_nextMemoryReport)\n      return;', ''),
    'no line at exit': ('DxvkAutorunStats::log("exit", nullptr);', ''),
    'exit waits for the lock': ('      bool wait = std::string(reason) != "exit";\n', '      bool wait = true;\n'),
}
for name, (old, new) in patch_mutants.items():
    # The lines are added ones: in the patch each starts with '+'.
    old, new = old.replace('\n', '\n+'), new.replace('\n', '\n+')
    assert patch.count(old) >= 1, name
    try:
        patch_checks(patch.replace(old, new))
    except AssertionError:
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')
print(f'dxvk downscale check passed; scratch in {work}')
