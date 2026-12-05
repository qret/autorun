/* Host test of the runtime's HID gamepad (horizon-wine/source/hid_gamepad.c),
 * built with winebus's report builder and hidparse's parser as the runtime
 * builds them. The reports are read back with Wine's own HidP functions
 * (dlls/hid/hidp.c), which hid.dll, DirectInput and Windows.Gaming.Input use,
 * from the preparsed data the device hands out. The registry calls are
 * recorded and checked against what cfgmgr32 and setupapi read: an enabled
 * interface is DeviceClasses\{class}\##?#<instance>\#\Control "Linked", and its
 * path is \\?\<instance with # for \>#{class}, the name a program opens.
 * check_hid_gamepad.py builds and runs it. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "ddk/wdm.h"
#include "hidusage.h"
#include "ddk/hidclass.h"
#include "ddk/hidpi.h"
#include "xinput.h"
#include "wine/hid.h"
#include "wine/debug.h"

#include "../source/hid_gamepad.h"

/* What hid_gamepad.c takes from the runtime and ntdll. */
static XINPUT_GAMEPAD test_pad;
static int test_connected = 1, test_presented = 1, test_player_reads, test_device_reports;

int wine_nx_xinput_player( XINPUT_GAMEPAD *gamepad )
{
    test_player_reads++;
    *gamepad = test_pad;
    return test_connected;
}

int wine_nx_xinput_presented( void )
{
    return test_presented;
}

static char test_trace[400];
static unsigned int test_traces;

void wine_nx_runtime_trace( const char *message )
{
    printf( "trace: %s\n", message );
    snprintf( test_trace, sizeof(test_trace), "%s", message );
    test_traces++;
}

void wine_nx_device_reports( void )
{
    test_device_reports++;
}

struct test_value
{
    char path[320];
    char name[64];
    unsigned int type;
    unsigned char data[320];
    unsigned int size;
};
static char test_volatile[32][320];
static unsigned int test_volatile_count;
static struct test_value test_values[64];
static unsigned int test_value_count;

static void narrow( char *out, size_t capacity, const unsigned short *in, unsigned int bytes )
{
    unsigned int i;

    assert( bytes / 2 < capacity );
    for (i = 0; i < bytes / 2; i++)
    {
        assert( in[i] < 0x80 );
        out[i] = (char)in[i];
    }
    out[i] = 0;
}

unsigned int wine_nx_registry_create_volatile( int hive, const unsigned short *path, unsigned int path_len )
{
    assert( hive == 0 && test_volatile_count < ARRAY_SIZE(test_volatile) );
    narrow( test_volatile[test_volatile_count++], sizeof(test_volatile[0]), path, path_len );
    return 0;
}

unsigned int wine_nx_registry_set( int hive, const unsigned short *path, unsigned int path_len,
                                   const unsigned short *name, unsigned int name_len, unsigned int type,
                                   const void *data, unsigned int size )
{
    struct test_value *value = &test_values[test_value_count++];

    assert( hive == 0 && test_value_count <= ARRAY_SIZE(test_values) && size <= sizeof(value->data) );
    narrow( value->path, sizeof(value->path), path, path_len );
    narrow( value->name, sizeof(value->name), name, name_len );
    value->type = type;
    memcpy( value->data, data, size );
    value->size = size;
    return 0;
}

/* kernel32's, which hidp.c scales values with. */
INT WINAPI MulDiv( INT a, INT b, INT c )
{
    LONGLONG product = (LONGLONG)a * b;

    if (!c) return -1;
    if ((product < 0) != (c < 0)) return (INT)((product - c / 2) / c);
    return (INT)((product + c / 2) / c);
}

/* wine/debug.h's calls, for the ERR lines of hidparse and hidp.c. */
unsigned char __cdecl __wine_dbg_get_channel_flags( struct __wine_debug_channel *channel )
{
    (void)channel;
    return 0;
}

const char * __cdecl __wine_dbg_strdup( const char *str )
{
    return str;
}

int __cdecl __wine_dbg_output( const char *str )
{
    return fputs( str, stdout );
}

int __cdecl __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel,
                               const char *function )
{
    (void)cls; (void)channel; (void)function;
    return 0;
}

