#!/usr/bin/env python3
"""Cut apartment_get_current_or_implicit_mta out of dlls/combase/apartment.c
and run it on the host (tests/combase_implicit_mta.c): a thread with no
apartment in a process with no MTA gets one made for the process, once, under
apt_cs, with one ERR line; a thread in an apartment, or beside another
thread's MTA, gets that one and nothing is made. Helldivers creates XAudio2
2.6 before any CoInitialize. com_get_class_object, which CoCreateInstanceEx
and CoGetClassObject go through, must ask it, and no other caller. Then each
of a few mutants must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
combase = root / 'dlls/combase'
apartment = (combase / 'apartment.c').read_text()
calls = (combase / 'combase.c').read_text()
private = (combase / 'combase_private.h').read_text()
test = (root / 'horizon-wine/tests/combase_implicit_mta.c').read_text()

work = Path(tempfile.mkdtemp(prefix='combase-mta-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def cut(text):
    start = text.index('struct apartment * apartment_get_current_or_implicit_mta(void)\n{\n')
    return text[start:text.index('\n}\n', start) + 3]


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'cut.c').write_text(cut(text))
    (tree / 'test.c').write_text(test)
    build = subprocess.run([cc, *flags, str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if build.returncode:
        return build
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True,
                          env=dict(os.environ, UBSAN_OPTIONS='halt_on_error=1'))


def source_checks(calls, private):
    assert 'struct apartment * apartment_get_current_or_implicit_mta(void);\n' in private
    start = calls.index('static HRESULT com_get_class_object(')
    body = calls[start:calls.index('\n}\n', start)]
    assert '    if (!(apt = apartment_get_current_or_implicit_mta()))\n' \
           '    {\n        ERR("apartment not initialised\\n");\n        return CO_E_NOTINITIALIZED;\n' in body
    assert calls.count('apartment_get_current_or_implicit_mta') == 1
    create = calls.index('HRESULT WINAPI DECLSPEC_HOTPATCH CoCreateInstanceEx(')
    assert calls.index('if (FAILED(hr = com_get_class_object(&clsid, cls_context, NULL, &IID_IClassFactory,',
                       create) < calls.index('\n}\n', create)


result = run('original', apartment)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
source_checks(calls, private)

mutants = {
    'made again': ('if (!implicit_mta_cookie && !mta && SUCCEEDED', 'if (!mta && SUCCEEDED'),
    'made beside another MTA': ('if (!implicit_mta_cookie && !mta && SUCCEEDED', 'if (!implicit_mta_cookie && SUCCEEDED'),
    'made for a thread in an apartment': ('    if ((apt = apartment_get_current_or_mta()))\n        return apt;\n',
                                          '    apt = apartment_get_current_or_mta();\n'),
    'the new MTA not returned': ('    LeaveCriticalSection(&apt_cs);\n\n    if (!(apt = apartment_get_current_or_mta()))',
                                 '    LeaveCriticalSection(&apt_cs);\n\n    if (!(apt = NULL))'),
    'outside the lock': ('    EnterCriticalSection(&apt_cs);\n    if (!implicit_mta_cookie', '    if (!implicit_mta_cookie'),
    'said on a refusal': ('!mta && SUCCEEDED(apartment_increment_mta_usage(&implicit_mta_cookie)))',
                          '!mta && (apartment_increment_mta_usage(&implicit_mta_cookie), 1))'),
}
for name, (old, new) in mutants.items():
    assert cut(apartment).count(old) == 1, name
    result = run(re.sub(r'\W+', '-', name), apartment.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

source_mutants = {
    'CoCreateInstance still refused': ('    if (!(apt = apartment_get_current_or_implicit_mta()))\n    {\n        ERR("apartment not initialised',
                                       '    if (!(apt = apartment_get_current_or_mta()))\n    {\n        ERR("apartment not initialised'),
    'every caller given an MTA': ('    if (!(apt = apartment_get_current_or_mta()))\n        return FALSE;',
                                  '    if (!(apt = apartment_get_current_or_implicit_mta()))\n        return FALSE;'),
}
for name, (old, new) in source_mutants.items():
    assert calls.count(old) == 1, name
    try:
        source_checks(calls.replace(old, new), private)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')
print(f'combase implicit MTA check passed; scratch in {work}')
