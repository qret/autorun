#!/usr/bin/env python3
# runtime.c, runtime_restart_for_layout: a 32-bit game in a process whose low
# addresses the kernel's regions took (Test Drive Unlimited) starts again
# in a new process, at most RUNTIME_LAYOUT_RETRIES times in a row, and only as
# an application. Cut out of runtime.c and run against stubs.
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'source/runtime.c').read_text()

def function(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

defines = ''.join(m + '\n' for m in re.findall(r'#define RUNTIME_LAYOUT_RETR\w+ .*', source))
assert 'RUNTIME_LAYOUT_RETRIES 3' in defines

fixture = r'''
#include <assert.h>
#include <setjmp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int Result;
enum { AppletType_Application = 1, AppletType_LibraryApplet = 2 };
static char dir[256];
#define WINE_NX_RUNTIME_ROOT dir
static int applet_type = AppletType_Application, restarts, refuse;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static FILE *log_file;
static int appletGetAppletType(void) { return applet_type; }
static jmp_buf process_end;
/* A new process ends this one: back to the test. */
static Result appletRestartProgram(const void *buffer, unsigned long size)
{ assert(!buffer && !size); restarts++; if (!refuse) longjmp(process_end, 1); return 0x1234; }
static void restart(const char *target, const char *why);
static void log_line(const char *format, ...) { (void)format; }
static int write_line(const char *path, const char *text)
{ FILE *f = fopen(path, "w"); if (!f) return 0; fprintf(f, "%s\n", text); return !fclose(f); }
static int read_first_line(const char *path, char *line, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(line, size, f)) { fclose(f); return 0; }
    fclose(f);
    line[strcspn(line, "\r\n")] = 0;
    return 1;
}
static int exists(const char *name)
{ char path[300]; FILE *f; snprintf(path, sizeof(path), "%s/%s", dir, name); f = fopen(path, "r"); if (f) fclose(f); return f != NULL; }
'''
fixture += defines.replace('WINE_NX_RUNTIME_ROOT "/layout-retries.txt"', '"layout-retries.txt"')
fixture += function('static int runtime_layout_retries(')
fixture += function('static void runtime_restart_for_layout(')
fixture += r'''
static void restart(const char *target, const char *why)
{
    if (!setjmp(process_end)) runtime_restart_for_layout(target, why);
}
int main(int argc, char **argv)
{
    char line[64];
    assert(argc == 2);
    snprintf(dir, sizeof(dir), "%s", argv[1]);
    assert(!chdir(dir));
    /* Three new processes in a row, the game left in run-next.txt each time. */
    for (int i = 1; i <= 3; i++)
    {
        restart("sdmc:/games/tdu/TestDriveUnlimited.exe", "180 MB free below 2 GB");
        assert(restarts == i && runtime_layout_retries() == i);
        assert(read_first_line("run-next.txt", line, sizeof(line)) && !strcmp(line, "sdmc:/games/tdu/TestDriveUnlimited.exe"));
        remove("run-next.txt");
    }
    /* Then it starts where it is, and the count is gone. */
    restart("sdmc:/games/tdu/TestDriveUnlimited.exe", "180 MB free below 2 GB");
    assert(restarts == 3 && !runtime_layout_retries() && !exists("layout-retries.txt") && !exists("run-next.txt"));
    /* Not an application: no new process can be asked for. */
    applet_type = AppletType_LibraryApplet;
    restart("x.exe", "why");
    assert(restarts == 3 && !exists("layout-retries.txt") && !exists("run-next.txt"));
    /* The console refuses: nothing is left behind for the next start. */
    applet_type = AppletType_Application;
    refuse = 1;
    restart("x.exe", "why");
    assert(restarts == 4 && !exists("layout-retries.txt") && !exists("run-next.txt"));
    puts("Layout retry: three new processes at most, only as an application, nothing left when refused passed");
    return 0;
}
'''
fixture = fixture.replace('#include <stdlib.h>\n', '#include <stdlib.h>\n#include <unistd.h>\n', 1)
fixture = fixture.replace('WINE_NX_RUNTIME_ROOT "/run-next.txt"', '"run-next.txt"')
with tempfile.TemporaryDirectory(prefix='autorun-layout-retry-') as directory:
    directory = Path(directory)
    (directory / 'retry.c').write_text(fixture)
    work = directory / 'card'
    work.mkdir()
    subprocess.run([os.environ.get('CC', 'cc'), '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    str(directory / 'retry.c'), '-o', str(directory / 'retry')], check=True)
    sys.exit(subprocess.run([str(directory / 'retry'), str(work)]).returncode)
