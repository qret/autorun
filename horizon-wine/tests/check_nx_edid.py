#!/usr/bin/env python3
"""Check the EDID the Switch display driver gives its one monitor
(dlls/win32u/winnx_drv.c, wine_nx_edid): a valid EDID 1.4 block whose
detailed timing is the driver's own 1280x720 at 60 Hz, whose picture is 16:9
in centimetres and millimetres, and which win32u's own parser
(get_monitor_info_from_edid in sysparams.c, built here on the host) reads as
monitor WNX0001 named "Switch" with 1280x720 preferred. Then each of a few
mutants of the block must fail the same checks."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
driver = (root / 'dlls/win32u/winnx_drv.c').read_text()
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()

array = re.search(r'static const unsigned char wine_nx_edid\[128\] =\n\{\n(.*?)\n\};', driver, re.S)
assert array, 'wine_nx_edid not found'
assert '.edid = (unsigned char *)wine_nx_edid' in driver
assert '.edid_len = sizeof(wine_nx_edid)' in driver
width = int(re.search(r'#define WINE_NX_SCREEN_W (\d+)', driver).group(1))
height = int(re.search(r'#define WINE_NX_SCREEN_H (\d+)', driver).group(1))

# win32u's parser, as it is, with what it needs around it.
start = sysparams.index('#define MONITOR_INFO_HAS_MONITOR_ID')
info = sysparams[start:sysparams.index('};', start) + 2]
start = sysparams.index('static void get_monitor_info_from_edid(')
parser = sysparams[start:sysparams.index('\n}\n', start) + 3]
harness = r'''
#include <ctype.h>
#include <stdio.h>
#include <string.h>
typedef unsigned int UINT32;
typedef unsigned short WCHAR;
#define TRACE(...) do { } while (0)
%s
%s
static const unsigned char edid[128] = {
%s
};
int main(void)
{
    struct edid_monitor_info info;
    char name[14];
    unsigned int i;

    get_monitor_info_from_edid( &info, edid, sizeof(edid) );
    for (i = 0; i < 13 && info.monitor_name[i]; i++) name[i] = (char)info.monitor_name[i];
    name[i] = 0;
    printf( "%%x %%s %%04x %%04x %%u %%u %%s\n", info.flags, info.monitor_id_string, info.manufacturer,
            info.product_code, info.preferred_width, info.preferred_height, name );
    return 0;
}
'''
work = Path(tempfile.mkdtemp(prefix='nx-edid-'))
cc = os.environ.get('CC', 'cc')


def check(text, name):
    edid = bytes(int(b, 16) for b in re.findall(r'0x([0-9a-fA-F]{2})', text))
    assert len(edid) == 128
    assert sum(edid) % 256 == 0, 'checksum'
    assert edid[:8] == bytes([0, 255, 255, 255, 255, 255, 255, 0]), 'header'
    assert edid[18:20] == bytes([1, 4]), 'version 1.4'
    assert edid[20] & 0x80, 'digital input'
    assert edid[21] * 9 == edid[22] * 16, 'centimetres not 16:9'
    assert edid[126] == 0, 'extensions'
    dtd = edid[54:72]
    clock = (dtd[0] | dtd[1] << 8) * 10000
    h_active, h_blank = dtd[2] | (dtd[4] & 0xf0) << 4, dtd[3] | (dtd[4] & 0x0f) << 8
    v_active, v_blank = dtd[5] | (dtd[7] & 0xf0) << 4, dtd[6] | (dtd[7] & 0x0f) << 8
    h_mm, v_mm = dtd[12] | (dtd[14] & 0xf0) << 4, dtd[13] | (dtd[14] & 0x0f) << 8
    assert clock, 'not a detailed timing'
    assert (h_active, v_active) == (width, height), 'detailed timing size'
    assert round(clock / ((h_active + h_blank) * (v_active + v_blank)), 3) == 60, 'refresh'
    assert h_mm * 9 == v_mm * 16, 'millimetres not 16:9'
    assert round(h_mm / 10) == edid[21] and round(v_mm / 10) == edid[22], 'centimetres and millimetres'
    for i in range(1, 4):
        block = edid[54 + 18 * i:72 + 18 * i]
        assert block[0:3] == b'\0\0\0' and block[4] == 0, 'display descriptor'
    tree = work / name
    tree.mkdir()
    (tree / 'edid.c').write_text(harness % (info, parser, text))
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function', str(tree / 'edid.c'),
                    '-o', str(tree / 'edid')], check=True)
    out = subprocess.run([str(tree / 'edid')], capture_output=True, text=True, check=True).stdout.split()
    assert out == ['7', 'WNX0001', 'd85d', '0001', str(width), str(height), 'Switch'], out


text = array.group(1)
check(text, 'original')
print('EDID of the Switch display: 1280x720 60 Hz, 16:9, WNX0001 "Switch" as win32u reads it')

lines = text.split('\n')


def mutate(line, column, value):
    row = lines[line].split(', ')
    row[column] = '0x%02x' % value + (',' if row[column].endswith(',') else '')
    copy = list(lines)
    copy[line] = ', '.join(row)
    return '\n'.join(copy)


def with_checksum(text):
    edid = bytes(int(b, 16) for b in re.findall(r'0x([0-9a-fA-F]{2})', text))
    at = text.rindex('0x')
    return text[:at] + '0x%02x' % ((edid[127] - sum(edid)) % 256) + text[at + 4:]


# All but the first get their checksum put right, so only the change fails.
mutants = {
    'checksum off by one': mutate(7, 15, 0x03),
    '4:3 in centimetres': with_checksum(mutate(1, 5, 0x0c)),
    'manufacturer letter out of range': with_checksum(mutate(0, 8, 0x7d)),
    'high bits of 720 lost': with_checksum(mutate(3, 13, 0x00)),
    'no name descriptor': with_checksum(mutate(4, 11, 0xfd)),
}
for name, text in mutants.items():
    try:
        check(text, re.sub(r'[^a-z0-9]+', '-', name.lower()))
    except (AssertionError, subprocess.CalledProcessError):
        print(f'mutant fails as it should: {name}')
        continue
    raise SystemExit(f'mutant survived: {name}')
print(f'Switch display EDID check passed; scratch in {work}')
