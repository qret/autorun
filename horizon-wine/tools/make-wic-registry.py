#!/usr/bin/env python3
"""What windowscodecs.dll writes into the registry for itself, as a hive the
runtime's registry server loads (dlls/ntdll/unix/horizon_wic_registry.h).

Windows' imaging component finds its decoders, encoders, format converters and
pixel formats through lists in the registry: CLSID\\{category}\\Instance, and
under each class its Formats, Patterns, PixelFormats and ChannelMasks.
windowscodecs.dll writes those lists in code when it is registered
(DllRegisterServer, dlls/windowscodecs/regsvr.c). Nothing registers a DLL on
the console, and the DLL repository's classes.reg has only what the
registration scripts widl makes say, which DLL serves a class; so no picture
format was recognised, and D3DX loaded no PNG or JPEG texture.

This reads the tables of regsvr.c and writes what register_categories,
register_decoders, register_encoders, register_converters and
register_pixelformats would. The metadata readers and writers are left out.

    make-wic-registry.py WINE_TREE OUTPUT.h          write the header
    make-wic-registry.py WINE_TREE OUTPUT.h --check  fail if OUTPUT.h is not what would be written
"""
import re
import sys
from pathlib import Path


def no_comments(text):
    return re.sub(r'/\*.*?\*/|//[^\n]*', '', text, flags=re.S)


def guid_names(tree):
    """Every GUID windowscodecs can name: DEFINE_GUID lines and IDL coclasses."""
    names = {}
    files = sorted((tree / 'include').glob('wincodec*.idl')) + \
        sorted((tree / 'dlls/windowscodecs').glob('*.[chi]*'))
    define = re.compile(r'DEFINE_GUID\(\s*(\w+)\s*,((?:\s*0x[0-9a-fA-F]+\s*,){10}\s*0x[0-9a-fA-F]+)\s*\)')
    coclass = re.compile(r'uuid\(\s*([0-9a-fA-F-]{36})\s*\)[^\]]*\]\s*coclass\s+(\w+)')
    for path in files:
        text = path.read_text(errors='replace')
        for name, numbers in define.findall(text):
            n = [int(x, 16) for x in numbers.split(',')]
            names[name] = '{%08X-%04X-%04X-%02X%02X-%s}' % (n[0], n[1], n[2], n[3], n[4],
                                                           ''.join('%02X' % b for b in n[5:]))
        for uuid, name in coclass.findall(text):
            names.setdefault('CLSID_' + name, '{%s}' % uuid.upper())
    return names


def c_number(text):
    text = text.strip()
    return int(text, 8) if re.fullmatch(r'0[0-7]+', text) else int(text, 0)


def split_top(text):
    """The comma-separated members of an initializer, nested braces kept whole."""
    parts, depth, quoted, current = [], 0, False, ''
    for c in text:
        if c == '"':
            quoted = not quoted
        elif not quoted and c in '{(':
            depth += 1
        elif not quoted and c in '})':
            depth -= 1
        elif not quoted and not depth and c == ',':
            parts.append(current.strip())
            current = ''
            continue
        current += c
    if current.strip():
        parts.append(current.strip())
    return parts


def braces(text):
    """The brace groups at the top level of a list's body."""
    groups, depth, start = [], 0, 0
    for i, c in enumerate(text):
        if c == '{':
            depth += 1
            if depth == 1:
                start = i + 1
        elif c == '}':
            depth -= 1
            if not depth:
                groups.append(text[start:i])
    return groups


def c_string(text):
    text = text.strip()
    return None if text == 'NULL' else ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', text))


