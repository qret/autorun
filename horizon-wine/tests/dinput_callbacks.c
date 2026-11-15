/*
 * DirectInput 8 as a 32-bit game sees it with the Switch pad
 * (tests/check_dinput_callbacks.py): Wine's dinput.c, ansi.c, device.c,
 * data_formats.c and Autorun's joystick_nx.c, built as the PE tree builds
 * dinput8.dll for i386, linked into this program, which runs as a 32-bit
 * Windows process. The pad's state, the registry keys joystick_nx writes and
 * the HID interface list it reads are this file's. Each case runs in a
 * process of its own, since one that fails may take the stack with it:
 *
 *   dinput_callbacks.exe CASE
 *
 * The callbacks are a game's: WINAPI ones, a cdecl one that leaves its two
 * arguments on the stack (The Wolf Among Us's EnumDevicesA callback), one that
 * takes a third off, one that keeps none of ebx, esi and edi. A fault is
 * reported as the runtime's log reports one, with what eip points at.
 */

#define DIRECTINPUT_VERSION 0x0800
#define COBJMACROS
#include <windows.h>
#include <dinput.h>
#include <xinput.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

extern const DIDATAFORMAT c_dfDIJoystick2;

/* What Wine's PE modules take from ntdll and winecrt0. */
unsigned char __cdecl __wine_dbg_get_channel_flags( void *channel ) { return 0; }
int __cdecl __wine_dbg_header( int cls, void *channel, const char *function ) { return -1; }
int __cdecl __wine_dbg_output( const char *str )
{
    fputs( str, stdout );
    fflush( stdout );
    return strlen( str );
}
const char * __cdecl __wine_dbg_strdup( const char *str )
{
    static char buffers[16][1024];
    static unsigned int next;
    char *buffer = buffers[next++ % 16];
    lstrcpynA( buffer, str, sizeof(buffers[0]) );
    return buffer;
}
long long __stdcall test_alldiv( long long a, long long b ) __asm__("__alldiv");
long long __stdcall test_alldiv( long long a, long long b ) { return a / b; }

/* The runtime's side of joystick_nx (xinput_unix.c): one pad, player 1. */
struct nx_xinput_state_params
{
    DWORD index;
    DWORD connected;
    XINPUT_STATE state;
};
static XINPUT_STATE pad_state;
static LONG WINAPI fake_unix_call( UINT64 handle, unsigned int code, void *args )
{
    struct nx_xinput_state_params *params = args;
    if (code != 0) return 0xc0000002;
    params->connected = 1;
    params->state = pad_state;
    return 0;
}
UINT64 __wine_unixlib_handle = 1;
LONG (WINAPI *__wine_unix_call_dispatcher)( UINT64, unsigned int, void * ) = fake_unix_call;
LONG WINAPI __wine_init_unix_call(void) { return 0; }

/* The registry joystick_nx writes, kept here. */
static int keys_created;
LONG WINAPI fake_RegCreateKeyExW( HKEY root, const WCHAR *name, DWORD reserved, WCHAR *class, DWORD options,
                                  REGSAM access, SECURITY_ATTRIBUTES *security, HKEY *key, DWORD *disposition )
{
    keys_created++;
    *key = (HKEY)0x1234;
    return 0;
}
LONG WINAPI fake_RegSetValueExW( HKEY key, const WCHAR *name, DWORD reserved, DWORD type, const BYTE *data, DWORD size )
{
    return 0;
}
LONG WINAPI fake_RegCloseKey( HKEY key ) { return 0; }
LONG WINAPI fake_RegDeleteKeyW( HKEY key, const WCHAR *name ) { return 0; }

/* The HID interfaces cfgmgr32 lists: another HID device first, then the
 * runtime's two (hid_gamepad.c), as cfgmgr32 hands them out. */
