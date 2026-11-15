#include <stdio.h>
#include <string.h>

#include "launcher_mono.h"
#include "launcher_pe.h"
#include "launcher_ui.h"
#include "wine_mono.h"

#define TITLE ".NET (Wine Mono)"

/* A game that imports mscoree.dll, as UE3/UDK games with a .NET part do, is
 * offered Mono before it first starts. */
int launcher_mono_uses_dotnet( const char *program )
{
    struct launcher_pe pe;
    int uses;

    if (!program || !launcher_pe_open( &pe, program )) return 0;
    uses = launcher_pe_imports( &pe, "mscoree.dll" );
    launcher_pe_close( &pe );
    return uses;
}

struct install_progress
{
    struct ui *ui;
    enum wine_mono_stage stage;
    Uint32 last_draw;
    int started;
};

static int install_progress( void *opaque, enum wine_mono_stage stage,
                             unsigned long long current, unsigned long long total )
{
    struct install_progress *p = opaque;
    Uint32 now = SDL_GetTicks();
    const char *status;

    if (p->started && stage == p->stage && now - p->last_draw < 40 && (!total || current < total))
        return !p->ui->running;
    switch (stage)
    {
    case WINE_MONO_DOWNLOAD: status = "Downloading from WineHQ..."; break;
    case WINE_MONO_VERIFY: status = "Verifying the archive..."; break;
    default: status = "Unpacking the x86 and x64 runtimes..."; break;
    }
    p->stage = stage;
    p->last_draw = now;
    p->started = 1;
    return ui_progress_update_cancellable( p->ui, "Installing Wine Mono " WINE_MONO_VERSION, status,
                                           (unsigned int)current, (unsigned int)total ) || !p->ui->running;
}

/* What it is and what it takes, for the question that offers it. */
static void describe( const char *runtime_dir, char *text, size_t size )
{
    char archive[1024];

    if (wine_mono_card_archive( runtime_dir, archive, sizeof(archive) ))
        snprintf( text, size, "Wine Mono %s is the .NET Wine runs such games on. The archive copied to the card "
                  "is used: nothing is downloaded, and %d MB go to C:\\windows\\mono.",
                  WINE_MONO_VERSION, WINE_MONO_INSTALLED_MB );
    else
        snprintf( text, size, "Wine Mono %s is the .NET Wine runs such games on: a %llu MB download from WineHQ, "
                  "%d MB on the card in C:\\windows\\mono.", WINE_MONO_VERSION,
                  (WINE_MONO_ARCHIVE_SIZE + 1048575) / 1048576, WINE_MONO_INSTALLED_MB );
}

static int install( struct ui *ui, const char *runtime_dir )
{
    struct install_progress progress = { .ui = ui };
    enum wine_mono_result result;
    char text[768];

    ui_progress_begin( ui );
    result = wine_mono_install( runtime_dir, install_progress, &progress );
    ui_progress_end( ui );
    if (result == WINE_MONO_OK)
    {
        wine_mono_forget_wanted( runtime_dir );
        ui_toast( ui, "Wine Mono " WINE_MONO_VERSION " installed", 2500 );
        return 1;
    }
    if (!ui->running || result == WINE_MONO_CANCELLED) return 0;
    /* Unreachable servers are a fact of some networks: say where an archive
     * copied by hand is found, so the game needs no network at all. */
    if (result == WINE_MONO_NETWORK)
        snprintf( text, sizeof(text), "%s\n\nWithout a network, download " WINE_MONO_ARCHIVE " on a computer from "
                  "dl.winehq.org/wine/wine-mono/" WINE_MONO_VERSION ", copy it to the card as switch/wine/"
                  WINE_MONO_PARENT "/" WINE_MONO_ARCHIVE " and choose it again.", wine_mono_error( result ) );
    else snprintf( text, sizeof(text), "%s", wine_mono_error( result ) );
    ui_message( ui, TITLE, text );
    return 0;
}

const char *launcher_mono_status( const char *runtime_dir, int *tone )
{
    char archive[1024];

    *tone = UI_VALUE_NORMAL;
    if (wine_mono_installed( runtime_dir )) { *tone = UI_VALUE_SUCCESS; return "Installed"; }
    if (wine_mono_card_archive( runtime_dir, archive, sizeof(archive) )) return "Copied to the card";
    return "Not installed";
}

void launcher_mono_open( struct ui *ui, const char *runtime_dir )
{
    char text[1024], about[512], version[32], archive[1024];

    if (wine_mono_installed( runtime_dir ))
    {
        wine_mono_installed_version( runtime_dir, version, sizeof(version) );
        snprintf( text, sizeof(text), "Wine Mono %s is in C:\\windows\\mono\\mono-2.0, where games that use .NET "
                  "find it.\n\nInstall it again if one of them finds it damaged: %s.",
                  version[0] ? version : "from another source",
                  wine_mono_card_archive( runtime_dir, archive, sizeof(archive) ) ?
                  "from the archive copied to the card" : "it is downloaded from WineHQ again" );
        if (ui_confirm( ui, TITLE, text, "Install again" )) install( ui, runtime_dir );
        return;
    }
    describe( runtime_dir, about, sizeof(about) );
    snprintf( text, sizeof(text), "Some games use .NET and stop without it; their log says \"Wine Mono is not "
              "installed\".\n\n%s", about );
    if (ui_confirm( ui, TITLE, text, wine_mono_card_archive( runtime_dir, archive, sizeof(archive) ) ?
                    "Install" : "Download" ))
        install( ui, runtime_dir );
}

int launcher_mono_ready( struct ui *ui, const char *runtime_dir, const char *program, const char *dos,
                         const char *title )
{
    static const struct ui_hint hints[] = { { UI_A, "Install" }, { UI_X, "Start without it" }, { UI_B, "Cancel" } };
    char text[1024], about[512];
    int answer;

    int stopped = wine_mono_wanted( runtime_dir, program ) || (dos && dos[0] && wine_mono_wanted( runtime_dir, dos ));

    if (!stopped && (wine_mono_declined( runtime_dir, program ) || !launcher_mono_uses_dotnet( program ) ||
                     wine_mono_installed( runtime_dir )))
        return 1;
    if (wine_mono_installed( runtime_dir ))
    {
        wine_mono_forget_wanted( runtime_dir );
        return 1;
    }
    describe( runtime_dir, about, sizeof(about) );
    if (stopped)
        snprintf( text, sizeof(text), "%s stopped the last time because it asked for .NET, and Wine Mono was not on "
                  "the card.\n\n%s", title, about );
    else
        snprintf( text, sizeof(text), "%s uses .NET (it imports mscoree.dll), and Wine Mono is not on the card."
                  "\n\n%s", title, about );
    answer = ui_ask( ui, ".NET needed", text, hints, 3 );
    if (answer == UI_A) return install( ui, runtime_dir );
    if (answer != UI_X) return 0;
    /* Asked again only if it stops on it. */
    wine_mono_forget_wanted( runtime_dir );
    wine_mono_decline( runtime_dir, program );
    return 1;
}