class Regsvr:
    def __init__(self, tree):
        self.text = no_comments((tree / 'dlls/windowscodecs/regsvr.c').read_text())
        self.guids = guid_names(tree)
        # BYTE arrays: {0x42,0x4d}, {137,80,...}, {00,00,01,00} and "DDS ".
        self.bytes = {}
        array = r'static\s+(?:const\s+BYTE|BYTE\s+const)\s+(\w+)\s*\[\s*\d*\s*\]\s*=\s*'
        for name, body in re.findall(array + r'\{([^{}]*)\}', self.text):
            self.bytes[name] = [c_number(x) for x in body.split(',') if x.strip()]
        for name, literal in re.findall(array + r'"((?:[^"\\]|\\.)*)"', self.text):
            self.bytes[name] = list(literal.encode('latin-1'))
        # NULL-terminated pointer lists: formats and channel masks.
        self.lists = {}
        for name, body in re.findall(r'static\s+(?:GUID|BYTE)\s+const\s*\*\s*const\s+(\w+)\s*\[\]\s*=\s*\{([^{}]*)\}',
                                     self.text):
            self.lists[name] = [x.strip().lstrip('&') for x in body.split(',')
                                if x.strip() and x.strip() != 'NULL']
        self.patterns = {}
        for name, body in re.findall(r'static\s+struct\s+decoder_pattern\s+const\s+(\w+)\s*\[\]\s*=\s*\{(.*?)\};',
                                     self.text, re.S):
            rows = [split_top(group) for group in braces(body)]
            self.patterns[name] = [(c_number(r[0]), c_number(r[1]), r[2], r[3], c_number(r[4]))
                                   for r in rows if len(r) == 5 and c_number(r[0])]

    def table(self, kind, name):
        match = re.search(r'static\s+(?:const\s+)?struct\s+%s\s+const\s+%s\s*\[\]\s*=\s*\{(.*?)\n\};' % (kind, name)
                          if kind != 'regsvr_category' else
                          r'static\s+const\s+struct\s+%s\s+%s\s*\[\]\s*=\s*\{(.*?)\n\};' % (kind, name),
                          self.text, re.S)
        if not match:
            sys.exit('regsvr.c has no %s %s' % (kind, name))
        rows = [split_top(group) for group in braces(match.group(1))]
        return [row for row in rows if row and row[0] != 'NULL']

    def guid(self, name):
        name = name.strip().lstrip('&')
        if name not in self.guids:
            sys.exit('no GUID found for ' + name)
        return self.guids[name]


