/* The launcher's background check of the Windows DLLs (source/launcher_dlls.c)
 * on a card that has the files and no record of them, as a card is left when
 * a computer takes switch/wine/horizon-dlls/manifest.json away: the check
 * writes the record, or says what to do when it cannot.
 *
 *     launcher_dlls SERVED CARD
 *
 * SERVED is the repository's manifest the check is given; CARD stands for
 * switch/wine and holds every file SERVED lists, byte for byte, and no record.
 * The drawing and the network are stubs; the worker, SDL's threads and
 * horizon_dlls.c are the launcher's own. Built by check_launcher_dlls.py, which
 * names the source in LAUNCHER_DLLS_SOURCE (a mutant of it, too). */
#include LAUNCHER_DLLS_SOURCE

#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond ); exit( 1 ); } } while (0)

static const char *served, *card;
static int fetches;
static SDL_mutex *trace_lock;
static char traces[16384], notice[256], confirm_text[1024];

void wine_nx_runtime_trace( const char *msg )
{
    SDL_LockMutex( trace_lock );
    if (strlen( traces ) + strlen( msg ) + 2 < sizeof(traces)) strcat( strcat( traces, msg ), "\n" );
    SDL_UnlockMutex( trace_lock );
}

/* The repository: its manifest from SERVED. Anything else would be a
 * download, which none of this needs. */
static enum horizon_dlls_result fetch( void *opaque, const char *url, horizon_dlls_sink sink, void *context,
                                       horizon_dlls_progress progress, void *progress_opaque )
{
    char buffer[65536];
    size_t got;
    FILE *file;

    (void)opaque; (void)progress; (void)progress_opaque;
    __atomic_add_fetch( &fetches, 1, __ATOMIC_RELAXED );
    if (strcmp( url, HORIZON_DLLS_MANIFEST_URL ) || !(file = fopen( served, "rb" ))) return HORIZON_DLLS_NETWORK;
    while ((got = fread( buffer, 1, sizeof(buffer), file )) > 0)
        if (!sink( context, buffer, got )) { fclose( file ); return HORIZON_DLLS_IO; }
    fclose( file );
    return HORIZON_DLLS_OK;
}

unsigned int horizon_dlls_curl_open( struct horizon_dlls_transport *transports, unsigned int count )
{
    for (unsigned int i = 0; i < count; i++) transports[i] = (struct horizon_dlls_transport){ fetch, NULL, NULL, NULL };
    return count;
}
void horizon_dlls_curl_close( struct horizon_dlls_transport *transports, unsigned int count ) { (void)transports; (void)count; }
const char *horizon_dlls_curl_last( const struct horizon_dlls_transport *transport ) { (void)transport; return ""; }

/* The screens: what was said is kept, nothing is drawn, nothing is chosen. */
void ui_notice( struct ui *ui, const char *text ) { (void)ui; snprintf( notice, sizeof(notice), "%s", text ); }
int ui_confirm( struct ui *ui, const char *title, const char *text, const char *yes )
{
    (void)ui; (void)title; (void)yes;
    snprintf( confirm_text, sizeof(confirm_text), "%s", text );
    return 0;
}
void ui_message( struct ui *ui, const char *title, const char *text ) { (void)ui; (void)title; (void)text; }
void ui_progress_begin( struct ui *ui ) { (void)ui; }
void ui_progress_end( struct ui *ui ) { (void)ui; }
int ui_begin_frame( struct ui *ui ) { (void)ui; return 0; }
int ui_poll( struct ui *ui, struct ui_input *input ) { (void)ui; (void)input; return 0; }
void ui_sound( struct ui *ui, enum launcher_sound sound ) { (void)ui; (void)sound; }
void ui_wait( struct ui *ui ) { (void)ui; }
void ui_fill( struct ui *ui, int x, int y, int w, int h, SDL_Color color ) { (void)ui; (void)x; (void)y; (void)w; (void)h; (void)color; }
void ui_background( struct ui *ui ) { (void)ui; }
void ui_rounded( struct ui *ui, int x, int y, int w, int h, int radius, SDL_Color color )
{
    (void)ui; (void)x; (void)y; (void)w; (void)h; (void)radius; (void)color;
}
void ui_rounded_texture( struct ui *ui, SDL_Texture *texture, const SDL_Rect *src, SDL_Rect rect, int radius,
                         SDL_Color mod )
{
    (void)ui; (void)texture; (void)src; (void)rect; (void)radius; (void)mod;
}
SDL_Texture *ui_sheen( struct ui *ui ) { (void)ui; return NULL; }
void ui_outline( struct ui *ui, int x, int y, int w, int h, int radius, int thickness, SDL_Color color )
{
    (void)ui; (void)x; (void)y; (void)w; (void)h; (void)radius; (void)thickness; (void)color;
}
void ui_text_fit( struct ui *ui, TTF_Font *font, int x, int y, int max_width, const char *text, SDL_Color color,
                  int scroll )
{
    (void)ui; (void)font; (void)x; (void)y; (void)max_width; (void)text; (void)color; (void)scroll;
}
void ui_text_right( struct ui *ui, TTF_Font *font, int right, int y, const char *text, SDL_Color color )
{
    (void)ui; (void)font; (void)right; (void)y; (void)text; (void)color;
}
void ui_hints_right( struct ui *ui, const struct ui_hint *hints, int count, int right, int y )
{
    (void)ui; (void)hints; (void)count; (void)right; (void)y;
}
void ui_fade( struct ui *ui ) { (void)ui; }
void ui_present( struct ui *ui ) { (void)ui; }
enum ui_action ui_list_run( struct ui *ui, struct ui_list *list, const char *title, const char *context,
                            const struct ui_row *rows, int count, int can_reset )
{
    (void)ui; (void)list; (void)title; (void)context; (void)rows; (void)count; (void)can_reset;
    return UI_ACTION_BACK;
}