/* --- registry --- */

static const struct test_value *find_value( const char *path, const char *name )
{
    unsigned int i;

    for (i = 0; i < test_value_count; i++)
        if (!strcasecmp( test_values[i].path, path ) && !strcmp( test_values[i].name, name )) return &test_values[i];
    return NULL;
}

static int is_volatile( const char *path )
{
    unsigned int i;

    for (i = 0; i < test_volatile_count; i++) if (!strcasecmp( test_volatile[i], path )) return 1;
    return 0;
}

static void check_text( const char *path, const char *name, const char *text )
{
    const struct test_value *value = find_value( path, name );
    char got[320];

    if (!value) fprintf( stderr, "missing %s : %s\n", path, name );
    assert( value && value->type == 1 /* REG_SZ */ );
    assert( value->size == (strlen( text ) + 1) * 2 );
    narrow( got, sizeof(got), (const unsigned short *)value->data, value->size - 2 );
    if (strcmp( got, text )) fprintf( stderr, "%s : %s is %s, not %s\n", path, name, got, text );
    assert( !strcmp( got, text ) );
}

/* What cfgmgr32 (enum_class_device_interfaces) makes of the keys: the
 * interface's path and whether it is enabled. */
static void check_interface( const char *instance, const char *class, char *path, size_t capacity )
{
    char key[320], bare[200], *p;
    const struct test_value *value;

    snprintf( bare, sizeof(bare), "%s", instance );
    for (p = bare; *p; p++) if (*p == '\\') *p = '#';
    snprintf( key, sizeof(key), "System\\CurrentControlSet\\Enum\\%s", instance );
    assert( is_volatile( key ) );
    check_text( key, "ClassGUID", "{745a17a0-74d3-11d0-b6fe-00a0c90f57da}" );
    check_text( key, "Class", "HIDClass" );
    check_text( key, "DeviceDesc", "Controller (XBOX 360 For Windows)" );

    snprintf( key, sizeof(key), "System\\CurrentControlSet\\Control\\DeviceClasses\\%s\\##?#%s#%s", class, bare, class );
    assert( !is_volatile( key ) );  /* an ordinary key, as win32u's monitors' */
    check_text( key, "DeviceInstance", instance );
    strcat( key, "\\#" );
    assert( is_volatile( key ) );
    snprintf( path, capacity, "\\\\?\\%s#%s", bare, class );
    check_text( key, "SymbolicLink", path );
    strcat( key, "\\Control" );
    assert( is_volatile( key ) );
    value = find_value( key, "Linked" );
    assert( value && value->type == 4 /* REG_DWORD */ && value->size == 4 && *(const DWORD *)value->data == 1 );
}