static const GUID hid_guid = {0x4d1e55b2, 0xf16f, 0x11cf, {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
static const GUID hid_class_guid = {0x745a17a0, 0x74d3, 0x11d0, {0xb6, 0xfe, 0x00, 0xa0, 0xc9, 0x0f, 0x57, 0xda}};
static const WCHAR ig_path[] = L"\\\\?\\HID#VID_045E&PID_028E&IG_00#0000#{4d1e55b2-f16f-11cf-88cb-001111000030}";
static const WCHAR hid_list[] =
    L"\\\\?\\HID#VID_046D&PID_C52B&MI_00#0000#{4d1e55b2-f16f-11cf-88cb-001111000030}\0"
    L"\\\\?\\HID#VID_045E&PID_028E&XI_00#0000#{4d1e55b2-f16f-11cf-88cb-001111000030}\0"
    L"\\\\?\\HID#VID_045E&PID_028E&IG_00#0000#{4d1e55b2-f16f-11cf-88cb-001111000030}\0";
void WINAPI fake_HidD_GetHidGuid( GUID *guid ) { *guid = hid_guid; }
DWORD WINAPI fake_CM_Get_Device_Interface_List_SizeW( ULONG *length, GUID *class, WCHAR *instance, ULONG flags )
{
    if (memcmp( class, &hid_guid, sizeof(GUID) )) return 0x1f;
    *length = ARRAYSIZE(hid_list);
    return 0;
}
DWORD WINAPI fake_CM_Get_Device_Interface_ListW( GUID *class, WCHAR *instance, WCHAR *buffer, ULONG length, ULONG flags )
{
    if (memcmp( class, &hid_guid, sizeof(GUID) ) || length < ARRAYSIZE(hid_list)) return 0x1a;
    memcpy( buffer, hid_list, sizeof(hid_list) );
    return 0;
}

/* What dinput.c and device.c take from the rest of dinput8.dll. */
HRESULT mouse_enum_device( DWORD type, DWORD flags, DIDEVICEINSTANCEW *instance, DWORD version ) { return S_FALSE; }
HRESULT keyboard_enum_device( DWORD type, DWORD flags, DIDEVICEINSTANCEW *instance, DWORD version ) { return S_FALSE; }
HRESULT mouse_create_device( void *dinput, const GUID *guid, void **out ) { return DIERR_DEVICENOTREG; }
HRESULT keyboard_create_device( void *dinput, const GUID *guid, void **out ) { return DIERR_DEVICENOTREG; }
HRESULT hid_joystick_enum_device( DWORD type, DWORD flags, DIDEVICEINSTANCEW *instance, DWORD version, int index )
{
    return DIERR_DEVICENOTREG;
}
HRESULT hid_joystick_create_device( void *dinput, const GUID *guid, void **out ) { return DIERR_DEVICENOTREG; }
HRESULT hid_joystick_refresh_devices(void) { return DI_OK; }
HINSTANCE DINPUT_instance;
int _fltused = 0x9875;
void input_thread_add_user(void) {}
void input_thread_remove_user(void) {}
void dinput_hooks_acquire_device( void *iface ) {}
void dinput_hooks_unacquire_device( void *iface ) {}
HRESULT _configure_devices( void *iface, void *callback, void *params, DWORD flags, void *context ) { return E_NOTIMPL; }

/* A game hands DirectInput a callback of the wrong convention through a cast. */
#define AS( type, function ) ((type)(void *)(function))

#define check( expr ) do { if (!(expr)) { printf( "FAILED %s:%d: %s\n", __FILE__, __LINE__, #expr ); \
                                         fflush( stdout ); ExitProcess( 2 ); } } while (0)

static LONG CALLBACK fault( EXCEPTION_POINTERS *info )
{
    const EXCEPTION_RECORD *record = info->ExceptionRecord;
    const CONTEXT *context = info->ContextRecord;
    const NT_TIB *tib = (const NT_TIB *)NtCurrentTeb();
    BOOL on_stack = context->Eip >= (DWORD)tib->StackLimit && context->Eip < (DWORD)tib->StackBase;
    DWORD at = 0;

    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && record->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!IsBadReadPtr( (void *)context->Eip, 4 )) at = *(DWORD *)context->Eip;
    printf( "FAULT code=%08lx eip=%08lx esp=%08lx ebp=%08lx ebx=%08lx params=%lu:%08lx; at eip %08lx%s%s\n",
            record->ExceptionCode, context->Eip, context->Esp, context->Ebp, context->Ebx,
            record->NumberParameters ? (DWORD)record->ExceptionInformation[0] : 0,
            record->NumberParameters > 1 ? (DWORD)record->ExceptionInformation[1] : 0, at,
            on_stack ? "; eip on the stack" : "",
            at == sizeof(DIDEVICEINSTANCEW) ? ", sizeof(DIDEVICEINSTANCEW): eip is the instance being enumerated" : "" );
    fflush( stdout );
    ExitProcess( 3 );
    return EXCEPTION_CONTINUE_SEARCH;
}

