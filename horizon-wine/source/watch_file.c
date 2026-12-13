/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The watch file (runtime.c, runtime_watch_look; watch_rules.h): a few lines
 * the stall watch writes to the card every five seconds, which must get there
 * while the log cannot. The log goes through newlib's FILE, the SD cache
 * (sd_cache.c, under sd_cache_mutex) and log_mutex, and libnx sends its FS
 * requests on a pool of three sessions that a thread waits for when all are
 * out (sessionmgrAttachClient in fsFileWrite). Any of those can be what
 * stopped, so this file goes past all of them: its own session of the FS
 * service, cloned at open as file pages read theirs (file_pages_io.c), the
 * file opened on that session and written with fsFileWrite in place.
 *
 * Only one thread writes (the stall watch), and runtime.c opens the file
 * before that thread is told it may. TLS, where the thread may have a request
 * half built, is put back as found, and wine_nx_file_pages_io tells the IPC
 * wrappers (file_pages_native.c) to leave these requests alone: they would
 * take mapping_mutex to look at the buffers, and the buffers here are the
 * runtime's own, never given up. Nothing here allocates.
 */
#include <switch.h>
#include <string.h>
#include <switch/runtime/devices/fs_dev.h>

#include "watch_rules.h"

extern __thread unsigned int wine_nx_file_pages_io;

static Service watch_session;
static FsFile watch_handle;
static int watch_open;
static char watch_blank[WATCH_DUMP_SIZE];

/* Creates the file at its full size, or takes the one an earlier run left,
 * and blanks it: a record of the last run must not read as one of this. */
int wine_nx_watch_file_open( const char *path )
{
    char translated[FS_MAX_PATH];
    unsigned char ipc[0x100];
    FsFileSystem *device, isolated;
    unsigned int offset;
    int ret = -1;

    if (__atomic_load_n( &watch_open, __ATOMIC_ACQUIRE )) return 0;
    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    if (!serviceIsActive( &watch_session ) && R_FAILED( serviceClone( fsGetServiceSession(), &watch_session ) ))
        goto done;
    if (fsdevTranslatePath( path, &device, translated )) goto done;
    if (device->s.session != fsGetServiceSession()->session || !device->s.object_id) goto done;
    isolated = *device;
    isolated.s.session = watch_session.session;
    isolated.s.own_handle = 0;
    fsFsCreateFile( &isolated, translated, WATCH_FILE_SIZE, 0 );   /* there already is one: fine */
    if (R_FAILED( fsFsOpenFile( &isolated, translated, FsOpenMode_Read | FsOpenMode_Write, &watch_handle ) ))
        goto done;
    if (R_FAILED( fsFileSetSize( &watch_handle, WATCH_FILE_SIZE ) )) goto closed;
    for (offset = 0; offset < sizeof(watch_blank); offset += WATCH_RECORD_SIZE)
        watch_pad( watch_blank + offset, WATCH_RECORD_SIZE, "" );
    for (offset = 0; offset < WATCH_FILE_SIZE; offset += sizeof(watch_blank))
        if (R_FAILED( fsFileWrite( &watch_handle, offset, watch_blank, sizeof(watch_blank), FsWriteOption_None ) ))
            goto closed;
    if (R_FAILED( fsFileFlush( &watch_handle ) )) goto closed;
    __atomic_store_n( &watch_open, 1, __ATOMIC_RELEASE );
    ret = 0;
    goto done;
closed:
    fsFileClose( &watch_handle );
done:
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
    return ret;
}

/* `size` bytes at `offset`, flushed with the write: a console that stops a
 * second later still has them. */
int wine_nx_watch_file_write( unsigned int offset, const void *data, unsigned int size )
{
    unsigned char ipc[0x100];
    Result rc;

    if (!__atomic_load_n( &watch_open, __ATOMIC_ACQUIRE ) || offset + size > WATCH_FILE_SIZE) return -1;
    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    rc = fsFileWrite( &watch_handle, offset, data, size, FsWriteOption_Flush );
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
    return R_SUCCEEDED( rc ) ? 0 : -1;
}

void wine_nx_watch_file_close( void )
{
    unsigned char ipc[0x100];

    if (!__atomic_exchange_n( &watch_open, 0, __ATOMIC_ACQ_REL )) return;
    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    fsFileClose( &watch_handle );
    serviceClose( &watch_session );
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
}
