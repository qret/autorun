#!/usr/bin/env python3
"""The Vulkan part of [PROGRESS] (runtime.c) and the quoting of [DIALOG]
(winnx_drv.c), built on the host from the actual source."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
driver = (root / 'dlls/win32u/winnx_drv.c').read_text(encoding='utf-8')


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
'''
fixture += section(runtime, 'struct runtime_vk_counts', '/* [FEXSTAT], after [PROGRESS]')
fixture += section(driver, 'static size_t nx_dialog_quote(', '/* Whether the window\'s class')
fixture += r'''
int main(void)
{
    struct runtime_vk_counts last = {0}, now = {0};
    char buffer[256], small[40];
    size_t len;

    /* Nothing presented or compiled: nothing said, and the next interval
     * starts from here. */
    now.acquire_ns = 5000000;
    assert(runtime_format_vk(buffer, sizeof(buffer), &now, &last) == 0 && !buffer[0]);
    assert(last.acquire_ns == 5000000);

    /* 300 frames in 10 s, 2.5 s of it waiting in present: per interval. */
    now.presents = 300;
    now.present_ns = 2500000000ull;
    now.acquire_ns = 5000000 + 120000000ull;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strcmp(buffer, " vk_presents=300 vk_present_ms=2500 vk_acquire_ms=120"));

    /* A loading stutter: pipelines and shaders, frames too. */
    now.presents = 330;
    now.present_ns += 1000000000ull;
    now.pipelines = 12;
    now.pipeline_ns = 840000000ull;
    now.modules = 30;
    now.module_ns = 3000000;
    now.shaders = 24;
    now.shader_ns = 790000000ull;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strcmp(buffer, " vk_presents=30 vk_present_ms=1000 vk_acquire_ms=0 vk_pipelines=12 vk_pipeline_ms=840"
                           " vk_modules=30 vk_module_ms=3 nak_shaders=24 nak_ms=790"));

    /* Compiles without frames (a loading screen drawn otherwise). */
    now.pipelines = 13;
    now.pipeline_ns += 50000000ull;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strcmp(buffer, " vk_pipelines=1 vk_pipeline_ms=50 vk_modules=0 vk_module_ms=0 nak_shaders=0 nak_ms=0"));

    /* The recorder of pipelines on the game's threads: rec_us after the
     * compiles it adds to, and nothing when it spent nothing. */
    now.pipelines = 14;
    now.pipeline_ns += 42000000ull;
    now.record_ns = 1234567;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strcmp(buffer, " vk_pipelines=1 vk_pipeline_ms=42 vk_modules=0 vk_module_ms=0 nak_shaders=0 nak_ms=0"
                           " rec_us=1234"));
    now.pipelines = 15;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strstr(buffer, "rec_us"));

    /* A counter that wrapped still gives the interval's count. */
    last.presents = 0xfffffff0u;
    now.presents = 0x10;
    runtime_format_vk(buffer, sizeof(buffer), &now, &last);
    assert(!strncmp(buffer, " vk_presents=32 ", 16));

    /* A buffer too small for both parts is cut, never overrun. */
    now.presents += 5;
    now.pipelines += 1;
    runtime_format_vk(small, sizeof(small), &now, &last);
    assert(strlen(small) == sizeof(small) - 1);

    /* [DIALOG] text: one line, escaped. */
    len = nx_dialog_quote(buffer, sizeof(buffer), "Rendering thread exception:\r\nFatal error!");
    assert(!strcmp(buffer, "Rendering thread exception:\\nFatal error!") && len == strlen(buffer));
    nx_dialog_quote(buffer, sizeof(buffer), "say \"hi\" C:\\game\tnow");
    assert(!strcmp(buffer, "say \\\"hi\\\" C:\\\\game now"));

    /* Cut short with "...", never inside a UTF-8 character. */
    /* 6 Cyrillic letters of 2 bytes: cut between two, then inside one. */
    nx_dialog_quote(buffer, 12, "\xd0\x9e\xd1\x88\xd0\xb8\xd0\xb1\xd0\xba\xd0\xb0");
    assert(!strcmp(buffer, "\xd0\x9e\xd1\x88\xd0\xb8\xd0\xb1..."));
    nx_dialog_quote(buffer, 11, "\xd0\x9e\xd1\x88\xd0\xb8\xd0\xb1\xd0\xba\xd0\xb0");
    assert(!strcmp(buffer, "\xd0\x9e\xd1\x88\xd0\xb8..."));
    nx_dialog_quote(buffer, 10, "abcdefghijklmnop");
    assert(!strcmp(buffer, "abcdef..."));
    nx_dialog_quote(buffer, 9, "ab\"cdefgh");
    assert(!strcmp(buffer, "ab\\\"c..."));
    nx_dialog_quote(buffer, 10, "abcdef");
    assert(!strcmp(buffer, "abcdef"));
    small[0] = 'x';
    assert(nx_dialog_quote(small, 3, "abc") == 0 && !small[0]);
    puts("frame metrics: OK");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='wine-nx-metrics-') as temp:
    src = Path(temp) / 'test.c'
    exe = Path(temp) / 'test'
    src.write_text(fixture, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
