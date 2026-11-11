#!/usr/bin/env python3
"""Run tests/generals.c on the host against source/games/generals.h, which
runtime_generals_install_path uses to give Command & Conquer: Generals Zero
Hour the base game's InstallPath (Win32BIGFileSystem::init in EA's released
source reads it; without it the game asks for its CD and quits). Then each of
a few mutants of the header -- the trailing backslash, the Zero Hour folder
taken for the base game, ._ files, the folder above, the order by name, the
case of names, the drive_c path, UTF-16 surrogates, Zero Hour's own folder
among those beside it -- must fail the same test, and runtime.c must call it
where it calls the fix for The Witcher, after [PEB].

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'games/generals.h').read_text()
test = (root / 'horizon-wine/tests/generals.c').read_text()
runtime = (source / 'runtime.c').read_text()

peb = runtime.index('log_line( "[PEB] image=%s nt=\\\\??\\\\%s", dos_path, dos_path );')
witcher = runtime.index('        runtime_witcher_install_folder( target );\n', peb)
assert runtime.index('        runtime_generals_install_path( target );\n', peb) == \
    witcher + len('        runtime_witcher_install_folder( target );\n')
assert '#include "games/generals.h"' in runtime

work = Path(tempfile.mkdtemp(prefix='generals-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/generals.h').write_text(text)
    (tree / 'source/launcher_list.h').write_text((source / 'launcher_list.h').read_text())
    (tree / 'tests/generals.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'tests/generals.c'), '-o', str(tree / 'generals')], check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'),
               ASAN_OPTIONS='detect_leaks=0', UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'generals')], env=env, capture_output=True, text=True)


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stderr

mutants = {
    'no trailing backslash': ("    if (slash) out[len++] = '\\\\';", "    if (0) out[len++] = '\\\\';"),
    'Zero Hour taken for the base game': ('           !(kind & GENERALS_FOLDER_ZH);', '           1;'),
    '._ folders looked into': ("        if (entry->d_name[0] == '.' || !strcasecmp", '        if (!strcasecmp'),
    'folder above not looked at': ('    if (generals_is_base( generals_folder_kind( parent ) ))', '    if (0)'),
    'last by name': ('strcasecmp( entry->d_name, best ) < 0', 'strcasecmp( entry->d_name, best ) > 0'),
    'names in one case only': ('if (!strcasecmp( name, zero_hour[i] ))', 'if (!strcmp( name, zero_hour[i] ))'),
    'Music.big not told apart': ('(!strcasecmp( name, "Music.big" ) ? GENERALS_FOLDER_MUSIC : 0)', '0'),
    'drive_c not on the card': ('prefix = LAUNCHER_DRIVE_C "/";', 'prefix = "sdmc:/";'),
    'broken surrogates': ('out[n++] = 0xd800 | (c >> 10);', 'out[n++] = 0xd800 | (c >> 11);'),
    'Zero Hour counted beside itself': ('!strcasecmp( entry->d_name, leaf )',
                                        '!strcasecmp( entry->d_name, leaf + strlen( leaf ) )'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Generals Zero Hour base game check passed; scratch in {work}')