static const GUID instance_guid = {0x4e580000, 0x4155, 0x544f, {0x52, 0x55, 0x4e, 0, 0, 0, 0, 1}};
static const GUID product_guid = {0x028e045e, 0, 0, {0, 0, 'P', 'I', 'D', 'V', 'I', 'D'}};

static struct
{
    unsigned int count;
    DIDEVICEINSTANCEA instance_a;
    DIDEVICEINSTANCEW instance_w;
    WCHAR objects[16][MAX_PATH];
    DIDEVICEOBJECTINSTANCEA object[16];
    unsigned int objects_count;
    DWORD remaining;
} seen;

static BOOL WINAPI devices_a_winapi( const DIDEVICEINSTANCEA *instance, void *ref )
{
    check( ref == &seen );
    seen.instance_a = *instance;
    seen.count++;
    return DIENUM_CONTINUE;
}

static BOOL __cdecl devices_a_cdecl( const DIDEVICEINSTANCEA *instance, void *ref )
{
    check( ref == &seen );
    seen.instance_a = *instance;
    seen.count++;
    return DIENUM_CONTINUE;
}

static BOOL __cdecl devices_w_cdecl( const DIDEVICEINSTANCEW *instance, void *ref )
{
    check( ref == &seen );
    seen.instance_w = *instance;
    seen.count++;
    return DIENUM_CONTINUE;
}

/* Returns DIENUM_CONTINUE as a WINAPI callback of three arguments would, and
 * with ebx, esi and edi changed. */
BOOL WINAPI devices_takes_three( const void *instance, void *ref, void *extra );
__asm__( ".globl _devices_takes_three@12\n_devices_takes_three@12:\n\t"
         "incl _takes_three_calls\n\tmovl $1,%eax\n\tret $12" );
BOOL WINAPI devices_keeps_no_register( const void *instance, void *ref );
__asm__( ".globl _devices_keeps_no_register@8\n_devices_keeps_no_register@8:\n\t"
         "incl _takes_three_calls\n\tmovl $0x11111111,%ebx\n\tmovl $0x22222222,%esi\n\t"
         "movl $0x33333333,%edi\n\tmovl $1,%eax\n\tret $8" );
int takes_three_calls;

/* The wrapper itself (dinput.c), called with ebx, esi and edi set, around the
 * callback above that changes them: they must come back. */
extern BOOL enum_callback_wrapper( void *callback, const void *instance, void *ref );
DWORD kept_ebx, kept_esi, kept_edi;
static void call_wrapper_keeping_registers(void)
{
    __asm__ volatile( "pushl %%ebx\n\tpushl %%esi\n\tpushl %%edi\n\t"
                      "movl $0xb0b0b0b0,%%ebx\n\tmovl $0x50505050,%%esi\n\tmovl $0xd0d0d0d0,%%edi\n\t"
                      "pushl $0\n\tpushl $0\n\tpushl $_devices_keeps_no_register@8\n\t"
                      "call _enum_callback_wrapper\n\t"
                      "addl $12,%%esp\n\t"
                      "movl %%ebx,_kept_ebx\n\tmovl %%esi,_kept_esi\n\tmovl %%edi,_kept_edi\n\t"
                      "popl %%edi\n\tpopl %%esi\n\tpopl %%ebx"
                      : : : "eax", "ecx", "edx", "memory" );
}

static BOOL __cdecl objects_a_cdecl( const DIDEVICEOBJECTINSTANCEA *object, void *ref )
{
    check( ref == &seen && seen.objects_count < 16 );
    seen.object[seen.objects_count] = *object;
    MultiByteToWideChar( CP_ACP, 0, object->tszName, -1, seen.objects[seen.objects_count], MAX_PATH );
    seen.objects_count++;
    return DIENUM_CONTINUE;
}

static BOOL __cdecl semantics_a_cdecl( const DIDEVICEINSTANCEA *instance, IDirectInputDevice8A *device, DWORD flags,
                                       DWORD remaining, void *ref )
{
    check( ref == &seen && device );
    seen.instance_a = *instance;
    seen.remaining = remaining;
    seen.count++;
    return DIENUM_CONTINUE;
}

static IDirectInput8A *create_a(void)
{
    IDirectInput8A *dinput = NULL;
    check( DirectInput8Create( GetModuleHandleW( NULL ), DIRECTINPUT_VERSION, &IID_IDirectInput8A,
                               (void **)&dinput, NULL ) == DI_OK );
    return dinput;
}

