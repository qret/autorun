/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * From carafe-nx/carafe runtime/overlay/carafe_hid.c (Deskri), LGPL-2.1-or-later.
 *
 * Player 1's pad as a HID device of the in-process kernel. On Windows, and in
 * Wine on Linux, DirectInput 8, Windows.Gaming.Input and raw HID access find a
 * controller only as a HID device the Plug and Play manager announces: an
 * instance under HKLM\System\CurrentControlSet\Enum, a device interface under
 * Control\DeviceClasses and a device file that answers hidclass.sys's ioctls
 * and gives one input report per read. Wine's drivers for that (winebus.sys,
 * winexinput.sys, hidclass.sys) run in winedevice.exe, a process Horizon cannot
 * start, so here the server keeps the device files (horizon.c,
 * HORIZON_SERVER_OBJECT_DEVICE) and this file is their driver.
 *
 * The pad is shown as winexinput shows an Xbox 360 pad, vendor 045E, product
 * 028E, twice: &IG_00, under the HID interface class, with winexinput's report
 * (dlls/winexinput.sys/main.c, both triggers on one axis), which is what
 * DirectInput finds; and &XI_00, under Wine's XInput class, with the report
 * winebus's builder makes (dlls/winebus.sys/hid.c, hid_device_add_gamepad,
 * built into the runtime), which is what Windows.Gaming.Input reads. The
 * preparsed data comes from hidparse.sys's HidP_GetCollectionDescription, built
 * into the runtime too; it holds no pointers, so it is the same for 32-bit and
 * 64-bit programs. The state is XInput's (xinput_unix.c), with the bindings and
 * the floating keyboard applied, so every API sees the same pad. */
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "hidusage.h"
#include "ddk/wdm.h"
#include "ddk/hidclass.h"
#include "ddk/hidpddi.h"
#include "xinput.h"
#include "wine/hid.h"
#include "../../dlls/winebus.sys/unix_private.h"

#include "hid_gamepad.h"

#define HID_VENDOR 0x045e
#define HID_PRODUCT 0x028e
#define HID_VERSION 0x0114
#define HID_QUEUE_DEFAULT 32
#define HID_QUEUE_MIN 2
#define HID_QUEUE_MAX 512
#define HID_REPORT_MAX 64
#define HID_NAME_MAX 160
#define HID_TRIGGER_SCALE 257
#define HID_GAMEPAD_BUTTONS 10
#define HID_HAT_SHIFT 10
#define HID_AXIS_CENTER 32768
#define HID_AXIS_SPAN 65535
#define HID_TRIGGER_MAX 32767
#define HID_LEGACY_TRIGGER_MAX 255
#define HID_LEGACY_TRIGGER_CENTER 0x8000
#define HID_LEGACY_TRIGGER_STEP 128

/* horizon_registry_server.h */
#define HID_REG_HIVE_MACHINE 0
#define HID_REG_SZ 1
#define HID_REG_DWORD 4

extern int wine_nx_xinput_player( XINPUT_GAMEPAD *gamepad );
extern int wine_nx_xinput_presented( void );
extern void wine_nx_runtime_trace( const char *message );
extern void wine_nx_device_reports( void ) __attribute__((weak));
extern unsigned int wine_nx_registry_set( int hive, const unsigned short *path, unsigned int path_len,
                                          const unsigned short *name, unsigned int name_len, unsigned int type,
                                          const void *data, unsigned int size ) __attribute__((weak));
extern unsigned int wine_nx_registry_create_volatile( int hive, const unsigned short *path, unsigned int path_len )
    __attribute__((weak));

#include "../../dlls/winebus.sys/psh_hid_macros.h"

/* winexinput's descriptor of the &IG_ device (dlls/winexinput.sys/main.c). */
static const BYTE gamepad_descriptor[] =
{
    USAGE_PAGE(1, HID_USAGE_PAGE_GENERIC),
    USAGE(1, HID_USAGE_GENERIC_GAMEPAD),
    COLLECTION(1, Application),
        USAGE(1, 0),
        COLLECTION(1, Physical),
            USAGE(1, HID_USAGE_GENERIC_X),
            USAGE(1, HID_USAGE_GENERIC_Y),
            LOGICAL_MAXIMUM(2, 0xffff),
            PHYSICAL_MAXIMUM(2, 0xffff),
            REPORT_SIZE(1, 16),
            REPORT_COUNT(1, 2),
            INPUT(1, Data|Var|Abs),
        END_COLLECTION,

        COLLECTION(1, Physical),
            USAGE(1, HID_USAGE_GENERIC_RX),
            USAGE(1, HID_USAGE_GENERIC_RY),
            REPORT_COUNT(1, 2),
            INPUT(1, Data|Var|Abs),
        END_COLLECTION,

        COLLECTION(1, Physical),
            USAGE(1, HID_USAGE_GENERIC_Z),
            REPORT_COUNT(1, 1),
            INPUT(1, Data|Var|Abs),
        END_COLLECTION,

        USAGE_PAGE(1, HID_USAGE_PAGE_BUTTON),
        USAGE_MINIMUM(1, 1),
        USAGE_MAXIMUM(1, 10),
        LOGICAL_MAXIMUM(1, 1),
        PHYSICAL_MAXIMUM(1, 1),
        REPORT_COUNT(1, 10),
        REPORT_SIZE(1, 1),
        INPUT(1, Data|Var|Abs),

        USAGE_PAGE(1, HID_USAGE_PAGE_GENERIC),
        USAGE(1, HID_USAGE_GENERIC_HATSWITCH),
        LOGICAL_MINIMUM(1, 1),
        LOGICAL_MAXIMUM(1, 8),
        PHYSICAL_MAXIMUM(2, 0x103b),
        REPORT_SIZE(1, 4),
        REPORT_COUNT(4, 1),
        UNIT(1, 0x0e),
        INPUT(1, Data|Var|Abs|Null),

        REPORT_COUNT(1, 18),
        REPORT_SIZE(1, 1),
        INPUT(1, Cnst|Var|Abs),
    END_COLLECTION,
};

