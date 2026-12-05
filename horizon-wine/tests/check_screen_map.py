#!/usr/bin/env python3
"""The touch screen onto a scaled Vulkan picture (horizon-wine/source/screen_map.h).

Built on the host: Mewgenics' 480x360 window shown as 960x720 in the middle of
the screen, handheld and docked, integer scaling, a picture wider than the
screen and one of the screen's own size; points on the bars go to the
picture's edge and a point maps back where it came from. Then the uses are
checked in the source: win32u sends the touch through the map, the arrow
comes back through it, a scaled Vulkan swapchain and an OpenGL frame shown on
the screen set it and forget it. All of it only with screen-fit on: the
runtime leaves WINE_NX_SCREEN_FIT at 0 unless the game's settings or
screen-fit.txt ask, win32u reads it (built here from winnx_drv.c), and off
OpenGL frames stand 1:1 at the window as before. Each mutant must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/screen_map.h').read_text()
drv = (root / 'dlls/win32u/winnx_drv.c').read_text()
vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
gl = (root / 'dlls/win32u/opengl.c').read_text()
nx_gl = (root / 'dlls/win32u/winnx_opengl.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
work = Path(tempfile.mkdtemp(prefix='screen-map-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include "screen_map.h"

static void to_client( const struct screen_map *map, int x, int y, int w, int h, int want_x, int want_y )
{
    int cx, cy;

    screen_map_to_client( map, x, y, w, h, &cx, &cy );
    if (cx != want_x || cy != want_y) fprintf( stderr, "%d,%d -> %d,%d, not %d,%d\n", x, y, cx, cy, want_x, want_y );
    assert( cx == want_x && cy == want_y );
}

int main( void )
{
    struct screen_map map;
    int x, y, cx, cy;

    /* Mewgenics: 480x360 on a 1280x720 screen is 960x720 from x 160. */
    assert( screen_map_set( &map, 480, 360, 1280, 720, 1280, 720, 0, 0 ) );
    assert( map.left == 160 && map.top == 0 && map.width == 960 && map.height == 720 );
    to_client( &map, 640, 360, 480, 360, 240, 180 );
    to_client( &map, 160, 0, 480, 360, 0, 0 );
    to_client( &map, 1119, 719, 480, 360, 479, 359 );
    /* The touches the log had "over no window": on the picture now, and a
     * bar goes to the nearest edge. */
    to_client( &map, 199, 466, 480, 360, 19, 233 );
    to_client( &map, 91, 450, 480, 360, 0, 225 );
    to_client( &map, 1158, 453, 480, 360, 479, 226 );
    /* And back, for the arrow: the middle of the client pixel. */
    screen_map_to_screen( &map, 240, 180, 480, 360, &x, &y );
    assert( x == 641 && y == 361 );
    for (cx = 0; cx < 480; cx += 7)
        for (cy = 0; cy < 360; cy += 5)
        {
            screen_map_to_screen( &map, cx, cy, 480, 360, &x, &y );
            to_client( &map, x, y, 480, 360, cx, cy );
        }
    /* Docked: the screen buffers are 1920x1080, the touch still 1280x720. */
    assert( screen_map_set( &map, 480, 360, 1920, 1080, 1280, 720, 0, 0 ) );
    assert( map.left == 160 && map.width == 960 && map.height == 720 );
    to_client( &map, 640, 360, 480, 360, 240, 180 );
    /* A client area larger than the picture's own pixels. */
    to_client( &map, 640, 360, 960, 720, 480, 360 );
    /* Integer scaling: 800x600 fits once, in the middle. */
    assert( screen_map_set( &map, 800, 600, 1280, 720, 1280, 720, 1, 1 ) );
    assert( map.left == 240 && map.top == 60 && map.width == 800 && map.height == 600 );
    to_client( &map, 240, 60, 800, 600, 0, 0 );
    /* Without it 800x600 fills the height: 960x720 again. */
    assert( screen_map_set( &map, 800, 600, 1280, 720, 1280, 720, 0, 0 ) );
    assert( map.left == 160 && map.width == 960 );
    /* Wider than the screen: bars above and below. */
    assert( screen_map_set( &map, 2560, 1080, 1280, 720, 1280, 720, 0, 0 ) );
    assert( map.left == 0 && map.width == 1280 && map.top > 89 && map.top < 91 );
    to_client( &map, 640, 0, 2560, 1080, 1281, 0 );
    /* The screen's own size: one to one. */
    assert( screen_map_set( &map, 1280, 720, 1280, 720, 1280, 720, 0, 0 ) );
    to_client( &map, 91, 450, 1280, 720, 91, 450 );
    /* Nothing to map. */
    assert( !screen_map_set( &map, 0, 360, 1280, 720, 1280, 720, 0, 0 ) && !map.on );

    /* Every size of window on every screen: the picture fits, keeps its
     * proportions, is centred and touches an edge of the screen on both
     * sides of one axis; its corners are the client's, and every point maps
     * back where it came from. */
    {
        static const unsigned int pictures[][2] = { { 480, 360 }, { 640, 480 }, { 800, 600 }, { 1024, 768 },
            { 1280, 720 }, { 1366, 768 }, { 1920, 1080 }, { 2560, 1080 }, { 720, 1280 }, { 1000, 1000 },
            { 320, 200 }, { 3840, 2160 } };
        static const unsigned int screens[][2] = { { 1280, 720 }, { 1920, 1080 } };
        /* The pointer's pixels: the touch screen's, and a pointer of another size. */
        static const int pointers[][2] = { { 1280, 720 }, { 1920, 1080 } };
        unsigned int p, q, r, whole;

        for (p = 0; p < sizeof(pictures) / sizeof(pictures[0]); p++)
            for (q = 0; q < sizeof(screens) / sizeof(screens[0]); q++)
                for (r = 0; r < sizeof(pointers) / sizeof(pointers[0]); r++)
                for (whole = 0; whole < 2; whole++)
                {
                    unsigned int w = pictures[p][0], h = pictures[p][1];
                    int pw = pointers[r][0], ph = pointers[r][1];
                    double ratio = (double)w / h;

                    assert( screen_map_set( &map, w, h, screens[q][0], screens[q][1], pw, ph, 0, whole ) );
                    assert( map.left >= 0 && map.top >= 0 && map.left + map.width <= pw + 0.001 &&
                            map.top + map.height <= ph + 0.001 );
                    assert( fabs( map.width / map.height - ratio ) < 0.02 * ratio );
                    assert( fabs( map.left * 2 + map.width - pw ) < 2.0 && fabs( map.top * 2 + map.height - ph ) < 2.0 );
                    assert( map.width > pw - 2 || map.height > ph - 2 );
                    /* The picture's first screen pixel holds the client's first
                     * (several of them when the picture is smaller). */
                    screen_map_to_client( &map, (int)floor( map.left + 0.5 ), (int)floor( map.top + 0.5 ), w, h,
                                          &cx, &cy );
                    assert( cx >= 0 && cx <= (int)(w / map.width) && cy >= 0 && cy <= (int)(h / map.height) );
                    screen_map_to_client( &map, (int)ceil( map.left + map.width ) - 1,
                                          (int)ceil( map.top + map.height ) - 1, w, h, &cx, &cy );
                    assert( cx <= (int)w - 1 && cx >= (int)w - 2 - (int)(w / map.width) );
                    assert( cy <= (int)h - 1 && cy >= (int)h - 2 - (int)(h / map.height) );
                    /* Back and forth, where the picture is not smaller than
                     * the client (a smaller one has fewer pixels than it). */
                    if (map.width < w || map.height < h) continue;
                    for (cx = 0; cx < (int)w; cx += w / 7 + 1)
                        for (cy = 0; cy < (int)h; cy += h / 5 + 1)
                        {
                            screen_map_to_screen( &map, cx, cy, w, h, &x, &y );
                            to_client( &map, x, y, w, h, cx, cy );
                        }
                }
    }
    puts( "screen map: picture placed as the blit does, touches into the window and back passed" );
    return 0;
}
'''


def uses(drv_text, vulkan_text, gl_text, nx_gl_text, runtime_text):
    """The touch goes through the map, the arrow comes back, a scaled swapchain
    and a frame on the screen set it and forget it -- all behind screen-fit,
    which is off unless the game asks; off, the OpenGL frame stands as before."""
    send = drv_text.find('    wine_nx_screen_to_desktop( &x, &y );\n')
    first_send = drv_text.find('wine_nx_send_mouse( x, y, (placed ? MOUSEEVENTF_MOVE : 0) | first );')
    scaled = vulkan_text.find('    if (swapchain->fshack_dpi)\n        wine_nx_screen_map_set( surface->hwnd, swapchain,')
    return (send != -1 and first_send != -1 and send < first_send and
            'wine_nx_desktop_to_screen( &screen_x, &screen_y );\n            wine_nx_pointer_follow( screen_x, screen_y );' in drv_text and
            '    wine_nx_desktop_to_screen( &x, &y );\n    wine_nx_pointer_set_pos( x, y );' in drv_text and
            '    if (!wine_nx_screen_fit()) return;\n    wine_nx_cursor_state(' in drv_text and
            '    map_window_points( hwnd, 0, (POINT *)client, 2, dpi );' in drv_text and
            scaled != -1 and vulkan_text.count('wine_nx_screen_map_set( surface->hwnd, swapchain,') == 1 and
            '    wine_nx_screen_map_forget( swapchain );' in vulkan_text and
            'if (wine_nx_screen_fit() && wine_nx_gl_is_screen( target ) &&\n            screen_map_set( &map, src.cx, src.cy, screen_width, screen_height, screen_width, screen_height, 0, 1 ))' in gl_text and
            '            dst.cx = (int)map.width;' in gl_text and
            '        else if (client_surface_screen_rect( drawable->client, &screen_rect ))' in gl_text and
            'wine_nx_screen_map_set( drawable->client->hwnd, drawable, src.cx, src.cy,' in gl_text and
            '    wine_nx_screen_map_forget( drawable );' in gl_text and
            'wine_nx_screen_fit() &&\n                     wine_nx_gl_needs_framebuffer( drawable ))' in gl_text and
            'return base->virtual_size.cx != width || base->virtual_size.cy != height;' in nx_gl_text and
            'return base->funcs == &nx_drawable_funcs && impl_from_opengl_drawable( base )->screen;' in nx_gl_text and
            '        runtime_screen_fit = 0;\n' in runtime_text and
            '"%.*sscreen-fit.txt"' in runtime_text and
            'setenv( "WINE_NX_SCREEN_FIT", runtime_screen_fit ? "1" : "0", 1 );' in runtime_text and
            'log_line( "[NXINPUT] screen-fit: %s (%s)"' in runtime_text)


FIT_TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
%(function)s
int main( int argc, char **argv )
{
    int want = atoi( argv[1] );
    if (argc > 2) setenv( "WINE_NX_SCREEN_FIT", argv[2], 1 );
    assert( wine_nx_screen_fit() == want && wine_nx_screen_fit() == want );
    return 0;
}
'''


def fit_switch(drv_text):
    """wine_nx_screen_fit from winnx_drv.c: off unset and at 0, on at 1."""
    start = drv_text.find('int wine_nx_screen_fit( void )\n{')
    end = drv_text.find('\n}\n', start) + 3
    if start == -1:
        return False
    tree = Path(tempfile.mkdtemp(prefix='fit-', dir=work))
    (tree / 'fit.c').write_text(FIT_TEST % {'function': drv_text[start:end]})
    if subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', str(tree / 'fit.c'), '-o', str(tree / 'fit')],
                      capture_output=True).returncode:
        return False
    env = {k: v for k, v in os.environ.items() if k != 'WINE_NX_SCREEN_FIT'}
    cases = [('0', None), ('0', '0'), ('0', ''), ('1', '1')]
    return all(subprocess.run([str(tree / 'fit'), want] + ([value] if value is not None else []),
                              env=env).returncode == 0 for want, value in cases)


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'screen_map.h').write_text(text)
    (tree / 'test.c').write_text(TEST)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-fsanitize=address,undefined', f'-I{tree}',
                            str(tree / 'test.c'), '-o', str(tree / 'test'), '-lm'], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert fit_switch(drv), 'WINE_NX_SCREEN_FIT is not read as off by default and on at 1'
print('screen-fit: off unless WINE_NX_SCREEN_FIT=1 passed')
assert uses(drv, vulkan, gl, nx_gl, runtime), 'the touch, the arrow or the swapchain does not use the map'
print('win32u: touch, arrow and swapchains go through the map passed')

mutants = {
    'stretched, no aspect': ('header', 'scale = fmin( (double)host_width / image_width, (double)host_height / image_height );',
                             'scale = (double)host_width / image_width;'),
    'not centred': ('header', '        left = (host_width - width) / 2;\n', '        left = 0;\n'),
    'docked size taken for the touch': ('header', 'map->left = left * pointer_width / host_width;',
                                        'map->left = left;'),
    'bars not clamped': ('header', '    if (whole < 0) return 0;\n', ''),
    'integer scale not whole': ('header', '    if (integer && scale >= 1.0) scale = floor( scale );\n', ''),
    'client size ignored': ('header', '(x + 0.5 - map->left) * client_width / map->width',
                            '(x + 0.5 - map->left) * 480 / map->width'),
    'touch sent unmapped': ('drv', '    wine_nx_screen_to_desktop( &x, &y );\n', ''),
    'arrow not mapped back': ('drv', '            wine_nx_desktop_to_screen( &screen_x, &screen_y );\n', ''),
    'map kept after the swapchain': ('vulkan', '    wine_nx_screen_map_forget( swapchain );\n', ''),
    'size of Mewgenics built in': ('header', 'scale = fmin( (double)host_width / image_width, (double)host_height / image_height );',
                                   'scale = fmin( (double)host_width / 480, (double)host_height / 360 );'),
    'screen of 1280x720 built in': ('header', 'map->left = left * pointer_width / host_width;',
                                    'map->left = left * 1280 / host_width;'),
    'OpenGL picture at the window, 1:1': ('gl', '            dst.cx = (int)map.width;\n', '            dst.cx = src.cx;\n'),
    'on by default': ('runtime', '        runtime_screen_fit = 0;\n', '        runtime_screen_fit = 1;\n'),
    'unset read as on': ('drv', 'fit = value && *value && strcmp( value, "0" );', 'fit = !value || strcmp( value, "0" );'),
    'touch mapped with the switch off': ('drv', '    if (!wine_nx_screen_fit()) return;\n    wine_nx_cursor_state(',
                                         '    wine_nx_cursor_state('),
    'OpenGL fitted with the switch off': ('gl', 'if (wine_nx_screen_fit() && wine_nx_gl_is_screen( target ) &&',
                                          'if (wine_nx_gl_is_screen( target ) &&'),
    'placement gone': ('gl', '        else if (client_surface_screen_rect( drawable->client, &screen_rect ))',
                           '        else if (0)'),
    'a hidden pbuffer moves the touch': ('gl', 'if (wine_nx_screen_fit() && wine_nx_gl_is_screen( target ) &&',
                                         'if (wine_nx_screen_fit() &&'),
    'unscaled swapchains mapped': ('vulkan', '    if (swapchain->fshack_dpi)\n        wine_nx_screen_map_set( surface->hwnd, swapchain,',
                                   '    if (1)\n        wine_nx_screen_map_set( surface->hwnd, swapchain,'),
    'child window offset by its parent': ('drv', '    map_window_points( hwnd, 0, (POINT *)client, 2, dpi );\n', ''),
    'no screen-fit.txt': ('runtime', '"%.*sscreen-fit.txt"', '"%.*sscreen-fit-off.txt"'),
    'OpenGL map kept after its framebuffer': ('gl', '    wine_nx_screen_map_forget( drawable );\n', ''),
    'OpenGL window drawn into the whole screen': ('nx_gl', 'return base->virtual_size.cx != width || base->virtual_size.cy != height;',
                                                  'return FALSE;'),
}
for name, (where, old, new) in mutants.items():
    texts = {'header': header, 'drv': drv, 'vulkan': vulkan, 'gl': gl, 'nx_gl': nx_gl, 'runtime': runtime}
    assert texts[where].count(old) == 1, name
    texts[where] = texts[where].replace(old, new)
    if where == 'header':
        failed = run(name.replace(' ', '-').replace(',', ''), texts['header']).returncode != 0
    else:
        failed = (not fit_switch(texts['drv']) or
                  not uses(texts['drv'], texts['vulkan'], texts['gl'], texts['nx_gl'], texts['runtime']))
    assert failed, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'screen map check passed; scratch in {work}')
