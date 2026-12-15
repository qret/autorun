#!/usr/bin/env python3
"""Our DXVK 3.x build's shader options (source/dxvk_shader_defaults.h;
runtime.c, runtime_dxvk_shader_defaults).

dxvk.enableGraphicsPipelineLibrary = True goes into dxvk.conf for our build
only -- not Carafe's, not Sarek's, not the authors' releases -- unless
dxvk-pipeline-libraries-only is off or a line so far chose it; the launcher's
option and the game's own dxvk.conf come after and can choose another.
dxvk.shaderCacheKeepEntries = False goes in only with
dxvk-shader-cache-keep-entries off. Each case says a [DXVK] line.

Builds the header and the runtime's function on the host, then mutants of
them, each of which must fail; the runtime's text is checked for where the
function runs and where the settings are read."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source_dir = root / 'source'
runtime = (source_dir / 'runtime.c').read_text(encoding='utf-8')
header = (source_dir / 'dxvk_shader_defaults.h').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='dxvk-shader-defaults.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


defaults = function(runtime, 'static int runtime_dxvk_shader_defaults(')


def runtime_checks(text):
    """After the chunk line, before the launcher's options and the game's
    dxvk.conf; the settings read with the others, on by default."""
    chunk = text.index('                        !runtime_dxvk_chunk_default( selected.version, graphics.text, '
                       'sizeof(graphics.text) ))\n')
    call = text.find('                        !runtime_dxvk_shader_defaults( selected.version, graphics.text, '
                     'sizeof(graphics.text) ))\n')
    options = text.index('dxvk_options_apply( &kv, runtime_dxvk_source, selected.version,', chunk)
    game = text.index('                        strcpy( slash + 1, "dxvk.conf" );\n', options)
    return (chunk < call < options < game and '#include "dxvk_shader_defaults.h"' in text and
            'runtime_dxvk_pipeline_libraries_only = wine_nx_config_bool( &runtime_config, '
            '"dxvk-pipeline-libraries-only", 1 );' in text and
            'runtime_dxvk_cache_keep = wine_nx_config_bool( &runtime_config, "dxvk-shader-cache-keep-entries", 1 );'
            in text)


assert runtime_checks(runtime), 'the runtime does not run the shader defaults where it should'
for name, text in (
        ('after the launcher\'s options', runtime.replace(
            '                    if (selected.installed &&\n'
            '                        !runtime_dxvk_shader_defaults( selected.version, graphics.text, sizeof(graphics.text) ))\n',
            '                    if (0)\n', 1)),
        ('libraries off by default', runtime.replace('"dxvk-pipeline-libraries-only", 1 );',
                                                     '"dxvk-pipeline-libraries-only", 0 );', 1)),
        ('cache keeping off by default', runtime.replace('"dxvk-shader-cache-keep-entries", 1 );',
                                                         '"dxvk-shader-cache-keep-entries", 0 );', 1))):
    assert text != runtime, f'mutant did not apply: {name}'
    assert not runtime_checks(text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

CASES = r'''
static char lines[4096];
static void log_line( const char *fmt, ... )
{
    size_t n = strlen( lines );
    va_list a;
    va_start( a, fmt );
    vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a );
    va_end( a );
    strcat( lines, "\n" );
}

/* As the launcher's (launcher_dxvk.c): appended when it fits. */
static int launcher_dxvk_config_add( char *conf, size_t size, const char *text, size_t length )
{
    size_t used = strlen( conf );
    if (used + length + 1 > size) return 0;
    memcpy( conf + used, text, length );
    conf[used + length] = 0;
    return 1;
}

%(defaults)s

#define CHECK( what, cond ) do { if (!(cond)) { printf( "FAIL %s\nconf:\n%s\nlog:\n%s", what, conf, lines ); \
                                                exit( 1 ); } } while (0)

static char conf[512];

static int go( int source, const char *version, const char *before, size_t size )
{
    runtime_dxvk_source = source;
    snprintf( conf, sizeof(conf), "%s", before );
    lines[0] = 0;
    return runtime_dxvk_shader_defaults( version, conf, size );
}

int main( void )
{
    /* Ours, both on: the libraries line, the cache kept and said so. */
    CHECK( "ours", go( DXVK_SOURCE_OFFICIAL, "3.1.1-autorun", "dxvk.maxChunkSize = 32\n", sizeof(conf) ) );
    CHECK( "ours: line", !strcmp( conf, "dxvk.maxChunkSize = 32\ndxvk.enableGraphicsPipelineLibrary = True\n" ) );
    CHECK( "ours: said", strstr( lines, "[DXVK] 3.1.1-autorun: dxvk.enableGraphicsPipelineLibrary = True -- " ) &&
                         strstr( lines, "[DXVK] 3.1.1-autorun: shader cache entries kept" ) );
    /* Not ours: nothing written, nothing said. */
    CHECK( "carafe", go( DXVK_SOURCE_OFFICIAL, "3.1.1-carafe-autorun", "", sizeof(conf) ) && !conf[0] && !lines[0] );
    CHECK( "authors'", go( DXVK_SOURCE_OFFICIAL, "3.1.1", "", sizeof(conf) ) && !conf[0] && !lines[0] );
    CHECK( "sarek", go( DXVK_SOURCE_SAREK, "1.14.1-autorun", "", sizeof(conf) ) && !conf[0] && !lines[0] );
    CHECK( "2.x of ours", go( DXVK_SOURCE_OFFICIAL, "2.7.1-autorun", "", sizeof(conf) ) && !conf[0] && !lines[0] );
    /* A profile's line first: left as it is. */
    CHECK( "profile", go( DXVK_SOURCE_OFFICIAL, "3.1.1-autorun", "  dxvk.enableGraphicsPipelineLibrary = False\n",
                          sizeof(conf) ) );
    CHECK( "profile: kept", !strcmp( conf, "  dxvk.enableGraphicsPipelineLibrary = False\n" ) &&
                            strstr( lines, "as the game's profile chose" ) );
    /* The switches off. */
    runtime_dxvk_pipeline_libraries_only = 0;
    runtime_dxvk_cache_keep = 0;
    CHECK( "off", go( DXVK_SOURCE_OFFICIAL, "3.1.1-autorun", "", sizeof(conf) ) );
    CHECK( "off: lines", !strcmp( conf, "dxvk.shaderCacheKeepEntries = False\n" ) );
    CHECK( "off: said", strstr( lines, "left to DXVK, optimized pipelines compiled again in the background "
                                       "(dxvk-pipeline-libraries-only off)" ) &&
                        strstr( lines, "as upstream (dxvk-shader-cache-keep-entries off)" ) );
    CHECK( "off, profile's cache line", go( DXVK_SOURCE_OFFICIAL, "3.1.1-autorun",
                                            "dxvk.shaderCacheKeepEntries = True\n", sizeof(conf) ) &&
           !strcmp( conf, "dxvk.shaderCacheKeepEntries = True\n" ) &&
           strstr( lines, "dxvk.shaderCacheKeepEntries as the game's profile chose" ) );
    runtime_dxvk_pipeline_libraries_only = 1;
    runtime_dxvk_cache_keep = 1;
    /* No room: refused, as the chunk line is. */
    CHECK( "no room", !go( DXVK_SOURCE_OFFICIAL, "3.1.1-autorun", "", 20 ) );
    printf( "dxvk shader defaults: ours, Carafe's, the authors', Sarek, 2.x, a profile's line, off, no room\n" );
    return 0;
}
'''


def run(name, header_text, defaults_text):
    tree = work / name
    tree.mkdir()
    (tree / 'dxvk_shader_defaults.h').write_text(header_text)
    (tree / 'low_memory.h').write_text((source_dir / 'low_memory.h').read_text(encoding='utf-8'))
    source = ('#include <stdarg.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
              'enum dxvk_source { DXVK_SOURCE_OFFICIAL, DXVK_SOURCE_SAREK, DXVK_SOURCE_GPLASYNC };\n'
              'static enum dxvk_source runtime_dxvk_source;\n'
              'static int runtime_dxvk_pipeline_libraries_only = 1, runtime_dxvk_cache_keep = 1;\n'
              '#include "dxvk_shader_defaults.h"\n'
              + CASES.replace('%(defaults)s', defaults_text))
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


result = run('original', header, defaults)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

H, D = 'header', 'defaults'
mutants = [
    ('Carafe\'s taken', H, ' &&\n           !strstr( version, "-carafe-" );', ';'),
    ('any version of ours', H, " && version[0] == '3' && version[1] == '.'", ''),
    ('Sarek taken', H, 'return low_memory_own_dxvk( official, version )', 'return low_memory_own_dxvk( 1, version )'),
    ('a profile\'s line overridden', H, '    if (low_memory_conf_sets( conf, option )) return DXVK_SHADER_CHOSEN;\n', ''),
    ('the switch ignored', H, '    if (!setting) return DXVK_SHADER_OFF;\n', ''),
    ('GPL False', H, '"dxvk.enableGraphicsPipelineLibrary = True\\n"', '"dxvk.enableGraphicsPipelineLibrary = False\\n"'),
    ('cache line with the switch on', D, 'dxvk_shader_default( !runtime_dxvk_cache_keep,', 'dxvk_shader_default( runtime_dxvk_cache_keep,'),
    ('no room taken as written', D, 'sizeof(DXVK_GPL_LINE) - 1 )) return 0;', 'sizeof(DXVK_GPL_LINE) - 1 )) return 1;'),
    ('nothing said when not ours', D, '    case DXVK_SHADER_NOT_OURS:\n        return 1;\n', '    case DXVK_SHADER_NOT_OURS:\n'),
]
for name, where, old, new in mutants:
    texts = {H: header, D: defaults}
    assert texts[where].count(old) == 1, f'mutant does not apply once: {name}'
    texts[where] = texts[where].replace(old, new, 1)
    result = run(re.sub(r'[^A-Za-z0-9]+', '-', name), texts[H], texts[D])
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')
print(f'DXVK shader defaults check passed; scratch in {work}')
sys.exit(0)