static void check_pad_instance_a( const DIDEVICEINSTANCEA *instance )
{
    check( instance->dwSize == sizeof(DIDEVICEINSTANCEA) );
    check( !memcmp( &instance->guidInstance, &instance_guid, sizeof(GUID) ) );
    check( !memcmp( &instance->guidProduct, &product_guid, sizeof(GUID) ) );
    check( instance->dwDevType == 0x00010215 );
    check( !strcmp( instance->tszInstanceName, "Controller (XBOX 360 For Windows)" ) );
    check( !strcmp( instance->tszProductName, "Controller (XBOX 360 For Windows)" ) );
    check( instance->wUsagePage == 1 && instance->wUsage == 5 );
}

static void enum_devices_a( LPDIENUMDEVICESCALLBACKA callback )
{
    IDirectInput8A *dinput = create_a();
    check( IDirectInput8_EnumDevices( dinput, DI8DEVCLASS_GAMECTRL, callback, &seen, DIEDFL_ATTACHEDONLY ) == DI_OK );
    IDirectInput8_Release( dinput );
}

static void case_device(void)
{
    static const WCHAR *names[16] = {L"X Axis", L"Y Axis", L"Z Axis", L"X Rotation", L"Y Rotation", L"Hat Switch",
        L"Button 0", L"Button 1", L"Button 2", L"Button 3", L"Button 4", L"Button 5", L"Button 6", L"Button 7",
        L"Button 8", L"Button 9"};
    IDirectInput8A *dinput = create_a();
    IDirectInputDevice8A *device;
    DIDEVCAPS caps = {sizeof(caps)};
    DIDEVICEINSTANCEA info = {sizeof(info)};
    DIPROPDWORD vidpid = {{sizeof(vidpid), sizeof(DIPROPHEADER), 0, DIPH_DEVICE}};
    DIPROPGUIDANDPATH path = {{sizeof(path), sizeof(DIPROPHEADER), 0, DIPH_DEVICE}};
    DIPROPSTRING name = {{sizeof(name), sizeof(DIPROPHEADER), 0, DIPH_DEVICE}};
    DIJOYSTATE2 state;
    unsigned int i;

    check( IDirectInput8_CreateDevice( dinput, &instance_guid, &device, NULL ) == DI_OK );
    check( IDirectInputDevice8_GetCapabilities( device, &caps ) == DI_OK );
    check( caps.dwDevType == 0x00010215 && caps.dwAxes == 5 && caps.dwButtons == 10 && caps.dwPOVs == 1 );
    check( IDirectInputDevice8_GetDeviceInfo( device, &info ) == DI_OK );
    check_pad_instance_a( &info );
    check( IDirectInputDevice8_EnumObjects( device, AS( LPDIENUMDEVICEOBJECTSCALLBACKA, objects_a_cdecl ), &seen,
                                                   DIDFT_ALL ) == DI_OK );
    check( seen.objects_count == 16 );
    for (i = 0; i < 16; i++)
    {
        check( !wcscmp( seen.objects[i], names[i] ) );
        check( seen.object[i].wUsagePage == (i < 6 ? 1 : 9) );
        check( seen.object[i].wUsage == (i < 5 ? 0x30 + i : i == 5 ? 0x39 : i - 5) );
    }
    check( IDirectInputDevice8_GetProperty( device, DIPROP_VIDPID, &vidpid.diph ) == DI_OK );
    check( vidpid.dwData == 0x028e045e );
    check( IDirectInputDevice8_GetProperty( device, DIPROP_PRODUCTNAME, &name.diph ) == DI_OK );
    check( !wcscmp( name.wsz, L"Controller (XBOX 360 For Windows)" ) );
    check( IDirectInputDevice8_GetProperty( device, DIPROP_GUIDANDPATH, &path.diph ) == DI_OK );
    check( !memcmp( &path.guidClass, &hid_class_guid, sizeof(GUID) ) );
    check( !wcscmp( path.wszPath, ig_path ) );

    pad_state.Gamepad.sThumbLX = 32767;
    pad_state.Gamepad.sThumbLY = 32767;
    pad_state.Gamepad.bLeftTrigger = 255;
    pad_state.Gamepad.wButtons = XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_UP;
    check( IDirectInputDevice8_SetDataFormat( device, &c_dfDIJoystick2 ) == DI_OK );
    check( IDirectInputDevice8_Acquire( device ) == DI_OK );
    check( IDirectInputDevice8_GetDeviceState( device, sizeof(state), &state ) == DI_OK );
    printf( "state lX %ld lY %ld lZ %ld lRx %ld pov %lu button0 %#x button1 %#x\n", state.lX, state.lY, state.lZ,
            state.lRx, state.rgdwPOV[0], state.rgbButtons[0], state.rgbButtons[1] );
    check( state.lX == 65535 && state.lY == 0 && state.lZ == 65535 && state.lRx == 32768 );
    check( state.rgdwPOV[0] == 0 && state.rgbButtons[0] == 0x80 && !state.rgbButtons[1] );
    IDirectInputDevice8_Release( device );
    IDirectInput8_Release( dinput );
}

