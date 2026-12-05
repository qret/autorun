/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The runtime's HID gamepad (hid_gamepad.c). Also included first into
 * hidparse.sys's main.c, built into the runtime: ddk/wdm.h declares the pool
 * functions it calls only for PE code. */
#ifndef WINE_NX_HID_GAMEPAD_H
#define WINE_NX_HID_GAMEPAD_H

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "ddk/wdm.h"

PVOID WINAPI ExAllocatePool( POOL_TYPE type, SIZE_T size );
void WINAPI ExFreePool( PVOID pointer );

/* The device files the server keeps (horizon.c). */
void *wine_nx_hid_open( const unsigned short *name, unsigned int bytes );
void wine_nx_hid_close( void *file );
unsigned int wine_nx_hid_ioctl( void *file, unsigned int code, const unsigned char *in, unsigned int in_size,
                                unsigned char *out, unsigned int out_max, unsigned int *out_size );
unsigned int wine_nx_hid_read( void *file, unsigned char *out, unsigned int out_max, unsigned int *out_size );
unsigned int wine_nx_hid_write( void *file, const unsigned char *in, unsigned int size, unsigned int *written );

/* The registry server's load (horizon_registry_server.h), the objects lock held. */
void wine_nx_hid_gamepad_announce( void );
int wine_nx_hid_gamepad_announced( void );
/* The runtime's input poll (runtime.c). */
void wine_nx_hid_poll( void );
/* How the pad reaches the program: XInput reads (xinput_unix.c), counted
 * with the HID ones and written by the tick every 10 s. */
void wine_nx_pad_note_read( unsigned int buttons );
void wine_nx_pad_note_ask( void );
void wine_nx_pad_note_set( void );
void wine_nx_pad_stats_tick( unsigned long long now_ms );

#endif
