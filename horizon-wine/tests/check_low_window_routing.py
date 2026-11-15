#!/usr/bin/env python3
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
forwarder = (root / 'source/forwarder.c').read_text()
generation = int(re.search(r'#define FORWARDER_GENERATION (\d+)', forwarder)[1])
path = 'sdmc:/switch/wine/wine-nx-runtime.nro'
key = f'{path}{path}\naddress-space=3\nautorun-forwarder={generation}'
title = int.from_bytes(hashlib.sha256(key.encode()).digest()[:8], 'little')
title = 0x0500000000000000 | (title & 0x00FFFFFFFFFFF000)
patch = (root / 'mesosphere/low-window.patch').read_text()
assert f'program_id == UINT64_C(0x{title:016X})' in patch
assert title == 0x0548EABB35576000

source = (root / 'source/launcher.c').read_text()
def function(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

fixture = r'''
#include <assert.h>
#include <stdio.h>
#include "low_window.h"
enum launcher_address_space { LAUNCHER_ADDRESS_LOW, LAUNCHER_ADDRESS_ANY };
static enum launcher_address_space detected;
static unsigned long long detected_end = 0x28f1000;
struct launcher_program_header { unsigned long long image_base, image_end; };
struct options { int address_space_bits, low_window, alias_window; };
struct launcher { struct options *options; };
struct launcher_settings { int address_space; };
struct program { const char *path; struct launcher_settings settings; };
static enum launcher_address_space launcher_program_address_space(const char *path)
{ (void)path; return detected; }
static enum launcher_address_space launcher_program_header_read(const char *path, struct launcher_program_header *h)
{ (void)path; h->image_base = 0x400000; h->image_end = detected_end; return detected; }
'''
fixture += function('static int program_needs_low(')
fixture += function('static int program_runs_in_window(')
fixture += function('static int address_space_fits(')
fixture += r'''
int main(void)
{
    struct options o = {39, 0, 0};
    struct launcher l = {&o};
    struct program p = {"fixed.exe", {-1}};
    detected = LAUNCHER_ADDRESS_LOW;
    assert(!address_space_fits(&l, &p));
    o.low_window = 1;
    assert(address_space_fits(&l, &p));
    /* A 32-bit space begins low enough for any image base. */
    o.address_space_bits = 32;
    assert(address_space_fits(&l, &p));
    o.address_space_bits = 0;
    assert(!address_space_fits(&l, &p));
    o.address_space_bits = 39;
    o.low_window = 0;
    detected = LAUNCHER_ADDRESS_ANY;
    assert(address_space_fits(&l, &p));
    /* The game's "Address space" setting overrides what the header says. */
    p.settings.address_space = 1;
    assert(!address_space_fits(&l, &p));
    detected = LAUNCHER_ADDRESS_LOW;
    p.settings.address_space = 0;
    assert(address_space_fits(&l, &p));
    /* A fixed-low game forced to Any does not take the window: Any means the
     * header is wrong and the game runs as it is. */
    o.alias_window = 1;
    assert(address_space_fits(&l, &p));
    o.address_space_bits = 32;
    assert(address_space_fits(&l, &p));
    /* Auto with a fixed-low header takes the window where there is one, and only
     * then: without it the game still needs Autorun 32-bit. */
    o.address_space_bits = 39;
    p.settings.address_space = -1;
    detected = LAUNCHER_ADDRESS_LOW;
    assert(address_space_fits(&l, &p));
    /* An image past 128 MiB still runs in a (larger) window; one past the
     * largest window needs Autorun 32-bit. */
    o.alias_window = 1;
    detected_end = 0x887d000;
    assert(address_space_fits(&l, &p) && program_runs_in_window(&l, &p));
    detected_end = 0x50000000;
    assert(!program_runs_in_window(&l, &p) && !address_space_fits(&l, &p));
    detected_end = 0x28f1000;
    o.alias_window = 0;
    assert(!address_space_fits(&l, &p));
    puts("Low window: verified forwarder ID and 39-bit capability gating passed");
}
'''
with tempfile.TemporaryDirectory(prefix='autorun-low-window-routing-') as directory:
    directory = Path(directory)
    (directory / 'routing.c').write_text(fixture)
    subprocess.run([os.environ.get('CC', 'cc'), '-Wall', '-Wextra', '-Werror', '-I', str(root / 'source'),
                    str(directory / 'routing.c'), '-o', str(directory / 'routing')], check=True)
    subprocess.run([str(directory / 'routing')], check=True)