#include "../../dlls/winebus.sys/pop_hid_macros.h"

/* winexinput's struct gamepad_state, the &IG_ report after its id. */
#pragma pack(push, 1)
struct legacy_state
{
    WORD lx;
    WORD ly;
    WORD rx;
    WORD ry;
    WORD trigger;
    WORD buttons;
    WORD padding;
};
#pragma pack(pop)

struct hid_file;

struct hid_device
{
    const char *name;
    const WCHAR *device_id;
    const WCHAR *interface_class;
    int opened;
    int read;
    WCHAR instance[HID_NAME_MAX];
    WCHAR link[HID_NAME_MAX];
    HIDP_DEVICE_DESC desc;
    BYTE report[HID_REPORT_MAX];
    struct hid_file *files;
};

/* One open of a device, with its own queue of reports, as hidclass.sys keeps
 * one for each file (dlls/hidclass.sys/device.c). */
struct hid_file
{
    struct hid_device *device;
    struct hid_file *next;
    BYTE (*reports)[HID_REPORT_MAX];
    ULONG length;
    ULONG first;
    ULONG count;
};

static const WCHAR hid_class[] = u"{745a17a0-74d3-11d0-b6fe-00a0c90f57da}";
static const WCHAR product[] = u"Controller (XBOX 360 For Windows)";
static const WCHAR instance_number[] = u"0000";

static struct hid_device devices[] =
{
    { .name = "IG_00", .device_id = u"HID\\VID_045E&PID_028E&IG_00",
      .interface_class = u"{4d1e55b2-f16f-11cf-88cb-001111000030}" /* GUID_DEVINTERFACE_HID */ },
    { .name = "XI_00", .device_id = u"HID\\VID_045E&PID_028E&XI_00",
      .interface_class = u"{6c53d5fd-6480-440f-b618-476750c5e1a6}" /* GUID_DEVINTERFACE_WINEXINPUT */ },
};

enum { DEVICE_GAMEPAD, DEVICE_XINPUT, DEVICE_COUNT };

static pthread_mutex_t hid_lock = PTHREAD_MUTEX_INITIALIZER;
static struct unix_device *xinput_device;
static int hid_ready, hid_failed, hid_announced;
static const char *hid_failure = "";
static XINPUT_GAMEPAD last_pad;

/* How the pad reaches the program, counted and written every 10 s while
 * anything happens (wine_nx_pad_stats_tick). The marks written once ("reads
 * player 1", "the first press") cannot tell a program that polls the pad but
 * never sees a press from one that stopped asking: Mewgenics' SDL 3 asked
 * XInput for the pad at its start and then read it through none of the paths
 * here. A game that only polls, as every Unity game
 * with a pad does, gets three lines for it and then lines only with presses
 * or HID and raw input traffic. */
enum
{
    PAD_XINPUT_READS,    /* XInputGetState of player 1 by the program */
    PAD_XINPUT_ASKS,     /* XInputGetCapabilities and the like: is the pad there */
    PAD_XINPUT_PRESSES,  /* reads that brought a button not held at the last one */
    PAD_XINPUT_SETS,     /* XInputSetState of player 1: SDL's XInput driver opens the pad with one */
    PAD_HID_OPENS,
    PAD_HID_READS,       /* reports handed to a read */
    PAD_RAWINPUT_ASKS,   /* win32u asking for the raw input handle of a device */
    PAD_STAT_COUNT
};
#define PAD_STATS_FIRST_MS 10000ull
#define PAD_STATS_LATER_MS 60000ull
#define PAD_STATS_FIRST_LINES 30
#define PAD_STATS_POLL_LINES 3

static unsigned int pad_stats[PAD_STAT_COUNT];
static unsigned int pad_stats_buttons, pad_stats_lines, pad_stats_poll_lines;
static unsigned long long pad_stats_since, pad_stats_due;

static void report( const char *format, ... ) __attribute__((format(printf, 1, 2)));

/* What hidparse.sys's main.c, built into the runtime, allocates with. */
PVOID WINAPI ExAllocatePool( POOL_TYPE type, SIZE_T size )
{
    (void)type;
    return malloc( size );
}

