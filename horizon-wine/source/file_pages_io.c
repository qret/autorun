/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Reading file pages back from the card (dlls/ntdll/unix/horizon.c,
 * horizon_file_pages.h), on a session of the FS service of their own, as the
 * SD swap reads its store (swap_store.c). A page can be touched in any code:
 * inside the SD cache's lock, inside newlib, in the middle of an IPC request
 * being built in TLS. The read must not wait for any of them, nor disturb the
 * request, so it goes neither through newlib nor through the SD cache, and
 * it puts TLS back as it found it.
 *
 * The files are opened read-only on that session when the first of their
 * pages is given up and closed when the last comes back, at most
 * HANDLES at a time; horizon.c serialises every call under mapping_mutex.
 * Nothing here allocates: the shortage this serves may be under way.
 */
#include <switch.h>
#include <string.h>
#include <switch/runtime/devices/fs_dev.h>

#define HANDLES 32  /* horizon.c's FILE_PAGES_OPEN_MAX */

/* Set while this thread talks to the FS service for file pages: the IPC
 * wrappers (file_pages_native.c) leave those requests alone. */
__thread unsigned int wine_nx_file_pages_io;

static Service session;
static struct { FsFile file; int used; } handles[HANDLES];

int wine_nx_file_pages_open( const char *path, void **io )
{
    char translated[FS_MAX_PATH];
    unsigned char ipc[0x100];
    FsFileSystem *device, isolated;
    unsigned int i;
    int ret = -1;

    for (i = 0; i < HANDLES; i++) if (!handles[i].used) break;
    if (i == HANDLES) return -1;
    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    if (!serviceIsActive( &session ) && R_FAILED( serviceClone( fsGetServiceSession(), &session ) )) goto done;
    if (fsdevTranslatePath( path, &device, translated )) goto done;
    if (device->s.session != fsGetServiceSession()->session || !device->s.object_id) goto done;
    isolated = *device;
    isolated.s.session = session.session;
    isolated.s.own_handle = 0;
    if (R_FAILED( fsFsOpenFile( &isolated, translated, FsOpenMode_Read, &handles[i].file ) )) goto done;
    handles[i].used = 1;
    *io = &handles[i];
    ret = 0;
done:
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
    return ret;
}

int wine_nx_file_pages_read( void *io, unsigned long long offset, void *dst, size_t size )
{
    FsFile *file = &((typeof(handles[0]) *)io)->file;
    unsigned char ipc[0x100];
    char *data = dst;

    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    while (size)
    {
        u64 got = 0;

        if (R_FAILED( fsFileRead( file, offset, data, size, FsReadOption_None, &got ) ) || !got) break;
        offset += got;
        data += got;
        size -= got;
    }
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
    return size ? -1 : 0;
}

void wine_nx_file_pages_close( void *io )
{
    typeof(handles[0]) *handle = io;
    unsigned char ipc[0x100];

    if (!handle || !handle->used) return;
    memcpy( ipc, armGetTls(), sizeof(ipc) );
    wine_nx_file_pages_io++;
    fsFileClose( &handle->file );
    wine_nx_file_pages_io--;
    memcpy( armGetTls(), ipc, sizeof(ipc) );
    handle->used = 0;
}