/* \\?\ as ntdll makes it of a DOS path: \??\ */
static unsigned int nt_name( const char *path, unsigned short *name, int upper )
{
    unsigned int i, n = 0;

    name[n++] = '\\'; name[n++] = '?'; name[n++] = '?'; name[n++] = '\\';
    for (i = 4; path[i]; i++)
    {
        char c = path[i];
        if (upper && c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (!upper && c >= 'A' && c <= 'Z') c += 'a' - 'A';
        name[n++] = (unsigned char)c;
    }
    return n * 2;
}

/* --- device --- */

struct test_device
{
    void *file;
    PHIDP_PREPARSED_DATA preparsed;
    HIDP_CAPS caps;
    BYTE report[64];
};

static void open_device( struct test_device *device, const char *path, int upper )
{
    unsigned short name[200];
    HID_COLLECTION_INFORMATION info;
    unsigned int size, status;
    unsigned char buffer[4096];

    device->file = wine_nx_hid_open( name, nt_name( path, name, upper ) );
    assert( device->file );
    status = wine_nx_hid_ioctl( device->file, IOCTL_HID_GET_COLLECTION_INFORMATION, NULL, 0,
                                (unsigned char *)&info, sizeof(info), &size );
    assert( !status && size == sizeof(info) );
    assert( info.VendorID == 0x045e && info.ProductID == 0x028e && info.VersionNumber == 0x0114 && !info.Polled );
    status = wine_nx_hid_ioctl( device->file, IOCTL_HID_GET_COLLECTION_DESCRIPTOR, NULL, 0, buffer, 4, &size );
    assert( status == STATUS_INVALID_BUFFER_SIZE && size == info.DescriptorSize );
    status = wine_nx_hid_ioctl( device->file, IOCTL_HID_GET_COLLECTION_DESCRIPTOR, NULL, 0, buffer, sizeof(buffer),
                                &size );
    assert( !status && size == info.DescriptorSize );
    device->preparsed = malloc( size );
    memcpy( device->preparsed, buffer, size );
    assert( HidP_GetCaps( device->preparsed, &device->caps ) == HIDP_STATUS_SUCCESS );
    assert( device->caps.UsagePage == HID_USAGE_PAGE_GENERIC && device->caps.Usage == HID_USAGE_GENERIC_GAMEPAD );
}

static unsigned int read_report( struct test_device *device )
{
    unsigned int size = 0, status;

    memset( device->report, 0xcc, sizeof(device->report) );
    status = wine_nx_hid_read( device->file, device->report, device->caps.InputReportByteLength, &size );
    assert( status == STATUS_PENDING || status == STATUS_SUCCESS );
    assert( status != STATUS_SUCCESS || size == device->caps.InputReportByteLength );
    return status;
}

static LONG value( struct test_device *device, USAGE page, USAGE usage, int scaled )
{
    ULONG raw;
    LONG scaled_value;

    if (scaled)
    {
        assert( HidP_GetScaledUsageValue( HidP_Input, page, 0, usage, &scaled_value, device->preparsed,
                                          (char *)device->report, device->caps.InputReportByteLength ) ==
                HIDP_STATUS_SUCCESS );
        return scaled_value;
    }
    assert( HidP_GetUsageValue( HidP_Input, page, 0, usage, &raw, device->preparsed, (char *)device->report,
                                device->caps.InputReportByteLength ) == HIDP_STATUS_SUCCESS );
    return raw;
}

/* The buttons of the report, as a bit set of their usages (1 = bit 0). */
static unsigned int buttons( struct test_device *device )
{
    USAGE usages[32];
    ULONG count = ARRAY_SIZE(usages), i;
    unsigned int set = 0;

    assert( HidP_GetUsages( HidP_Input, HID_USAGE_PAGE_BUTTON, 0, usages, &count, device->preparsed,
                            (char *)device->report, device->caps.InputReportByteLength ) == HIDP_STATUS_SUCCESS );
    for (i = 0; i < count; i++) set |= 1u << (usages[i] - 1);
    return set;
}

static void set_pad( WORD pressed, SHORT lx, SHORT ly, SHORT rx, SHORT ry, BYTE lt, BYTE rt )
{
    test_pad.wButtons = pressed;
    test_pad.sThumbLX = lx;
    test_pad.sThumbLY = ly;
    test_pad.sThumbRX = rx;
    test_pad.sThumbRY = ry;
    test_pad.bLeftTrigger = lt;
    test_pad.bRightTrigger = rt;
}

int main( void )
{
    static const char ig_instance[] = "HID\\VID_045E&PID_028E&IG_00\\0000";
    static const char xi_instance[] = "HID\\VID_045E&PID_028E&XI_00\\0000";
    static const char hid_class[] = "{4d1e55b2-f16f-11cf-88cb-001111000030}";
    static const char xinput_class[] = "{6c53d5fd-6480-440f-b618-476750c5e1a6}";
    char ig_path[320], xi_path[320];
    struct test_device ig, xi, ig2;
    unsigned short name[200];
    unsigned char out[256];
    unsigned int size, status, reads, traces, i;
    ULONG count;

    /* Keyboard and mouse: no gamepad, nothing written, nothing opens. */
    test_presented = 0;
    wine_nx_hid_gamepad_announce();
    assert( !test_value_count && !test_volatile_count && !wine_nx_hid_gamepad_announced() );
    assert( !wine_nx_hid_open( name, nt_name( "\\\\?\\HID#VID_045E&PID_028E&XI_00#0000#{6c53d5fd-6480-440f-b618-476750c5e1a6}",
                                              name, 0 ) ) );
    wine_nx_hid_poll();
    assert( !test_player_reads );
    puts( "keyboard and mouse: no gamepad announced or opened passed" );

    test_presented = 1;
    wine_nx_hid_gamepad_announce();
    assert( wine_nx_hid_gamepad_announced() );
    check_interface( ig_instance, hid_class, ig_path, sizeof(ig_path) );
    check_interface( xi_instance, xinput_class, xi_path, sizeof(xi_path) );
    assert( test_volatile_count == 6 );
    puts( "registry: both devices announced as cfgmgr32 and setupapi read them passed" );

    /* Names that are not the devices' open nothing. */
    assert( !wine_nx_hid_open( name, nt_name( "\\\\?\\HID#VID_045E&PID_028E&XI_00#0000", name, 0 ) ) );
    assert( !wine_nx_hid_open( name, nt_name( "\\\\?\\HID#VID_045E&PID_028E&XI_01#0000#{6c53d5fd-6480-440f-b618-476750c5e1a6}",
                                              name, 0 ) ) );
    assert( !wine_nx_hid_open( name, nt_name( xi_path, name, 0 ) - 2 ) );
    /* Nothing open yet: the poll does not read the pad. */
    wine_nx_hid_poll();
    assert( !test_player_reads );

    /* setupapi's path has the GUID in capitals, cfgmgr32's as it is. */
    open_device( &ig, ig_path, 1 );
    open_device( &xi, xi_path, 0 );
    assert( ig.caps.InputReportByteLength == 15 );
    assert( xi.caps.NumberInputButtonCaps && xi.caps.NumberInputValueCaps >= 6 );

    status = wine_nx_hid_ioctl( ig.file, IOCTL_HID_GET_PRODUCT_STRING, NULL, 0, out, sizeof(out), &size );
    assert( !status && size == sizeof(u"Controller (XBOX 360 For Windows)") &&
            !memcmp( out, u"Controller (XBOX 360 For Windows)", size ) );
    status = wine_nx_hid_ioctl( ig.file, IOCTL_GET_NUM_DEVICE_INPUT_BUFFERS, NULL, 0, out, sizeof(out), &size );
    assert( !status && size == 4 && *(ULONG *)out == 32 );
    count = 1;
    assert( wine_nx_hid_ioctl( ig.file, IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS, (unsigned char *)&count, 4, NULL, 0,
                               &size ) == STATUS_INVALID_PARAMETER );
    assert( wine_nx_hid_ioctl( ig.file, IOCTL_HID_SET_OUTPUT_REPORT, out, 4, NULL, 0, &size ) ==
            STATUS_INVALID_PARAMETER );
    assert( wine_nx_hid_write( ig.file, out, 4, &size ) == STATUS_INVALID_PARAMETER && !size );
    puts( "ioctls: collection information, descriptor, product, buffers as hidclass.sys passed" );

    /* A new open starts with the current report: centred, nothing pressed. */
    assert( read_report( &xi ) == STATUS_SUCCESS );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 1 ) == 0 );
    assert( !buttons( &xi ) );
    assert( read_report( &ig ) == STATUS_SUCCESS );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 0 ) == 32768 );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_Z, 0 ) == 32768 );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_HATSWITCH, 0 ) == 0 );
    assert( !buttons( &ig ) );
    /* Then the reads wait. */
    assert( read_report( &xi ) == STATUS_PENDING && read_report( &ig ) == STATUS_PENDING );
    puts( "reads: the current report first, then a wait passed" );

    /* A, B and Start, up on the pad, left stick right, right stick down, the
     * left trigger full. */
    set_pad( XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_DPAD_UP,
             32767, 32767, 0, -32768, 255, 0 );
    reads = test_player_reads;
    wine_nx_hid_poll();
    assert( test_player_reads == reads + 1 && test_device_reports == 1 );
    assert( read_report( &xi ) == STATUS_SUCCESS );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 1 ) == 32767 );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_Y, 1 ) == 32767 );  /* up, as XInput */
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_RY, 1 ) == -32768 );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_Z, 1 ) == 32767 );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_RZ, 1 ) == 0 );
    assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_HATSWITCH, 0 ) == 1 );
    /* A 1, B 2, Start 8, up 11 (winebus's order for an XInput pad). */
    assert( buttons( &xi ) == (1u << 0 | 1u << 1 | 1u << 7 | 1u << 10) );
    assert( read_report( &ig ) == STATUS_SUCCESS );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 0 ) == 65535 );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_Y, 0 ) == 0 );      /* up is low */
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_RY, 0 ) == 65535 );  /* down is high */
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_Z, 0 ) > 32768 );   /* left trigger */
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_HATSWITCH, 0 ) == 1 );
    assert( buttons( &ig ) == (1u << 0 | 1u << 1 | 1u << 7) );
    puts( "reports: sticks, triggers, hat and buttons as winexinput and winebus send them passed" );

    /* The same pad again: no report, no wake. */
    wine_nx_hid_poll();
    assert( test_device_reports == 1 && read_report( &xi ) == STATUS_PENDING );

    /* A report on demand is the current one. */
    out[0] = 0;
    status = wine_nx_hid_ioctl( ig.file, IOCTL_HID_GET_INPUT_REPORT, NULL, 0, out, ig.caps.InputReportByteLength,
                                &size );
    assert( !status && size == ig.caps.InputReportByteLength );
    memcpy( ig.report, out, size );
    assert( buttons( &ig ) == (1u << 0 | 1u << 1 | 1u << 7) );

    /* A disconnected pad reads as one at rest. */
    test_connected = 0;
    wine_nx_hid_poll();
    assert( test_device_reports == 2 && read_report( &ig ) == STATUS_SUCCESS && !buttons( &ig ) );
    assert( value( &ig, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 0 ) == 32768 );
    assert( read_report( &xi ) == STATUS_SUCCESS && !buttons( &xi ) );
    test_connected = 1;

    /* A full queue keeps the newest reports: 40 changes into 32 places. */
    for (i = 1; i <= 40; i++)
    {
        set_pad( 0, (SHORT)(i * 100), 0, 0, 0, 0, 0 );
        wine_nx_hid_poll();
    }
    for (i = 9; i <= 40; i++)
    {
        assert( read_report( &xi ) == STATUS_SUCCESS );
        assert( value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 1 ) == (LONG)(i * 100) );
    }
    assert( read_report( &xi ) == STATUS_PENDING );
    /* Two places, set through the ioctl: the last two survive. */
    count = 2;
    assert( !wine_nx_hid_ioctl( xi.file, IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS, (unsigned char *)&count, 4, NULL, 0,
                                &size ) );
    for (i = 1; i <= 5; i++)
    {
        set_pad( 0, (SHORT)(-(LONG)i * 100), 0, 0, 0, 0, 0 );
        wine_nx_hid_poll();
    }
    assert( read_report( &xi ) == STATUS_SUCCESS && value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 1 ) == -400 );
    assert( read_report( &xi ) == STATUS_SUCCESS && value( &xi, HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_X, 1 ) == -500 );
    assert( read_report( &xi ) == STATUS_PENDING );
    puts( "queues: oldest report dropped, resized as hidclass.sys passed" );

    /* Raw input is not given the pad: win32u then leaves it out of
     * GetRawInputDeviceList, and the ask is counted. */
    assert( wine_nx_hid_ioctl( ig.file, IOCTL_HID_GET_WINE_RAWINPUT_HANDLE, NULL, 0, out, sizeof(out), &size ) ==
            STATUS_NOT_SUPPORTED && !size );

    /* The counts every 10 s: the first tick starts them, the next before
     * 10 s writes nothing, then everything so far is written once. */
    wine_nx_pad_stats_tick( 1000 );
    traces = test_traces;
    wine_nx_pad_stats_tick( 10999 );
    assert( test_traces == traces );
    wine_nx_pad_stats_tick( 11000 );
    assert( test_traces == traces + 1 && strstr( test_trace, "[PAD] last 10 s:" ) );
    assert( strstr( test_trace, "raw input asked for it 1 times" ) );
    /* Nothing counted: no line. */
    wine_nx_pad_stats_tick( 21000 );
    assert( test_traces == traces + 1 );
    /* Five reads by XInput, two of them with a new button: A, then B added
     * to A; holding A again or letting go is no press. A read of the HID
     * device and an open are counted beside them. */
    wine_nx_pad_note_read( 0 );
    wine_nx_pad_note_read( XINPUT_GAMEPAD_A );
    wine_nx_pad_note_read( XINPUT_GAMEPAD_A );
    wine_nx_pad_note_read( XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B );
    wine_nx_pad_note_read( 0 );
    /* Two questions whether the pad is there, counted apart. */
    wine_nx_pad_note_ask();
    wine_nx_pad_note_ask();
    /* One set of its state, as SDL opens the pad. */
    wine_nx_pad_note_set();
    set_pad( XINPUT_GAMEPAD_X, 0, 0, 0, 0, 0, 0 );
    wine_nx_hid_poll();
    assert( read_report( &ig ) == STATUS_SUCCESS );
    wine_nx_pad_stats_tick( 31000 );
    assert( test_traces == traces + 2 );
    assert( !strcmp( test_trace, "[PAD] last 10 s: XInput player 1 read 5 times, 2 new presses, asked for 2 times, "
                                 "set 1 times; HID gamepad opened 0 times, 1 reports read; raw input asked for it "
                                 "0 times (not given)" ) );
    /* After 30 lines, one a minute: 28 more, each with a press, make 30. */
    for (i = 0; i < 28; i++)
    {
        wine_nx_pad_note_read( 0 );
        wine_nx_pad_note_read( XINPUT_GAMEPAD_A );
        wine_nx_pad_stats_tick( 41000 + i * 10000ull );
    }
    assert( test_traces == traces + 30 );
    traces = test_traces;
    wine_nx_pad_note_read( 0 );
    wine_nx_pad_note_read( XINPUT_GAMEPAD_B );
    wine_nx_pad_stats_tick( 341000 );
    assert( test_traces == traces );
    wine_nx_pad_stats_tick( 371000 );
    assert( test_traces == traces + 1 &&
            strstr( test_trace, "[PAD] last 60 s: XInput player 1 read 2 times, 1 new presses" ) );
    /* Only polling, as a game whose pad works: three lines, then none. A
     * set of the state each time, as a game rumbling every frame, is no
     * more than polling. */
    for (i = 0; i < 5; i++)
    {
        wine_nx_pad_note_read( 0 );
        wine_nx_pad_note_ask();
        wine_nx_pad_note_set();
        wine_nx_pad_stats_tick( 431000 + i * 60000ull );
    }
    assert( test_traces == traces + 4 &&
            strstr( test_trace, "read 1 times, 0 new presses, asked for 1 times, set 1 times" ) );
    /* A press is written again. */
    wine_nx_pad_note_read( XINPUT_GAMEPAD_A );
    wine_nx_pad_stats_tick( 731000 );
    assert( test_traces == traces + 5 && strstr( test_trace, "1 new presses" ) );
    puts( "counts: XInput reads and presses, HID opens and reads, raw input asks every 10 s passed" );

    /* A short read fails; a second open has its own queue. */
    assert( wine_nx_hid_read( ig.file, out, ig.caps.InputReportByteLength - 1, &size ) == STATUS_INVALID_BUFFER_SIZE );
    open_device( &ig2, ig_path, 0 );
    assert( read_report( &ig2 ) == STATUS_SUCCESS && read_report( &ig2 ) == STATUS_PENDING );
    wine_nx_hid_close( ig2.file );
    wine_nx_hid_close( ig.file );
    wine_nx_hid_close( xi.file );
    /* Nothing open: the pad is not read. */
    reads = test_player_reads;
    set_pad( XINPUT_GAMEPAD_Y, 0, 0, 0, 0, 0, 0 );
    wine_nx_hid_poll();
    assert( test_player_reads == reads );
    puts( "opens: own queues, closed, not polled when none is open passed" );
    free( ig.preparsed );
    free( ig2.preparsed );
    free( xi.preparsed );
    puts( "HID gamepad: registry, ioctls, reads and reports passed" );
    return 0;
}