static struct ui ui;

/* The launcher starting: its check in the background, waited for, and what
 * the launcher then says. */
static struct launcher_dlls *start_launcher( void )
{
    struct launcher_dlls *d;

    traces[0] = notice[0] = confirm_text[0] = 0;
    fetches = 0;
    CHECK( (d = launcher_dlls_create( &ui, card )) && d->thread );
    while (!SDL_AtomicGet( &d->done )) SDL_Delay( 5 );
    launcher_dlls_tick( d );
    CHECK( !d->thread );
    return d;
}

static int exists( const char *name )
{
    char path[1024];

    snprintf( path, sizeof(path), "%s/%s", card, name );
    return !access( path, F_OK );
}

static void move( const char *from, const char *to )
{
    char a[1024], b[1024];

    snprintf( a, sizeof(a), "%s/%s", card, from );
    snprintf( b, sizeof(b), "%s/%s", card, to );
    CHECK( !rename( a, b ) );
}

static const char written[] = "[DLLS] the card had the files but no record of them; the record is written";

int main( int argc, char **argv )
{
    struct launcher_dlls *d;
    unsigned int total;
    char path[1024];
    FILE *file;

    CHECK( argc == 3 );
    served = argv[1];
    card = argv[2];
    CHECK( !SDL_Init( 0 ) && (trace_lock = SDL_CreateMutex()) );
    CHECK( !exists( HORIZON_DLLS_MANIFEST ) );

    /* One file short: there is something to download, and the record waits
     * for it, as it always has. */
    move( "drive_c/windows/syswow64/quartz.dll", "quartz.dll.away" );
    d = start_launcher();
    CHECK( d->planned && d->plan.pending == 1 && !d->have_local && !d->record_failed );
    CHECK( !strstr( traces, "no record of them" ) && !exists( HORIZON_DLLS_MANIFEST ) );
    CHECK( !launcher_dlls_is_ready( d ) && !strcmp( notice, "Windows DLLs needed: Settings > System > Windows DLLs" ) );
    CHECK( fetches == 1 );
    launcher_dlls_destroy( d );
    printf( "one file short: 1 to download, no record written\n" );

    /* Every file there and the repository's: the check writes the record,
     * downloads nothing, and the card starts games. */
    move( "quartz.dll.away", "drive_c/windows/syswow64/quartz.dll" );
    d = start_launcher();
    total = d->remote.count;
    CHECK( total > 10 && strstr( traces, written ) && exists( HORIZON_DLLS_MANIFEST ) && exists( HORIZON_DLLS_CLASSES ) );
    CHECK( d->have_local && d->local.count == d->plan.current && d->plan.current == total - d->plan.unsupported );
    CHECK( d->plan.pending == 0 && d->result == HORIZON_DLLS_OK && !d->record_failed && fetches == 1 );
    CHECK( launcher_dlls_is_ready( d ) && !notice[0] && launcher_dlls_ready( d ) && !confirm_text[0] );
    launcher_dlls_destroy( d );
    printf( "files with no record: %u files read, the record written, nothing downloaded, games start\n", total );

    /* With the record there, nothing is read or written again. */
    d = start_launcher();
    CHECK( !strstr( traces, "no record of them" ) && d->have_local && d->plan.pending == 0 && fetches == 1 );
    launcher_dlls_destroy( d );
    printf( "recorded card: the record is not written again\n" );

    /* A folder that cannot be written in, as one a Mac left with its archive
     * bit set: a file in place of horizon-dlls has mkdir find it there and
     * every file in it fail to open. The player is told what to do. */
    move( "horizon-dlls", "horizon-dlls.away" );
    snprintf( path, sizeof(path), "%s/horizon-dlls", card );
    CHECK( (file = fopen( path, "wb" )) && !fclose( file ) );
    d = start_launcher();
    CHECK( strstr( traces, "[DLLS] the card has the files but no record of them, and the record could not be "
                           "written: A file could not be written to the SD card." ) );
    CHECK( d->record_failed && d->result == HORIZON_DLLS_IO && !launcher_dlls_is_ready( d ) );
    CHECK( strstr( notice, "could not be written" ) );
    CHECK( !launcher_dlls_ready( d ) && strstr( confirm_text, "Fix Archive bit" ) &&
           strstr( confirm_text, "switch/wine/horizon-dlls" ) );
    snprintf( path, sizeof(path), "%s/drive_c/windows/system32/ntdll.dll", card );
    CHECK( !access( path, F_OK ) );
    launcher_dlls_destroy( d );
    printf( "unwritable folder: the check says so in the log, and the player is told to fix the archive bit\n" );
    SDL_DestroyMutex( trace_lock );
    SDL_Quit();
    return 0;
}
