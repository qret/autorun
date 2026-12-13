#!/usr/bin/env python3
"""GetAsyncKeyState looks for events at most every 8 ms on a thread
(horizon-wine/source/async_key_poll.h; dlls/win32u/input.c,
NtUserGetAsyncKeyState and nx_async_key_poll_due; runtime.c, async-key-poll).

1. The rule on the host: the first call looks, 1 to 7 ms later no, at 8 ms yes,
   and the same across the wrap of the 32-bit tick count. Each mutant of the
   header must fail.
2. nx_async_key_poll_due cut out of input.c with a mocked tick count: by
   default throttled per thread (a second thread looks at once), with
   WINE_NX_ASYNC_KEY_POLL=0 every call. Mutants must fail.
3. The source: on Switch check_for_events in NtUserGetAsyncKeyState only
   through the throttle, the key still read from shared memory on every call
   (the loop is outside the condition); Horizon's server never sets QS_DRIVER,
   so the driver's input does not hang on check_for_events; the runtime turns
   the setting into the variable, on by default. Mutants must fail.

The scratch folder is left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/async_key_poll.h').read_text()
input_c = (root / 'dlls/win32u/input.c').read_text()
message_c = (root / 'dlls/win32u/message.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
work = Path(tempfile.mkdtemp(prefix='async-key-poll-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-pthread',
         '-fsanitize=address,undefined']


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos] + '\n'


def compile_run(name, files, env=None):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in files.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, f'-I{tree}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        raise RuntimeError(f'{name} does not build:\n{built.stderr}')
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60,
                          env={**os.environ, **(env or {})})


def mutate(source, name, old, new):
    assert source.count(old) == 1, f'{name}: {source.count(old)} matches'
    return source.replace(old, new)


def must_fail(name, run):
    result = run()
    assert result.returncode != 0, f'mutant survived: {name}'
    assert 'Assertion' in result.stderr, f'{name}: {result.stderr[-500:]}'
    print(f'mutant fails as it should: {name}')


# 1. The rule.
RULE = r'''
#include <assert.h>
#include <stdio.h>
#include "async_key_poll.h"

static void from( unsigned int start )
{
    struct async_key_poll poll = { 0 };
    unsigned int ms;

    assert( async_key_poll_due( &poll, start ) );
    for (ms = 1; ms < 8; ms++) assert( !async_key_poll_due( &poll, start + ms ) );
    assert( async_key_poll_due( &poll, start + 8 ) );
    assert( !async_key_poll_due( &poll, start + 9 ) && !async_key_poll_due( &poll, start + 15 ) );
    assert( async_key_poll_due( &poll, start + 16 ) );
    /* Long after: at once. */
    assert( async_key_poll_due( &poll, start + 1000 ) && !async_key_poll_due( &poll, start + 1000 ) );
}

int main( void )
{
    assert( ASYNC_KEY_POLL_MS == 8 );
    /* A tick count of 0 is a tick like any other: the first call still looks. */
    from( 0 );
    from( 123456 );
    /* Across the wrap of the 32-bit tick count. */
    from( 0xfffffffc );
    from( 0xfffffff9 );
    from( 0xffffffff );
    puts( "async key poll: first call, every 8 ms, across the wrap passed" );
    return 0;
}
'''


def rule(name, text):
    return compile_run('rule-' + name, {'async_key_poll.h': text, 'test.c': RULE})


result = rule('original', header)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'always due': ('if (poll->looked && now - poll->last < ASYNC_KEY_POLL_MS) return 0;', 'if (0) return 0;'),
    'never due again': ('if (poll->looked && now - poll->last < ASYNC_KEY_POLL_MS) return 0;',
                        'if (poll->looked) return 0;'),
    'wrap not handled': ('if (poll->looked && now - poll->last < ASYNC_KEY_POLL_MS) return 0;',
                         'if (poll->looked && now < poll->last + ASYNC_KEY_POLL_MS) return 0;'),
    'first call waits': ('if (poll->looked && now - poll->last < ASYNC_KEY_POLL_MS) return 0;',
                         'if (now - poll->last < ASYNC_KEY_POLL_MS) return 0;'),
    'look not noted': ('    poll->last = now;\n', ''),
    'longer period': ('#define ASYNC_KEY_POLL_MS 8', '#define ASYNC_KEY_POLL_MS 16'),
}.items():
    must_fail('rule, ' + name, lambda: rule(re.sub(r'\W+', '-', name), mutate(header, name, old, new)))

# 2. nx_async_key_poll_due from input.c.
DUE = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "async_key_poll.h"
typedef int BOOL;
static unsigned int ticks = 5000;
static unsigned int NtGetTickCount( void ) { return ticks; }
%(function)s
static void *other( void *arg )
{
    (void)arg;
    assert( nx_async_key_poll_due() );
    return NULL;
}
int main( void )
{
    pthread_t t;
    int i, looks = 0;

    if (getenv( "EVERY" ))
    {
        for (i = 0; i < 100; i++) looks += nx_async_key_poll_due();
        assert( looks == 100 );
        puts( "async key poll: async-key-poll=0 looks on every call passed" );
        return 0;
    }
    /* 256 keys a frame: one look. */
    for (i = 0; i < 256; i++) looks += nx_async_key_poll_due();
    assert( looks == 1 );
    /* A thread of its own looks at once. */
    assert( !pthread_create( &t, NULL, other, NULL ) && !pthread_join( t, NULL ) );
    ticks += 8;
    assert( nx_async_key_poll_due() && !nx_async_key_poll_due() );
    puts( "async key poll: throttled a thread, another thread on its own passed" );
    return 0;
}
'''


def due(name, text, env=None):
    return compile_run('due-' + name, {'async_key_poll.h': header,
                                        'test.c': DUE % {'function': function(text, 'nx_async_key_poll_due')}}, env)


for env in ({}, {'WINE_NX_ASYNC_KEY_POLL': '1'}):
    result = due('original', input_c, env)
    assert result.returncode == 0, result.stderr
print(result.stdout, end='')
result = due('every', input_c, {'WINE_NX_ASYNC_KEY_POLL': '0', 'EVERY': '1'})
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new, env) in {
    'switch ignored': ('throttled = !value || strcmp( value, "0" );', 'throttled = 1 || !value;',
                       {'WINE_NX_ASYNC_KEY_POLL': '0', 'EVERY': '1'}),
    'off by default': ('throttled = !value || strcmp( value, "0" );', 'throttled = value && strcmp( value, "0" );', {}),
    'one clock for all threads': ('static __thread struct async_key_poll look;', 'static struct async_key_poll look;', {}),
}.items():
    must_fail('switch, ' + name, lambda: due(re.sub(r'\W+', '-', name), mutate(input_c, name, old, new), env))


# 3. The source.
def source(input_text, message_text, horizon_text, runtime_text):
    get = function(input_text, 'NtUserGetAsyncKeyState')
    switch = get.index('#ifdef __SWITCH__\n')
    other = get.index('#else\n', switch)
    end = get.index('#endif\n', other)
    on_switch = get[switch:other]
    assert on_switch.count('check_for_events') == 1
    assert '    if (nx_async_key_poll_due()) check_for_events( QS_ALLINPUT );\n' in on_switch
    assert 'check_for_events( QS_ALLINPUT );' in get[other:end]
    assert get.count('check_for_events') == 2
    # The key from shared memory on every call, after the condition.
    assert get.index('while ((status = get_shared_desktop( &lock, &desktop_shm )) == STATUS_PENDING)\n'
                     '        state = desktop_shm->keystate[key];') > end
    assert '#include "../../horizon-wine/source/async_key_poll.h"' in input_text
    # Why it does not slow the keys: the driver's events come through
    # check_for_driver_events, QS_DRIVER is never set by Horizon's server.
    assert 'if (check_internal_bits( QS_DRIVER )) drained = user_driver->pProcessEvents( events_mask );' in message_text
    assert re.search(r'#ifdef __SWITCH__\n[^#]*user_driver->pProcessEvents\( QS_ALLINPUT \);\n#else',
                     function(message_text, 'check_for_driver_events'))
    assert not re.search(r'internal_bits\s*(\|?=|\|=)', horizon_text)
    # The runtime: on unless async-key-poll=0, handed to win32u.
    default = runtime_text.index('        runtime_async_key_poll = 1;\n')
    read = runtime_text.index('if (launcher_kv_get( &kv, "async-key-poll", poll, sizeof(poll) ))\n'
                              '                    runtime_async_key_poll = strcmp( poll, "0" ) && strcasecmp( poll, "off" );')
    told = runtime_text.index('setenv( "WINE_NX_ASYNC_KEY_POLL", runtime_async_key_poll ? "1" : "0", 1 );')
    assert default < read < told


texts = dict(input_text=input_c, message_text=message_c, horizon_text=horizon, runtime_text=runtime)
source(**texts)
print('async key poll: only through the throttle on Switch, the key read on every call, the setting wired passed')
for name, (which, old, new) in {
    'check_for_events past the throttle': ('input_text', '    if (nx_async_key_poll_due()) check_for_events( QS_ALLINPUT );\n',
                                           '    nx_async_key_poll_due(); check_for_events( QS_ALLINPUT );\n'),
    'key read only on a look': ('input_text', '    if (nx_async_key_poll_due()) check_for_events( QS_ALLINPUT );\n#else\n'
                                '    check_for_events( QS_ALLINPUT );\n#endif\n',
                                '    if (!nx_async_key_poll_due()) return 0;\n    check_for_events( QS_ALLINPUT );\n#else\n'
                                '    check_for_events( QS_ALLINPUT );\n#endif\n'),
    'server sets QS_DRIVER': ('horizon_text', '    unsigned int internal_bits;\n',
                              '    unsigned int internal_bits;\n};\nstatic void f(struct horizon_queue_shm *q) { q->internal_bits |= 1; }\nstruct x {\n'),
    'off by default': ('runtime_text', '        runtime_async_key_poll = 1;\n', '        runtime_async_key_poll = 0;\n'),
    'setting not read': ('runtime_text', 'runtime_async_key_poll = strcmp( poll, "0" ) && strcasecmp( poll, "off" );',
                         '(void)poll;'),
    'never handed over': ('runtime_text', 'setenv( "WINE_NX_ASYNC_KEY_POLL", runtime_async_key_poll ? "1" : "0", 1 );', ''),
}.items():
    changed = dict(texts)
    changed[which] = mutate(texts[which], name, old, new)
    try:
        source(**changed)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: source, {name}')
        continue
    raise AssertionError(f'mutant survived: source, {name}')
print(f'Async key poll check passed; scratch in {work}')
