/* apartment_get_current_or_implicit_mta, cut out of dlls/combase/apartment.c
 * by check_combase_implicit_mta.py, on the host: the apartment calls it makes
 * stand in for combase's, and count what it does. */
#include <assert.h>
#include <stdio.h>

typedef void *CO_MTA_USAGE_COOKIE;
typedef int HRESULT;  /* 32 bits, as on Windows */
#define SUCCEEDED(hr) ((HRESULT)(hr) >= 0)
#define E_OUTOFMEMORY ((HRESULT)0x8007000eu)

struct apartment { int refs; };

static struct apartment current_object, other_mta, our_mta;
static struct apartment *current, *mta;
static int apt_cs, lock_depth, increments, errors, refuse, race;

static void EnterCriticalSection( int *cs ) { assert( cs == &apt_cs ); lock_depth++; }
static void LeaveCriticalSection( int *cs ) { assert( cs == &apt_cs && lock_depth > 0 ); lock_depth--; }
static unsigned long GetCurrentThreadId(void) { return 0x1c; }
#define ERR(...) (errors++, assert( lock_depth == 1 ), printf( "err:ole: " __VA_ARGS__ ))

static struct apartment *apartment_get_current_or_mta(void)
{
    struct apartment *apt = current ? current : mta;

    /* Another thread makes the MTA right after this one looked. */
    if (race && !apt)
    {
        race = 0;
        mta = &other_mta;
        return NULL;
    }
    if (apt) apt->refs++;
    return apt;
}

static HRESULT apartment_increment_mta_usage( CO_MTA_USAGE_COOKIE *cookie )
{
    static int cookie_object;

    assert( lock_depth == 1 );
    *cookie = NULL;
    if (refuse) return E_OUTOFMEMORY;
    increments++;
    if (mta) mta->refs++;
    else
    {
        mta = &our_mta;
        mta->refs = 1;
    }
    *cookie = &cookie_object;
    return 0;
}

struct apartment * apartment_get_current_or_implicit_mta(void);
#include "cut.c"

int main(void)
{
    /* A thread in an apartment gets it, and nothing is made. */
    current = &current_object;
    assert( apartment_get_current_or_implicit_mta() == &current_object && current_object.refs == 1 );
    assert( !increments && !errors && !lock_depth );
    current = NULL;

    /* No apartment, but another thread's MTA: that one, nothing made. */
    mta = &other_mta;
    assert( apartment_get_current_or_implicit_mta() == &other_mta && other_mta.refs == 1 );
    assert( !increments && !errors && !lock_depth );
    mta = NULL;

    /* Another thread's MTA made while this one looked: that one, nothing made. */
    race = 1;
    assert( apartment_get_current_or_implicit_mta() == &other_mta && other_mta.refs == 2 );
    assert( !increments && !errors && !lock_depth );
    mta = NULL;

    /* Neither: the MTA could not be made, the caller is refused, and asked again later. */
    refuse = 1;
    assert( !apartment_get_current_or_implicit_mta() );
    /* ...and says so, with what it found (Helldivers met the refusal
     * with no line at all). */
    assert( !increments && errors == 1 && !lock_depth );
    errors = 0;
    refuse = 0;

    /* Neither: one MTA made for the process, kept by its use count, said once. */
    assert( apartment_get_current_or_implicit_mta() == &our_mta );
    assert( increments == 1 && errors == 1 && !lock_depth && our_mta.refs == 2 );
    assert( apartment_get_current_or_implicit_mta() == &our_mta );
    assert( increments == 1 && errors == 1 && our_mta.refs == 3 );

    /* Once for the process: were the MTA gone, none is made again. */
    mta = NULL;
    assert( !apartment_get_current_or_implicit_mta() );
    assert( increments == 1 && errors == 2 && !lock_depth );

    puts( "combase implicit MTA: an apartment, another MTA, a refusal, one MTA made once passed" );
    return 0;
}
