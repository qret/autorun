#!/usr/bin/env python3
"""The Windows system locale for programs without Unicode
(horizon-wine/source/windows_locale.h; runtime.c, wine_nx_windows_locale;
dlls/ntdll/unix/env.c, init_locale): the console's language, or the game's
locale= setting, with formats left American English and a locale given
through LC_ALL kept. The header's functions and init_locale's Switch block,
as they are in the source, run on the host; the runtime's order is read from
the source. Then makes sure a few mutants fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
work = Path(tempfile.mkdtemp(prefix='windows-locale-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
header = (root / 'horizon-wine/source/windows_locale.h').read_text()
env = (root / 'dlls/ntdll/unix/env.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()


def switch_block(text):
    start = text.index('#ifdef __SWITCH__\n    /* There is no LANG here')
    end = text.index('#endif\n', start)
    return text[start:end + len('#endif\n')]


test = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>

@HEADER@

#define LOCALE_NAME_MAX_LENGTH 85
static char system_locale[LOCALE_NAME_MAX_LENGTH];
static char user_locale[LOCALE_NAME_MAX_LENGTH];

static void init_locale_switch( void )
{
#define __SWITCH__
@BLOCK@
}

static const char *chosen;
static char traced[256];
const char *wine_nx_windows_locale( void ) { return chosen; }
void wine_nx_runtime_trace( const char *msg ) { snprintf( traced, sizeof(traced), "%s", msg ); }

static void locale_from( const char *system, const char *user, const char *runtime )
{
    strcpy( system_locale, system );
    strcpy( user_locale, user );
    chosen = runtime;
    traced[0] = 0;
    init_locale_switch();
}

int main( void )
{
    static const char *const expected[] =
    {
        "ja-JP", "en-US", "fr-FR", "de-DE", "it-IT", "es-ES", "zh-CN", "ko-KR", "nl-NL", "pt-PT",
        "ru-RU", "zh-TW", "en-US", "fr-CA", "es-MX", "zh-CN", "zh-TW", "pt-BR",
    };
    int i;

    /* Every language of libnx's SetLanguage, and none or one not known. */
    for (i = 0; i < 18; i++) assert( !strcmp( windows_locale_for_console_language( i ), expected[i] ) );
    assert( !strcmp( windows_locale_for_console_language( -1 ), "en-US" ) );
    assert( !strcmp( windows_locale_for_console_language( 18 ), "en-US" ) );

    /* What locale= may name. */
    assert( windows_locale_name_valid( "ru-RU" ) && windows_locale_name_valid( "ja-JP" ) );
    assert( windows_locale_name_valid( "sr-Latn-RS" ) && windows_locale_name_valid( "ru" ) );
    assert( !windows_locale_name_valid( "" ) && !windows_locale_name_valid( NULL ) );
    assert( !windows_locale_name_valid( "auto" ) && !windows_locale_name_valid( "Auto" ) );
    assert( !windows_locale_name_valid( "ru_RU" ) && !windows_locale_name_valid( "ru-" ) );
    assert( !windows_locale_name_valid( "-RU" ) && !windows_locale_name_valid( "ru--RU" ) );
    assert( !windows_locale_name_valid( "ru RU" ) && !windows_locale_name_valid( "abcdefghi" ) );
    assert( !windows_locale_name_valid( "abcdefgh-abcdefgh-abcdefgh" ) );

    /* The runtime's choice is the system locale; formats stay American. */
    locale_from( "", "", "ru-RU" );
    assert( !strcmp( system_locale, "ru-RU" ) && !strcmp( user_locale, "en-US" ) );
    assert( strstr( traced, "[NLS] Wine's system locale ru-RU, user locale en-US" ) );
    /* A locale from LC_ALL stays, and so does a user locale from it. */
    locale_from( "de-DE", "", "ru-RU" );
    assert( !strcmp( system_locale, "de-DE" ) && !user_locale[0] );
    locale_from( "", "fr-FR", "ja-JP" );
    assert( !strcmp( system_locale, "ja-JP" ) && !strcmp( user_locale, "fr-FR" ) );
    /* No runtime, or a name too long for Wine: as before. */
    locale_from( "", "", NULL );
    assert( !system_locale[0] && !user_locale[0] && strstr( traced, "system locale en-US" ) );
    locale_from( "", "", "a-very-long-name-that-goes-past-the-end-of-wine-s-own-buffer-of-locale-names-and-then-some-more-of-it" );
    assert( !system_locale[0] && !user_locale[0] );
    printf( "Windows locale: every console language, locale= names, the system locale set and formats kept\n" );
    return 0;
}
'''


def run(name, header_text, env_text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(test.replace('@HEADER@', header_text).replace('@BLOCK@', switch_block(env_text)))
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', str(tree / 'test.c'),
                    '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60).returncode


def runtime_checks(text):
    # The game's locale= read with its settings, the locale chosen from it or
    # the console before the game's log and Wine, and said in the log.
    reset = text.index('        runtime_locale_setting[0] = 0;\n')
    read = text.index('launcher_kv_get( &kv, "locale", runtime_locale_setting, sizeof(runtime_locale_setting) )')
    choose = text.index('windows_locale_name_valid( runtime_locale_setting ) ? runtime_locale_setting\n'
                        '                  : windows_locale_for_console_language( runtime_console_language ) );')
    block = text[text.rindex("/* Before Wine starts: the console's language", 0, choose):choose]
    assert 'setGetSystemLanguage( &code )' in block and 'setMakeLanguage( code, &set_language )' in block
    assert 'runtime_console_language = set_language;' in block
    assert block.index('setInitialize()') < block.index('setExit();')
    assert reset < read < choose < text.index('    open_game_log( target );\n') < text.index(
        '    status = runtime_target_machine( target, &target_machine );\n')
    assert 'return runtime_locale[0] ? runtime_locale : NULL;' in text
    assert "[NLS] system locale %s for programs without Unicode, from the console's language" in text


assert run('original', header, env) == 0, 'the locale test fails'
runtime_checks(runtime)
print('Windows locale: the runtime reads locale= and asks the console before Wine starts')

block = switch_block(env)
mutants = {
    'Russian is English': ('header', '"ru-RU", "zh-TW", "en-US" /* British', '"en-US", "zh-TW", "en-US" /* British'),
    'British English is British': ('header', '"en-US" /* British English */', '"en-GB" /* British English */'),
    'one past the list': ('header', '(unsigned int)language >= sizeof', '(unsigned int)language > sizeof'),
    'auto is a name': ('header', 'return part && strcasecmp( name, "auto" );', 'return part;'),
    'parts not checked': ('header', '            if (!part) return 0;\n', ''),
    'LC_ALL overridden': ('env', 'if (!system_locale[0] && chosen', 'if (chosen'),
    'formats follow the language': ('env', '            if (!user_locale[0]) strcpy( user_locale, "en-US" );\n', ''),
    'user locale overridden': ('env', 'if (!user_locale[0]) strcpy', 'strcpy'),
}
for name, (where, old, new) in mutants.items():
    text = header if where == 'header' else block
    assert text.count(old) == 1, name
    if where == 'header':
        failed = run(name.replace(' ', '-'), header.replace(old, new), env)
    else:
        failed = run(name.replace(' ', '-'), header, env.replace(block, block.replace(old, new)))
    assert failed != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'the setting not read': ('            if (!launcher_kv_get( &kv, "locale", runtime_locale_setting, '
                             'sizeof(runtime_locale_setting) ))\n                runtime_locale_setting[0] = 0;\n', ''),
    'the console not asked': ('                runtime_console_language = set_language;\n', ''),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'Windows locale check passed; scratch in {work}')