def hive(tree):
    r = Regsvr(tree)
    lines = ['WINE REGISTRY Version 2',
             ';; What windowscodecs.dll writes when it is registered (dlls/windowscodecs/regsvr.c),',
             ';; written by horizon-wine/tools/make-wic-registry.py.',
             '']
    counts = {}

    def key(*path):
        lines.append('[Software\\\\Classes\\\\CLSID\\\\' + '\\\\'.join(path) + ']')

    def sz(name, value):
        if value is not None:
            lines.append('"%s"="%s"' % (name, value.replace('\\', '\\\\').replace('"', '\\"')))

    def dword(name, value):
        lines.append('"%s"=dword:%08x' % (name, value))

    def binary(name, data):
        lines.append('"%s"=hex:%s' % (name, ','.join('%02x' % b for b in data)))

    def instance(category, clsid):
        key(r.guid(category), 'Instance', clsid)
        sz('CLSID', clsid)
        lines.append('')

    def subkeys(clsid, name, guids):
        for guid in guids:
            key(clsid, name, r.guid(guid))
            lines.append('')

    # register_categories
    for row in r.table('regsvr_category', 'category_list'):
        instance('CLSID_WICImagingCategories', r.guid(row[0]))
        counts['categories'] = counts.get('categories', 0) + 1
    # register_decoders and register_encoders: clsid, author, friendlyname,
    # version, vendor, container_format, mimetypes, extensions, formats[, patterns]
    for kind, table, category in (('decoder', 'decoder_list', 'CATID_WICBitmapDecoders'),
                                  ('encoder', 'encoder_list', 'CATID_WICBitmapEncoders')):
        for row in r.table('regsvr_' + kind, table):
            clsid = r.guid(row[0])
            instance(category, clsid)
            key(clsid)
            sz('Author', c_string(row[1]))
            sz('FriendlyName', c_string(row[2]))
            sz('Vendor', r.guid(row[4]))
            sz('ContainerFormat', r.guid(row[5]))
            sz('Version', c_string(row[3]))
            sz('MimeTypes', c_string(row[6]))
            sz('FileExtensions', c_string(row[7]))
            lines.append('')
            subkeys(clsid, 'Formats', r.lists[row[8]])
            for i, (length, position, pattern, mask, end) in enumerate(r.patterns[row[9]] if kind == 'decoder' else []):
                key(clsid, 'Patterns', str(i))
                dword('Length', length)
                dword('Position', position)
                binary('Pattern', r.bytes[pattern][:length])
                binary('Mask', r.bytes[mask][:length])
                dword('EndOfStream', end)
                lines.append('')
            counts[kind + 's'] = counts.get(kind + 's', 0) + 1
    # register_converters: clsid, author, friendlyname, version, vendor, formats
    for row in r.table('regsvr_converter', 'converter_list'):
        clsid = r.guid(row[0])
        instance('CATID_WICFormatConverters', clsid)
        key(clsid)
        sz('Author', c_string(row[1]))
        sz('FriendlyName', c_string(row[2]))
        sz('Vendor', r.guid(row[4]))
        sz('Version', c_string(row[3]))
        lines.append('')
        subkeys(clsid, 'PixelFormats', r.lists[row[5]])
        counts['converters'] = counts.get('converters', 0) + 1
    # register_pixelformats: clsid, author, friendlyname, version, vendor,
    # bitsperpixel, channelcount, channelmasks, numericrepresentation, supportsalpha
    representation = {name: c_number(value) for name, value in re.findall(
        r'(WICPixelFormatNumericRepresentation\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)',
        (tree / 'include/wincodec.idl').read_text())}
    for row in r.table('regsvr_pixelformat', 'pixelformat_list'):
        clsid = r.guid(row[0])
        bits, channels = c_number(row[5]), c_number(row[6])
        instance('CATID_WICPixelFormats', clsid)
        key(clsid)
        sz('Author', c_string(row[1]))
        sz('FriendlyName', c_string(row[2]))
        sz('Vendor', r.guid(row[4]))
        sz('Version', c_string(row[3]))
        dword('BitLength', bits)
        dword('ChannelCount', channels)
        dword('NumericRepresentation', representation[row[8]])
        dword('SupportsTransparency', c_number(row[9]))
        lines.append('')
        if row[7] != 'NULL':
            size = (bits + 7) // 8
            key(clsid, 'ChannelMasks')
            for i, mask in enumerate(r.lists[row[7]][:channels]):
                binary(str(i), (r.bytes[mask] + [0] * size)[:size])
            lines.append('')
        counts['pixel formats'] = counts.get('pixel formats', 0) + 1
    return '\n'.join(lines) + '\n', counts


def header(text):
    out = ['/* Generated by horizon-wine/tools/make-wic-registry.py from dlls/windowscodecs/regsvr.c.',
           ' * Do not edit. What windowscodecs.dll would write on being registered. */',
           'static const char horizon_wic_registry[] =']
    out += ['    "%s\\n"' % line.replace('\\', '\\\\').replace('"', '\\"') for line in text.split('\n')[:-1]]
    out.append(';')
    return '\n'.join(out) + '\n'


def main(argv):
    args = [a for a in argv[1:] if a != '--check']
    tree, output = Path(args[0]), Path(args[1])
    text, counts = hive(tree)
    summary = ', '.join('%d %s' % (n, kind) for kind, n in counts.items())
    if '--check' in argv:
        if output.read_text(encoding='utf-8') != header(text):
            sys.exit('%s is not what regsvr.c gives: run make-wic-registry.py again' % output)
        print('WIC registry up to date: %s, %d bytes' % (summary, len(text)))
    else:
        output.write_text(header(text), encoding='utf-8', newline='\n')
        print('WIC registry: %s, %d bytes' % (summary, len(text)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