void WINAPI ExFreePool( PVOID pointer )
{
    free( pointer );
}

/* winebus's unixlib.c has it; hid.c's hid_device_create calls it. */
void *raw_device_create( const struct raw_device_vtbl *vtbl, SIZE_T size )
{
    struct unix_device *device = calloc( 1, size );

    if (!device) return NULL;
    device->vtbl = vtbl;
    device->ref = 1;
    return device;
}

static void xinput_destroy( struct unix_device *iface )
{
    (void)iface;
}

static NTSTATUS xinput_start( struct unix_device *iface )
{
    (void)iface;
    return STATUS_SUCCESS;
}

static void xinput_stop( struct unix_device *iface )
{
    (void)iface;
}

static NTSTATUS xinput_haptics_start( struct unix_device *iface, UINT duration_ms, USHORT rumble_intensity,
                                      USHORT buzz_intensity, USHORT left_intensity, USHORT right_intensity )
{
    (void)iface; (void)duration_ms; (void)rumble_intensity; (void)buzz_intensity;
    (void)left_intensity; (void)right_intensity;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xinput_haptics_stop( struct unix_device *iface )
{
    (void)iface;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xinput_device_control( struct unix_device *iface, USAGE control )
{
    (void)iface; (void)control;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xinput_device_gain( struct unix_device *iface, BYTE percent )
{
    (void)iface; (void)percent;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xinput_effect_control( struct unix_device *iface, BYTE index, USAGE control, BYTE iterations )
{
    (void)iface; (void)index; (void)control; (void)iterations;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xinput_effect_update( struct unix_device *iface, BYTE index, struct effect_params *params )
{
    (void)iface; (void)index; (void)params;
    return STATUS_NOT_SUPPORTED;
}

static const struct hid_device_vtbl xinput_vtbl =
{
    .destroy = xinput_destroy,
    .start = xinput_start,
    .stop = xinput_stop,
    .haptics_start = xinput_haptics_start,
    .haptics_stop = xinput_haptics_stop,
    .physical_device_control = xinput_device_control,
    .physical_device_set_gain = xinput_device_gain,
    .physical_effect_control = xinput_effect_control,
    .physical_effect_update = xinput_effect_update,
};

static size_t wide_length( const WCHAR *text )
{
    size_t length = 0;

    while (text[length]) length++;
    return length;
}

static void wide_append( WCHAR *out, size_t capacity, size_t *at, const WCHAR *text )
{
    while (*text && *at + 1 < capacity) out[(*at)++] = *text++;
    out[*at] = 0;
}

static WCHAR wide_lower( WCHAR c )
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

/* HID\VID_045E&PID_028E&IG_00\0000, and the name of its interface,
 * \??\HID#VID_045E&PID_028E&IG_00#0000#{class}, which is what setupapi makes of
 * the instance and class (SETUPDI_CreateSymbolicLinkPath) and what a program
 * opens. */
static void build_names( struct hid_device *device )
{
    size_t at = 0, start, i;

    wide_append( device->instance, ARRAY_SIZE(device->instance), &at, device->device_id );
    wide_append( device->instance, ARRAY_SIZE(device->instance), &at, u"\\" );
    wide_append( device->instance, ARRAY_SIZE(device->instance), &at, instance_number );

    at = 0;
    wide_append( device->link, ARRAY_SIZE(device->link), &at, u"\\??\\" );
    start = at;
    wide_append( device->link, ARRAY_SIZE(device->link), &at, device->instance );
    for (i = start; i < at; i++) if (device->link[i] == '\\') device->link[i] = '#';
    wide_append( device->link, ARRAY_SIZE(device->link), &at, u"#" );
    wide_append( device->link, ARRAY_SIZE(device->link), &at, device->interface_class );
}

static int describe( struct hid_device *device, const BYTE *descriptor, ULONG size )
{
    if (HidP_GetCollectionDescription( (PHIDP_REPORT_DESCRIPTOR)descriptor, size, PagedPool, &device->desc ) !=
        HIDP_STATUS_SUCCESS)
        return 0;
    return device->desc.CollectionDescLength == 1 && device->desc.CollectionDesc[0].InputLength <= HID_REPORT_MAX;
}

static int build_xinput_descriptor( void )
{
    static const USAGE_AND_PAGE usage = { .Usage = HID_USAGE_GENERIC_GAMEPAD, .UsagePage = HID_USAGE_PAGE_GENERIC };

    if (!(xinput_device = hid_device_create( &xinput_vtbl, sizeof(struct unix_device) ))) return 0;
    return hid_device_begin_report_descriptor( xinput_device, &usage ) && hid_device_add_gamepad( xinput_device ) &&
           hid_device_end_report_descriptor( xinput_device );
}

static LONG mul_div( LONG value, LONG multiplier, LONG divisor )
{
    LONGLONG product = (LONGLONG)value * multiplier;
    return (LONG)((product + divisor / 2) / divisor);
}

static LONG trigger_value( BYTE trigger )
{
    return trigger * HID_TRIGGER_SCALE / 2;
}

/* The &XI_ report, as winebus's SDL and udev buses fill it for an XInput pad. */
static void compose_xinput( const XINPUT_GAMEPAD *pad )
{
    static const WORD buttons[] =
    {
        XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB,
        XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_DOWN,
        XINPUT_GAMEPAD_DPAD_LEFT,
    };
    LONG x = ((pad->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0) - ((pad->wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0);
    LONG y = ((pad->wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0) - ((pad->wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0);
    ULONG i;

    hid_device_set_abs_axis( xinput_device, 0, pad->sThumbLX );
    hid_device_set_abs_axis( xinput_device, 1, pad->sThumbLY );
    hid_device_set_abs_axis( xinput_device, 2, pad->sThumbRX );
    hid_device_set_abs_axis( xinput_device, 3, pad->sThumbRY );
    hid_device_set_abs_axis( xinput_device, 4, trigger_value( pad->bLeftTrigger ) );
    hid_device_set_abs_axis( xinput_device, 5, trigger_value( pad->bRightTrigger ) );
    hid_device_set_hatswitch_x( xinput_device, 0, x );
    hid_device_set_hatswitch_y( xinput_device, 0, y );
    for (i = 0; i < ARRAY_SIZE(buttons); i++)
        hid_device_set_button( xinput_device, i, (pad->wButtons & buttons[i]) != 0 );
    hid_device_sync_report( xinput_device );
    memcpy( devices[DEVICE_XINPUT].report, xinput_device->hid_device_state.report_buf,
            xinput_device->hid_device_state.report_len );
}

static BYTE hat_value( void )
{
    return xinput_device->hid_device_state.report_buf[xinput_device->hid_device_state.hatswitch_start] & 0x0f;
}

/* The &IG_ report, as winexinput makes it of the &XI_ one
 * (dlls/winexinput.sys/main.c, translate_report_to_gamepad_state). */
static void compose_gamepad( const XINPUT_GAMEPAD *pad )
{
    static const WORD buttons[HID_GAMEPAD_BUTTONS] =
    {
        XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB,
        XINPUT_GAMEPAD_RIGHT_THUMB,
    };
    struct legacy_state state = { 0 };
    LONG left = mul_div( trigger_value( pad->bLeftTrigger ), HID_LEGACY_TRIGGER_MAX, HID_TRIGGER_MAX );
    LONG right = mul_div( trigger_value( pad->bRightTrigger ), HID_LEGACY_TRIGGER_MAX, HID_TRIGGER_MAX );
    BYTE hat = hat_value();
    ULONG i;

    state.lx = (WORD)(pad->sThumbLX + HID_AXIS_CENTER);
    state.ly = (WORD)(HID_AXIS_SPAN - (pad->sThumbLY + HID_AXIS_CENTER));
    state.rx = (WORD)(pad->sThumbRX + HID_AXIS_CENTER);
    state.ry = (WORD)(HID_AXIS_SPAN - (pad->sThumbRY + HID_AXIS_CENTER));
    state.trigger = (WORD)(HID_LEGACY_TRIGGER_CENTER + (left - right) * HID_LEGACY_TRIGGER_STEP);
    if (hat >= 1 && hat <= 8) state.buttons = (WORD)(hat << HID_HAT_SHIFT);
    for (i = 0; i < HID_GAMEPAD_BUTTONS; i++)
        if (pad->wButtons & buttons[i]) state.buttons |= (WORD)(1 << i);
    devices[DEVICE_GAMEPAD].report[0] = 0;
    memcpy( devices[DEVICE_GAMEPAD].report + 1, &state, sizeof(state) );
}

static void compose( const XINPUT_GAMEPAD *pad )
{
    compose_xinput( pad );
    compose_gamepad( pad );
}

/* Both descriptors are parsed once; a failure is kept and reported. */
static int ready_locked( void )
{
    int i;

    if (hid_ready || hid_failed) return hid_ready;
    hid_failed = 1;
    for (i = 0; i < DEVICE_COUNT; i++) build_names( &devices[i] );
    if (!describe( &devices[DEVICE_GAMEPAD], gamepad_descriptor, sizeof(gamepad_descriptor) ))
    {
        hid_failure = "the gamepad descriptor does not parse";
        return 0;
    }
    if (!build_xinput_descriptor() ||
        !describe( &devices[DEVICE_XINPUT], xinput_device->hid_report_descriptor.data,
                   (ULONG)xinput_device->hid_report_descriptor.size ))
    {
        hid_failure = "the XInput descriptor does not parse";
        return 0;
    }
    if (sizeof(struct legacy_state) + 1 != devices[DEVICE_GAMEPAD].desc.CollectionDesc[0].InputLength ||
        xinput_device->hid_device_state.report_len != devices[DEVICE_XINPUT].desc.CollectionDesc[0].InputLength)
    {
        hid_failure = "a report length differs from its descriptor";
        return 0;
    }
    memset( &last_pad, 0, sizeof(last_pad) );
    compose( &last_pad );
    hid_ready = 1;
    hid_failed = 0;
    return 1;
}

static ULONG input_length( const struct hid_device *device )
{
    return device->desc.CollectionDesc[0].InputLength;
}

/* A full queue drops its oldest report, as hidclass.sys's ring does. */
static void queue_push( struct hid_file *file, const BYTE *report )
{
    ULONG slot;

    if (file->count == file->length)
    {
        file->first = (file->first + 1) % file->length;
        file->count--;
    }
    slot = (file->first + file->count) % file->length;
    memcpy( file->reports[slot], report, HID_REPORT_MAX );
    file->count++;
}

static int queue_pop( struct hid_file *file, BYTE *report )
{
    if (!file->count) return 0;
    memcpy( report, file->reports[file->first], HID_REPORT_MAX );
    file->first = (file->first + 1) % file->length;
    file->count--;
    return 1;
}

static NTSTATUS queue_resize( struct hid_file *file, ULONG length )
{
    BYTE (*reports)[HID_REPORT_MAX];
    BYTE report[HID_REPORT_MAX];
    ULONG count = 0;

    if (length < HID_QUEUE_MIN || length > HID_QUEUE_MAX) return STATUS_INVALID_PARAMETER;
    if (length == file->length) return STATUS_SUCCESS;
    if (!(reports = calloc( length, HID_REPORT_MAX ))) return STATUS_NO_MEMORY;
    while (file->count > length) queue_pop( file, report );
    while (queue_pop( file, report )) memcpy( reports[count++], report, HID_REPORT_MAX );
    free( file->reports );
    file->reports = reports;
    file->length = length;
    file->first = 0;
    file->count = count;
    return STATUS_SUCCESS;
}

static int name_matches( const WCHAR *link, const unsigned short *name, unsigned int bytes )
{
    size_t length = wide_length( link ), i;

    if (bytes != length * sizeof(WCHAR)) return 0;
    for (i = 0; i < length; i++) if (wide_lower( link[i] ) != wide_lower( name[i] )) return 0;
    return 1;
}

/* The server's open_file_object (horizon.c): a name of one of the devices
 * gives a new open of it, whose queue starts with the current report, so a
 * program does not see the axes in a corner until the pad first changes. */
void *wine_nx_hid_open( const unsigned short *name, unsigned int bytes )
{
    struct hid_file *file = NULL;
    const char *first = NULL;
    int i;

    pthread_mutex_lock( &hid_lock );
    if (hid_announced && ready_locked())
    {
        for (i = 0; i < DEVICE_COUNT; i++)
        {
            struct hid_device *device = &devices[i];

            if (!name_matches( device->link, name, bytes )) continue;
            if (!(file = calloc( 1, sizeof(*file) ))) break;
            if (!(file->reports = calloc( HID_QUEUE_DEFAULT, HID_REPORT_MAX )))
            {
                free( file );
                file = NULL;
                break;
            }
            file->device = device;
            file->length = HID_QUEUE_DEFAULT;
            queue_push( file, device->report );
            file->next = device->files;
            device->files = file;
            if (!device->opened)
            {
                device->opened = 1;
                first = device->name;
            }
            pad_stats[PAD_HID_OPENS]++;
            break;
        }
    }
    pthread_mutex_unlock( &hid_lock );
    if (first) report( "[HID] the program opened the gamepad %s", first );
    return file;
}

void wine_nx_hid_close( void *opened )
{
    struct hid_file *file = opened, **link;

    if (!file) return;
    pthread_mutex_lock( &hid_lock );
    for (link = &file->device->files; *link; link = &(*link)->next)
    {
        if (*link != file) continue;
        *link = file->next;
        break;
    }
    pthread_mutex_unlock( &hid_lock );
    free( file->reports );
    free( file );
}

static unsigned int copy_string( const WCHAR *text, unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    unsigned int size = (unsigned int)((wide_length( text ) + 1) * sizeof(WCHAR));

    *out_size = size;
    if (size > out_max) return STATUS_BUFFER_TOO_SMALL;
    memcpy( out, text, size );
    return STATUS_SUCCESS;
}

static unsigned int input_report( struct hid_file *file, const unsigned char *in, unsigned int in_size,
                                  unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    ULONG length = input_length( file->device );

    if (!in_size || !out_max) return STATUS_INVALID_USER_BUFFER;
    if (in[0] != file->device->desc.ReportIDs[0].ReportID || out_max < length) return STATUS_INVALID_PARAMETER;
    memcpy( out, file->device->report, length );
    *out_size = length;
    return STATUS_SUCCESS;
}

/* hidclass.sys's answers (dlls/hidclass.sys/device.c, pdo_ioctl); the device
 * has no feature or output reports and no rumble. */
unsigned int wine_nx_hid_ioctl( void *opened, unsigned int code, const unsigned char *in, unsigned int in_size,
                                unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    struct hid_file *file = opened;
    HIDP_COLLECTION_DESC *collection = &file->device->desc.CollectionDesc[0];
    unsigned int status;

    *out_size = 0;
    pthread_mutex_lock( &hid_lock );
    switch (code)
    {
    case IOCTL_HID_GET_POLL_FREQUENCY_MSEC:
    {
        ULONG interval = 0;

        if (out_max < sizeof(interval))
        {
            status = STATUS_BUFFER_OVERFLOW;
            break;
        }
        memcpy( out, &interval, sizeof(interval) );
        *out_size = sizeof(interval);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_HID_SET_POLL_FREQUENCY_MSEC:
        status = in_size < sizeof(ULONG) ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
        break;
    case IOCTL_HID_GET_PRODUCT_STRING:
        status = copy_string( product, out, out_max, out_size );
        break;
    case IOCTL_HID_GET_SERIALNUMBER_STRING:
    case IOCTL_HID_GET_MANUFACTURER_STRING:
        status = STATUS_INVALID_PARAMETER;
        break;
    case IOCTL_HID_GET_COLLECTION_INFORMATION:
    {
        HID_COLLECTION_INFORMATION info =
        {
            .DescriptorSize = collection->PreparsedDataLength,
            .Polled = FALSE,
            .VendorID = HID_VENDOR,
            .ProductID = HID_PRODUCT,
            .VersionNumber = HID_VERSION,
        };

        *out_size = sizeof(info);
        if (out_max < sizeof(info))
        {
            status = STATUS_BUFFER_OVERFLOW;
            break;
        }
        memcpy( out, &info, sizeof(info) );
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_HID_GET_COLLECTION_DESCRIPTOR:
        *out_size = collection->PreparsedDataLength;
        if (out_max < collection->PreparsedDataLength)
        {
            status = STATUS_INVALID_BUFFER_SIZE;
            break;
        }
        memcpy( out, collection->PreparsedData, collection->PreparsedDataLength );
        status = STATUS_SUCCESS;
        break;
    case IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS:
    {
        ULONG length;

        if (in_size != sizeof(length))
        {
            status = STATUS_BUFFER_OVERFLOW;
            break;
        }
        memcpy( &length, in, sizeof(length) );
        status = queue_resize( file, length );
        break;
    }
    case IOCTL_GET_NUM_DEVICE_INPUT_BUFFERS:
        if (out_max < sizeof(ULONG))
        {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        memcpy( out, &file->length, sizeof(ULONG) );
        *out_size = sizeof(ULONG);
        status = STATUS_SUCCESS;
        break;
    case IOCTL_HID_GET_INPUT_REPORT:
        /* METHOD_OUT_DIRECT: the server put the caller's buffer, with the
         * report id in its first byte, in out. */
        status = input_report( file, out, out_max, out, out_max, out_size );
        break;
    case IOCTL_HID_GET_WINE_RAWINPUT_HANDLE:
        /* win32u lists a HID device for raw input only with this handle
         * (dlls/win32u/rawinput.c, add_device), and Wine's hidclass.sys then
         * sends each report as WM_INPUT. Nothing here sends those, so the pad
         * stays out of GetRawInputDeviceList: a program that took it from
         * there would wait for reports that never come. SDL 2 and 3 do
         * exactly that when they find it, and leave XInput alone;
         * runtime.c turns their raw input off instead. */
        pad_stats[PAD_RAWINPUT_ASKS]++;
        status = STATUS_NOT_SUPPORTED;
        break;
    case IOCTL_HID_GET_FEATURE:
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_SET_OUTPUT_REPORT:
        status = STATUS_INVALID_PARAMETER;
        break;
    default:
        status = STATUS_NOT_SUPPORTED;
        break;
    }
    pthread_mutex_unlock( &hid_lock );
    return status;
}

/* A read shorter than the input report fails, as in hidclass.sys; with no
 * report queued it is STATUS_PENDING, which the server turns into a wait. */
unsigned int wine_nx_hid_read( void *opened, unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    struct hid_file *file = opened;
    BYTE next[HID_REPORT_MAX];
    ULONG length = input_length( file->device );
    unsigned int status = STATUS_PENDING;
    int first = 0;

    *out_size = 0;
    if (out_max < length) return STATUS_INVALID_BUFFER_SIZE;
    pthread_mutex_lock( &hid_lock );
    if (queue_pop( file, next ))
    {
        memcpy( out, next, length );
        *out_size = length;
        status = STATUS_SUCCESS;
        first = !file->device->read;
        file->device->read = 1;
        pad_stats[PAD_HID_READS]++;
    }
    pthread_mutex_unlock( &hid_lock );
    if (first) report( "[HID] the program reads reports of the gamepad %s", file->device->name );
    return status;
}

unsigned int wine_nx_hid_write( void *opened, const unsigned char *in, unsigned int size, unsigned int *written )
{
    (void)opened;
    *written = 0;
    return !in || !size ? STATUS_INVALID_USER_BUFFER : STATUS_INVALID_PARAMETER;
}

static void register_value( unsigned int *status, const WCHAR *path, const WCHAR *name, unsigned int type,
                            const void *data, unsigned int size )
{
    if (*status) return;
    *status = wine_nx_registry_set( HID_REG_HIVE_MACHINE, path, (unsigned int)(wide_length( path ) * sizeof(WCHAR)),
                                    name, (unsigned int)(wide_length( name ) * sizeof(WCHAR)), type, data, size );
}

static void register_text( unsigned int *status, const WCHAR *path, const WCHAR *name, const WCHAR *text )
{
    register_value( status, path, name, HID_REG_SZ, text, (unsigned int)((wide_length( text ) + 1) * sizeof(WCHAR)) );
}

static void register_key( unsigned int *status, const WCHAR *path )
{
    if (*status) return;
    *status = wine_nx_registry_create_volatile( HID_REG_HIVE_MACHINE, path,
                                                (unsigned int)(wide_length( path ) * sizeof(WCHAR)) );
}

/* Laid out as win32u lays out the monitors (dlls/win32u/sysparams.c): the
 * instance key under Enum is volatile, the interface key under DeviceClasses
 * is an ordinary key, and its "#" and "#\Control", with Linked, which is what
 * setupapi's DIGCF_PRESENT looks for, are volatile, so nothing of the device
 * is left after the session. */
static unsigned int register_device( const struct hid_device *device )
{
    static const WCHAR enum_root[] = u"System\\CurrentControlSet\\Enum\\";
    static const WCHAR classes_root[] = u"System\\CurrentControlSet\\Control\\DeviceClasses\\";
    const WCHAR *bare = device->link + wide_length( u"\\??\\" );
    WCHAR path[HID_NAME_MAX * 2], link[HID_NAME_MAX];
    size_t at = 0, link_at = 0;
    DWORD linked = 1;
    unsigned int status = 0;

    wide_append( link, ARRAY_SIZE(link), &link_at, u"\\\\?\\" );
    wide_append( link, ARRAY_SIZE(link), &link_at, bare );

    wide_append( path, ARRAY_SIZE(path), &at, enum_root );
    wide_append( path, ARRAY_SIZE(path), &at, device->instance );
    register_key( &status, path );
    register_text( &status, path, u"ClassGUID", hid_class );
    register_text( &status, path, u"Class", u"HIDClass" );
    register_text( &status, path, u"DeviceDesc", product );

    at = 0;
    wide_append( path, ARRAY_SIZE(path), &at, classes_root );
    wide_append( path, ARRAY_SIZE(path), &at, device->interface_class );
    wide_append( path, ARRAY_SIZE(path), &at, u"\\##?#" );
    wide_append( path, ARRAY_SIZE(path), &at, bare );
    register_text( &status, path, u"DeviceInstance", device->instance );
    wide_append( path, ARRAY_SIZE(path), &at, u"\\#" );
    register_key( &status, path );
    register_text( &status, path, u"SymbolicLink", link );
    wide_append( path, ARRAY_SIZE(path), &at, u"\\Control" );
    register_key( &status, path );
    register_value( &status, path, u"Linked", HID_REG_DWORD, &linked, sizeof(linked) );
    return status;
}

static void report( const char *format, ... )
{
    char message[160];
    va_list args;

    va_start( args, format );
    vsnprintf( message, sizeof(message), format, args );
    va_end( args );
    wine_nx_runtime_trace( message );
}

/* What the announcement came to, written by the next poll: the log is written
 * with the server unlocked, and the registry's load holds it. */
static char announce_note[160];

static void note( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void note( const char *format, ... )
{
    va_list args;

    pthread_mutex_lock( &hid_lock );
    va_start( args, format );
    vsnprintf( announce_note, sizeof(announce_note), format, args );
    va_end( args );
    pthread_mutex_unlock( &hid_lock );
}

/* Called by the registry server once it has read the hives
 * (horizon_registry_init), with the objects lock held. In keyboard and mouse
 * mode the pad is no controller, as XInput already says, and nothing is
 * announced. */
void wine_nx_hid_gamepad_announce( void )
{
    unsigned int status = 0;
    int ready, i;

    if (!wine_nx_registry_set || !wine_nx_registry_create_volatile) return;
    if (!wine_nx_xinput_presented())
    {
        note( "[HID] the controls are keyboard and mouse: no gamepad is announced" );
        return;
    }
    pthread_mutex_lock( &hid_lock );
    ready = ready_locked();
    pthread_mutex_unlock( &hid_lock );
    if (!ready)
    {
        note( "[HID] no gamepad is announced: %s", hid_failure );
        return;
    }
    for (i = 0; i < DEVICE_COUNT && !status; i++) status = register_device( &devices[i] );
    if (status)
    {
        note( "[HID] the gamepad could not be announced: registry status %08x", status );
        return;
    }
    note( "[HID] the controller is announced as an Xbox 360 HID gamepad: IG_00 reports of %u bytes, XI_00 of %u",
          (unsigned int)input_length( &devices[DEVICE_GAMEPAD] ),
          (unsigned int)input_length( &devices[DEVICE_XINPUT] ) );
    pthread_mutex_lock( &hid_lock );
    hid_announced = 1;
    pthread_mutex_unlock( &hid_lock );
}

int wine_nx_hid_gamepad_announced( void )
{
    int announced;

    pthread_mutex_lock( &hid_lock );
    announced = hid_announced;
    pthread_mutex_unlock( &hid_lock );
    return announced;
}

/* Each poll of the controller (runtime.c, wine_nx_pointer_poll, every 16 ms)
 * compares the pad with the last report and, when it changed, queues a new
 * one on every open and lets the server complete the reads waiting for it.
 * While nothing has the pad open nothing is read. */
void wine_nx_hid_poll( void )
{
    XINPUT_GAMEPAD pad = { 0 };
    char message[sizeof(announce_note)];
    int changed = 0, open = 0, i;

    pthread_mutex_lock( &hid_lock );
    for (i = 0; i < DEVICE_COUNT; i++) if (devices[i].files) open = 1;
    memcpy( message, announce_note, sizeof(message) );
    announce_note[0] = 0;
    pthread_mutex_unlock( &hid_lock );
    if (message[0]) wine_nx_runtime_trace( message );
    if (!open) return;
    if (!wine_nx_xinput_player( &pad )) memset( &pad, 0, sizeof(pad) );
    pthread_mutex_lock( &hid_lock );
    if (hid_ready && memcmp( &pad, &last_pad, sizeof(pad) ))
    {
        struct hid_file *file;

        last_pad = pad;
        compose( &pad );
        for (i = 0; i < DEVICE_COUNT; i++)
        {
            for (file = devices[i].files; file; file = file->next)
            {
                queue_push( file, devices[i].report );
                changed = 1;
            }
        }
    }
    pthread_mutex_unlock( &hid_lock );
    if (changed && wine_nx_device_reports) wine_nx_device_reports();
}

/* A read of player 1 by the program through XInput (xinput_unix.c): counted,
 * and a press when it holds a button the last read did not. */
void wine_nx_pad_note_read( unsigned int buttons )
{
    pthread_mutex_lock( &hid_lock );
    pad_stats[PAD_XINPUT_READS]++;
    if (buttons & ~pad_stats_buttons) pad_stats[PAD_XINPUT_PRESSES]++;
    pad_stats_buttons = buttons;
    pthread_mutex_unlock( &hid_lock );
}

void wine_nx_pad_note_ask( void )
{
    pthread_mutex_lock( &hid_lock );
    pad_stats[PAD_XINPUT_ASKS]++;
    pthread_mutex_unlock( &hid_lock );
}

/* XInputSetState of player 1, rumble or none. SDL calls it once as it opens
 * a pad (SDL_xinputjoystick.c, SDL_XINPUT_JoystickOpen), so it tells an SDL
 * game that found the pad from one that only asked whether it is there --
 * and the unix side counts it whichever xinput DLL the game loaded, where
 * telling a question from a read needs the runtime's own.
 * A game that rumbles every frame only polls by this count: it writes no
 * lines of its own. */
void wine_nx_pad_note_set( void )
{
    pthread_mutex_lock( &hid_lock );
    pad_stats[PAD_XINPUT_SETS]++;
    pthread_mutex_unlock( &hid_lock );
}

/* Called with the poll (runtime.c) and a clock in milliseconds. The first
 * call starts the count; then every 10 s, after 30 lines every minute, the
 * counts are written and started again. A stretch with nothing counted
 * writes nothing, so a game that does not touch the pad leaves no lines, and
 * one with only polling writes its first three. */
void wine_nx_pad_stats_tick( unsigned long long now_ms )
{
    unsigned int counts[PAD_STAT_COUNT], seconds = 0, i;
    int any = 0, polling;
    char message[320];

    pthread_mutex_lock( &hid_lock );
    if (!pad_stats_due)
    {
        pad_stats_since = now_ms;
        pad_stats_due = now_ms + PAD_STATS_FIRST_MS;
        pthread_mutex_unlock( &hid_lock );
        return;
    }
    if (now_ms < pad_stats_due)
    {
        pthread_mutex_unlock( &hid_lock );
        return;
    }
    memcpy( counts, pad_stats, sizeof(counts) );
    memset( pad_stats, 0, sizeof(pad_stats) );
    polling = !counts[PAD_XINPUT_PRESSES] && !counts[PAD_HID_OPENS] && !counts[PAD_HID_READS] &&
              !counts[PAD_RAWINPUT_ASKS];
    for (i = 0; i < PAD_STAT_COUNT; i++) if (counts[i]) any = 1;
    if (any && polling) any = pad_stats_poll_lines++ < PAD_STATS_POLL_LINES;
    else if (any) pad_stats_lines++;
    seconds = (unsigned int)((now_ms - pad_stats_since + 500) / 1000);
    pad_stats_since = now_ms;
    pad_stats_due = now_ms + (pad_stats_lines < PAD_STATS_FIRST_LINES ? PAD_STATS_FIRST_MS : PAD_STATS_LATER_MS);
    pthread_mutex_unlock( &hid_lock );
    if (!any) return;
    snprintf( message, sizeof(message), "[PAD] last %u s: XInput player 1 read %u times, %u new presses, "
              "asked for %u times, set %u times; HID gamepad opened %u times, %u reports read; raw input asked "
              "for it %u times (not given)", seconds, counts[PAD_XINPUT_READS], counts[PAD_XINPUT_PRESSES],
              counts[PAD_XINPUT_ASKS], counts[PAD_XINPUT_SETS], counts[PAD_HID_OPENS], counts[PAD_HID_READS],
              counts[PAD_RAWINPUT_ASKS] );
    wine_nx_runtime_trace( message );
}