static void case_semantics(void)
{
    IDirectInput8A *dinput = create_a();
    DIACTIONA action = {.uAppData = 1, .dwSemantic = DIAXIS_ANY_X_1, .lptszActionName = "Steer"};
    DIACTIONFORMATA format = {sizeof(format), sizeof(DIACTIONA), sizeof(DWORD), 1, &action,
                              {0x12345678, 1, 2, {3}}, 0x01000000 /* DIVIRTUAL_DRIVING_RACE */};

    check( IDirectInput8_EnumDevicesBySemantics( dinput, NULL, &format,
                                                 AS( LPDIENUMDEVICESBYSEMANTICSCBA, semantics_a_cdecl ), &seen,
                                                 DIEDBSFL_ATTACHEDONLY ) == DI_OK );
    check( seen.count == 1 && !seen.remaining );
    check_pad_instance_a( &seen.instance_a );
    IDirectInput8_Release( dinput );
}

int main( int argc, char **argv )
{
    const char *name = argc > 1 ? argv[1] : "";
    IDirectInput8W *dinput_w;

    AddVectoredExceptionHandler( 1, fault );
    if (!strcmp( name, "enum-a-winapi" ))
    {
        enum_devices_a( devices_a_winapi );
        check( seen.count == 1 );
        check_pad_instance_a( &seen.instance_a );
    }
    else if (!strcmp( name, "enum-a-cdecl" ))
    {
        enum_devices_a( AS( LPDIENUMDEVICESCALLBACKA, devices_a_cdecl ) );
        check( seen.count == 1 );
        check_pad_instance_a( &seen.instance_a );
    }
    else if (!strcmp( name, "enum-w-cdecl" ))
    {
        check( DirectInput8Create( GetModuleHandleW( NULL ), DIRECTINPUT_VERSION, &IID_IDirectInput8W,
                                   (void **)&dinput_w, NULL ) == DI_OK );
        check( IDirectInput8_EnumDevices( dinput_w, DI8DEVCLASS_GAMECTRL, AS( LPDIENUMDEVICESCALLBACKW, devices_w_cdecl ),
                                          &seen, DIEDFL_ATTACHEDONLY ) == DI_OK );
        IDirectInput8_Release( dinput_w );
        check( seen.count == 1 && !wcscmp( seen.instance_w.tszInstanceName, L"Controller (XBOX 360 For Windows)" ) );
    }
    else if (!strcmp( name, "enum-a-takes-three" ))
    {
        enum_devices_a( AS( LPDIENUMDEVICESCALLBACKA, devices_takes_three ) );
        check( takes_three_calls == 1 );
    }
    else if (!strcmp( name, "enum-w-keeps-no-register" ))
    {
        check( DirectInput8Create( GetModuleHandleW( NULL ), DIRECTINPUT_VERSION, &IID_IDirectInput8W,
                                   (void **)&dinput_w, NULL ) == DI_OK );
        check( IDirectInput8_EnumDevices( dinput_w, DI8DEVCLASS_GAMECTRL,
                                          AS( LPDIENUMDEVICESCALLBACKW, devices_keeps_no_register ), &seen,
                                          DIEDFL_ATTACHEDONLY ) == DI_OK );
        IDirectInput8_Release( dinput_w );
        check( takes_three_calls == 1 );
        call_wrapper_keeping_registers();
        check( takes_three_calls == 2 );
        check( kept_ebx == 0xb0b0b0b0 && kept_esi == 0x50505050 && kept_edi == 0xd0d0d0d0 );
    }
    else if (!strcmp( name, "device" )) case_device();
    else if (!strcmp( name, "semantics-a-cdecl" )) case_semantics();
    else
    {
        printf( "no case %s\n", name );
        return 1;
    }
    check( keys_created == 1 );
    printf( "passed %s\n", name );
    return 0;
}
