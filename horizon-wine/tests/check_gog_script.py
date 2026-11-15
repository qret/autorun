#!/usr/bin/env python3
"""Run tests/gog_script.c on the host against source/games/gog_script.h,
which runtime_gog_registry uses to write the registry values of a GOG game's
install script (goggame-<id>.script, its setRegistry steps) that a copied
folder lacks. Then each of a few mutants of the header -- Wow6432Node kept,
slashes kept, a class id taken for a placeholder, languages or bitness not
looked at, a dword's limit, HKCR outside Software\\Classes, surrogates, the
product id, an unknown placeholder put in as nothing, text after the script,
the case of the file's name, the root's part of the key, other actions taken
for setRegistry -- must fail the same test, and runtime.c must call it after
[PEB], after Deus Ex: Human Revolution's settings and before
runtime_registry_fill_prepare, and leave it off with registry-fill=0.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'games/gog_script.h').read_text()
test = (root / 'horizon-wine/tests/gog_script.c').read_text()
runtime = (source / 'runtime.c').read_text()

peb = runtime.index('log_line( "[PEB] image=%s nt=\\\\??\\\\%s", dos_path, dos_path );')
calls = ('        runtime_dxhr_settings( target );\n'
         '        runtime_gog_registry( target );\n'
         '        runtime_registry_fill_prepare( target );\n')
assert runtime.index(calls, peb) > peb
assert '#include "games/gog_script.h"' in runtime
function = runtime[runtime.index('static void runtime_gog_registry( const char *target )'):]
function = function[:function.index('\n}\n')]
assert 'if (!runtime_registry_fill_game)' in function
assert 'gog_script_parse( text, len, product, sizeof(product), runtime_gog_step, &gog )' in function
step = runtime[runtime.index('static void runtime_gog_step('):runtime.index('static void runtime_gog_registry(')]
# A value there already is kept, and it is looked for without asking for it by name ([REGMISS]).
assert step.index('runtime_gog_value_present( key, name,') < step.index('NtSetValueKey(')
assert 'NtQueryValueKey' not in step
assert '"[GOGREG] %s\\\\%s = %s (from %s)"' in step
create = runtime[runtime.index('static NTSTATUS runtime_create_registry_path('):]
assert 'generals_utf8_to_utf16( path, (uint16_t *)key_name, ARRAY_SIZE(key_name) )' in create[:create.index('\n}\n')]

work = Path(tempfile.mkdtemp(prefix='gog-script-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/gog_script.h').write_text(text)
    (tree / 'tests/gog_script.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'tests/gog_script.c'), '-o', str(tree / 'gog_script')], check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'),
               ASAN_OPTIONS='detect_leaks=0', UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'gog_script')], env=env, capture_output=True, text=True)


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stderr

mutants = {
    'Wow6432Node kept': ('if (roots[i].wow64 && len > 21', 'if (0 && roots[i].wow64 && len > 21'),
    'slashes kept': ("    if (slashes || put) for (i = 0; i < n; i++) if (out[i] == '/')",
                     "    if ((slashes || put) && 0) for (i = 0; i < n; i++) if (out[i] == '/')"),
    'a class id taken for a placeholder': (
        "for (close = in + 1; (*close >= 'a' && *close <= 'z') || (*close >= 'A' && *close <= 'Z'); close++) {}",
        "close = strchr( in, '}' ) ? strchr( in, '}' ) : in + strlen( in );"),
    'languages not looked at': ('int wanted = !step->has_languages;', 'int wanted = 1;'),
    'bitness not looked at': ('if (!wanted || !step->has_bitness) return wanted;', 'return wanted;'),
    'a dword of 64 bits': ('entry->type == GOG_REG_DWORD ? 0xffffffffu : UINT64_MAX', 'UINT64_MAX'),
    'HKCR outside Classes': ('{ "HKCR", "\\\\Registry\\\\Machine", "HKCR", "Software\\\\Classes", 0 },',
                             '{ "HKCR", "\\\\Registry\\\\Machine", "HKCR", "", 0 },'),
    'broken surrogates': ('c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);',
                          'c = 0x10000 + ((c - 0xd800) << 11) + (low - 0xdc00);'),
    'product id not read': ('if (!strcmp( key, "productId" ))', 'if (!strcmp( key, "productID" ))'),
    'unknown placeholder as nothing': ('        if (!value || (!*value && !below))\n',
                                       '        if (!value) value = "";\n        if (0)\n'),
    'text after the script': ('if (more < 0 || gog_json_peek( &j ) >= 0) return -1;', 'if (more < 0) return -1;'),
    'name in one case only': ('!strncasecmp( name, "goggame-", 8 )', '!strncmp( name, "goggame-", 8 )'),
    'root part of the key dropped': ('    at = gog_key_append( joined, at, sizeof(joined), rest );\n'.replace('    at', '        at'),
                                     ''),
    'other actions taken for setRegistry': ('if (strcasecmp( step->action, "setRegistry" )) return GOG_STEP_OTHER;',
                                            'if (!strcasecmp( step->action, "savePath" )) return GOG_STEP_OTHER;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'GOG install script check passed; scratch in {work}')
