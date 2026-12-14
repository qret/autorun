#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "launcher_graphics.h"
#include "launcher_settings.h"
#include "launcher_ui.h"
#include "dxvk_releases.h"

struct graphics_catalog
{
    const char *root;
    int vkd3d, count, pending_count, refreshed, revision;
    enum dxvk_source source;
    struct dxvk_release releases[DXVK_MAX_RELEASES], pending[DXVK_MAX_RELEASES];
    SDL_Thread *thread;
    SDL_atomic_t done, cancel;
    enum dxvk_result result;
};

struct launcher_graphics
{
    struct ui *ui;
    char root[768];
    struct graphics_catalog *catalogs[DXVK_SOURCE_COUNT + 1];
};

static const char *const source_names[DXVK_SOURCE_COUNT] =
    { "Official DXVK", "DXVK Sarek", "DXVK Async" };

static const char *backend_name( int vkd3d, enum dxvk_source source )
{
    return vkd3d ? "VKD3D" : source_names[source];
}

static void resolve_version( struct launcher_graphics *g, unsigned short machine, int vkd3d, enum dxvk_source source,
                             const char *version, struct dxvk_version *selected )
{
    if (vkd3d) vkd3d_resolve_version( g->root, machine, version, selected );
    else dxvk_resolve_version( source, g->root, machine, version, selected );
}

static enum dxvk_result release_catalog( struct graphics_catalog *c, struct dxvk_release *releases,
                                         int *count, int cache_only, dxvk_progress_callback progress, void *opaque )
{
    if (c->vkd3d)
        return vkd3d_release_catalog( c->root, releases, DXVK_MAX_RELEASES, count, cache_only, progress, opaque );
    return dxvk_release_catalog( c->source, c->root, releases, DXVK_MAX_RELEASES, count, cache_only, progress, opaque );
}

static int catalog_progress( void *opaque, enum dxvk_progress_stage stage,
                             unsigned long long current, unsigned long long total )
{
    struct graphics_catalog *c = opaque;
    (void)stage; (void)current; (void)total;
    return SDL_AtomicGet( &c->cancel );
}

static int catalog_worker( void *opaque )
{
    struct graphics_catalog *c = opaque;
    SDL_Event event = {0};

    c->result = release_catalog( c, c->pending, &c->pending_count, 0, catalog_progress, c );
    SDL_AtomicSet( &c->done, 1 );
    event.type = SDL_USEREVENT;
    SDL_PushEvent( &event );
    return 0;
}

static void poll_catalog( struct graphics_catalog *c )
{
    if (!c->thread || !SDL_AtomicGet( &c->done )) return;
    SDL_WaitThread( c->thread, NULL );
    c->thread = NULL;
    if (c->result == DXVK_OK)
    {
        c->count = c->pending_count;
        memcpy( c->releases, c->pending, c->count * sizeof(*c->releases) );
        c->refreshed = 1;
    }
    c->revision++;
}

static struct graphics_catalog *open_catalog( struct launcher_graphics *g, int vkd3d, enum dxvk_source source )
{
    if (!vkd3d && (source < 0 || source >= DXVK_SOURCE_COUNT)) return NULL;
    int index = vkd3d ? DXVK_SOURCE_COUNT : source;
    struct graphics_catalog *c = g->catalogs[index];

    if (!c)
    {
        if (!(c = calloc( 1, sizeof(*c) ))) return NULL;
        c->root = g->root;
        c->vkd3d = vkd3d;
        c->source = source;
        c->revision = 1;
        c->result = release_catalog( c, c->releases, &c->count, 1, NULL, NULL );
        g->catalogs[index] = c;
    }
    poll_catalog( c );
    if (!c->thread && !c->refreshed)
    {
        SDL_AtomicSet( &c->cancel, 0 );
        SDL_AtomicSet( &c->done, 0 );
        c->thread = SDL_CreateThreadWithStackSize( catalog_worker, "graphics-releases", 256 * 1024, c );
        if (!c->thread) c->result = DXVK_IO_ERROR;
    }
    return c;
}

struct launcher_graphics *launcher_graphics_create( struct ui *ui, const char *runtime_dir )
{
    struct launcher_graphics *g;

    if (strlen( runtime_dir ) >= sizeof(g->root) || !(g = calloc( 1, sizeof(*g) ))) return NULL;
    g->ui = ui;
    strcpy( g->root, runtime_dir );
    return g;
}

void launcher_graphics_destroy( struct launcher_graphics *g )
{
    int i;

    if (!g) return;
    for (i = 0; i < DXVK_SOURCE_COUNT + 1; i++)
        if (g->catalogs[i]) SDL_AtomicSet( &g->catalogs[i]->cancel, 1 );
    for (i = 0; i < DXVK_SOURCE_COUNT + 1; i++)
    {
        if (!g->catalogs[i]) continue;
        if (g->catalogs[i]->thread) SDL_WaitThread( g->catalogs[i]->thread, NULL );
        free( g->catalogs[i] );
    }
    free( g );
}

struct install_progress
{
    struct ui *ui;
    const struct dxvk_release *release;
    const char *name;
    const char *host;
    enum dxvk_progress_stage stage;
    Uint32 last_draw;
    int started;
};

static int install_progress( void *opaque, enum dxvk_progress_stage stage,
                              unsigned long long current, unsigned long long total )
{
    struct install_progress *p = opaque;
    const char *status;
    char title[96];
    Uint32 now = SDL_GetTicks();

    if (stage == DXVK_PROGRESS_DOWNLOAD && !total) total = p->release->size;
    if (p->started && stage == p->stage && now - p->last_draw < 40 && (!total || current < total))
        return !p->ui->running;
    switch (stage)
    {
    case DXVK_PROGRESS_DOWNLOAD: status = p->host; break;
    case DXVK_PROGRESS_VERIFY: status = "Verifying download..."; current = total = 0; break;
    default: status = "Installing x86 and x64 files..."; current = total = 0; break;
    }
    snprintf( title, sizeof(title), "Installing %s %s", p->name, p->release->version );
    ui_progress_update( p->ui, title, status, current, total );
    p->stage = stage;
    p->last_draw = now;
    p->started = 1;
    return !p->ui->running;
}

static int install_release( struct launcher_graphics *g, int vkd3d, enum dxvk_source source,
                            const struct dxvk_release *release )
{
    struct install_progress progress = { .ui = g->ui, .release = release,
        .name = backend_name( vkd3d, source ),
        .host = source == DXVK_SOURCE_GPLASYNC && !vkd3d ? "Downloading from GitLab..." : "Downloading from GitHub..." };
    enum dxvk_result result;

    ui_progress_begin( g->ui );
    result = vkd3d ? vkd3d_install_release( g->root, release, install_progress, &progress ) :
             dxvk_install_release( source, g->root, release, install_progress, &progress );
    ui_progress_end( g->ui );
    if (result != DXVK_OK && g->ui->running)
        ui_message( g->ui, progress.name, dxvk_result_message( result ) );
    return result == DXVK_OK;
}

struct release_menu
{
    struct graphics_catalog *catalog;
    enum dxvk_source source;
    unsigned short machine;
    int combined;
    struct dxvk_version selected;
    /* Rows: the releases, the selected version when they lack it, then
     * Autorun's own builds on the card (ids -2 - index into own). */
    struct ui_row rows[2 * DXVK_MAX_RELEASES + 1];
    int ids[2 * DXVK_MAX_RELEASES + 1], count, revision;
    char own[DXVK_MAX_RELEASES][32];
};

static int update_menu( void *opaque, int *selection )
{
    struct release_menu *m = opaque;
    struct graphics_catalog *c = m->catalog;
    char focused[32], bundled[32] = "";
    int i, latest = -1, latest_row = 0, current = -1, have_selected = 0, root_installed;

    poll_catalog( c );
    if (m->revision == c->revision) return m->count;
    snprintf( focused, sizeof(focused), "%s", m->count && !m->rows[*selection].disabled
              ? m->rows[*selection].label : m->selected.version );
    m->revision = c->revision;
    m->count = 0;
    memset( m->rows, 0, sizeof(m->rows) );
    root_installed = c->vkd3d ? vkd3d_release_installed( c->root, m->machine, "" ) :
                     dxvk_release_installed( m->source, c->root, m->machine, "" );
    if (root_installed)
    {
        if (c->vkd3d) vkd3d_root_version( c->root, m->machine, bundled, sizeof(bundled) );
        else dxvk_root_version( m->source, c->root, m->machine, bundled, sizeof(bundled) );
    }
    for (i = 0; i < c->count; i++)
    {
        struct ui_row *row;
        int index;

        if (!c->vkd3d && (!launcher_dxvk_version_selectable( c->releases[i].version ) ||
                          (m->combined && !launcher_dxvk_vkd3d_compatible( m->source,
                                                                            c->releases[i].version )))) continue;
        if (latest < 0 && !c->releases[i].prerelease) { latest = i; latest_row = m->count; }
        index = m->count++;
        row = m->rows + index;
        m->ids[index] = i;
        snprintf( row->label, sizeof(row->label), "%s", c->releases[i].version );
        if (!strcmp( focused, row->label )) current = index;
        if (!strcmp( m->selected.version, row->label )) have_selected = 1;
        row->download = !(root_installed && !strcmp( bundled, row->label )) &&
                        !(c->vkd3d ? vkd3d_release_installed( c->root, m->machine, row->label ) :
                          dxvk_release_installed( m->source, c->root, m->machine, row->label ));
        snprintf( row->value, sizeof(row->value), "%s", !row->download ? "Installed" :
                  i == latest ? "Latest" : c->releases[i].prerelease ? "Pre-release" : "" );
    }
    if (!have_selected && m->selected.installed &&
        (c->vkd3d || (!m->combined && (!m->selected.version[0] ||
                                      launcher_dxvk_version_selectable( m->selected.version ))) ||
         (m->combined && launcher_dxvk_vkd3d_compatible( m->source, m->selected.version ))))
    {
        int index = m->count++;
        m->ids[index] = -1;
        snprintf( m->rows[index].label, sizeof(m->rows[index].label), "%s",
                  m->selected.version[0] ? m->selected.version : "Bundled" );
        snprintf( m->rows[index].value, sizeof(m->rows[index].value), "%s",
                  !c->vkd3d && launcher_dxvk_own_build( m->selected.version ) ? "Autorun build" : "Installed" );
        if (!strcmp( focused, m->selected.version ) || !strcmp( focused, m->rows[index].label )) current = index;
    }
    if (!m->count)
    {
        m->count = 1;
        m->rows[0].disabled = 1;
        snprintf( m->rows[0].label, sizeof(m->rows[0].label), "%s",
                  c->thread ? "Loading releases..." : dxvk_result_message( c->result ) );
    }
    /* Autorun's own builds of a release, which the package brings: no server
     * lists them, they are on the card, under a version of their own beside
     * the release (LAUNCHER_DXVK_OWN_SUFFIX). */
    if (!c->vkd3d)
    {
        int own = dxvk_installed_versions( m->source, c->root, m->machine, m->own, DXVK_MAX_RELEASES );

        for (i = 0; i < own; i++)
        {
            int index, listed = 0;

            for (index = 0; index < m->count; index++)
                if (!m->rows[index].disabled && !strcmp( m->rows[index].label, m->own[i] )) listed = 1;
            if (listed || !launcher_dxvk_own_build( m->own[i] ) ||
                (m->combined && !launcher_dxvk_vkd3d_compatible( m->source, m->own[i] ))) continue;
            index = m->count++;
            m->ids[index] = -2 - i;
            snprintf( m->rows[index].label, sizeof(m->rows[index].label), "%s", m->own[i] );
            snprintf( m->rows[index].value, sizeof(m->rows[index].value), "Autorun build" );
            if (!strcmp( focused, m->own[i] )) current = index;
            /* While the release list loads, the first row says so. */
            if (current < 0 && m->rows[latest_row].disabled) current = index;
        }
    }
    *selection = current >= 0 ? current : latest_row;
    return m->count;
}

int launcher_graphics_select( struct launcher_graphics *g, const struct ui_list *anchor,
                              unsigned short machine, int vkd3d, int combined,
                              enum dxvk_source *source, char version[32] )
{
    struct ui_row sources[DXVK_SOURCE_COUNT] = {0};
    enum dxvk_source source_ids[DXVK_SOURCE_COUNT];
    struct release_menu *m;
    enum dxvk_source selected_source = DXVK_SOURCE_OFFICIAL;
    int chosen, i, count = 0, selected = 0, ok = 0;

    if (!g) return 0;
    if (!vkd3d)
    {
        for (i = 0; i < DXVK_SOURCE_COUNT; i++)
        {
            if (combined && i == DXVK_SOURCE_SAREK) continue;
            source_ids[count] = i;
            snprintf( sources[count].label, sizeof(sources[count].label), "%s", source_names[i] );
            if ((enum dxvk_source)i == *source) selected = count;
            count++;
        }
        chosen = ui_settings_dropdown( g->ui, anchor, sources, count, selected );
        if (chosen < 0) return 0;
        selected_source = source_ids[chosen];
    }
    if (!(m = calloc( 1, sizeof(*m) ))) return 0;
    m->machine = machine;
    m->source = selected_source;
    m->combined = combined && !vkd3d;
    if (!(m->catalog = open_catalog( g, vkd3d, m->source ))) { free( m ); return 0; }
    {
        /* Our build of a release the card no longer has shows as the
         * release, which the list offers to download. */
        char release[32];
        const char *current = vkd3d || selected_source == *source ? version : "";

        if (!vkd3d && dxvk_own_build_gone( m->source, g->root, machine, current, release )) current = release;
        resolve_version( g, machine, vkd3d, m->source, current, &m->selected );
    }
    chosen = ui_settings_dropdown_live( g->ui, anchor, m->rows, 0, update_menu, m );
    if (chosen >= 0)
    {
        int id = m->ids[chosen];
        const struct dxvk_release *release = id >= 0 ? m->catalog->releases + id : NULL;
        if (!m->rows[chosen].download || (release && install_release( g, vkd3d, m->source, release )))
        {
            strcpy( version, release ? release->version : id <= -2 ? m->own[-2 - id] : m->selected.version );
            if (!vkd3d) *source = m->source;
            ok = 1;
        }
    }
    free( m );
    return ok;
}

static const struct dxvk_release *find_release( struct graphics_catalog *c, const char *version, int combined )
{
    int i;

    for (i = 0; i < c->count; i++)
    {
        if (!c->vkd3d && (!launcher_dxvk_version_selectable( c->releases[i].version ) ||
                          (combined && !launcher_dxvk_vkd3d_compatible( c->source,
                                                                          c->releases[i].version )))) continue;
        if (version[0] ? !strcmp( version, c->releases[i].version ) : !c->releases[i].prerelease)
            return c->releases + i;
    }
    return NULL;
}

/* Without a network the release servers' answer never comes: what the card
 * already has goes first. Another version of the build asked for, or another
 * build (one VKD3D-Proton runs beside, for DXVK + VKD3D); the game's settings
 * keep what is used. 1 when something on the card will do. */
static int use_installed( struct launcher_graphics *g, unsigned short machine, int vkd3d, int combined,
                          enum dxvk_source *source, char version[32] )
{
    struct dxvk_version selected;
    enum dxvk_source found = *source;
    char note[128];

    if (vkd3d) vkd3d_resolve_version( g->root, machine, "", &selected );
    else dxvk_find_installed( g->root, machine, *source, combined, &found, &selected );
    if (!selected.installed) return 0;
    snprintf( note, sizeof(note), "%s %s from the card", backend_name( vkd3d, found ), selected.version );
    ui_toast( g->ui, note, 3000 );
    *source = found;
    strcpy( version, selected.version );
    return 1;
}

/* The release asked for (the newest when version is empty) from its server,
 * waiting for the list when it is still loading. 1 when installed, with its
 * version in installed. */
static int download_release( struct launcher_graphics *g, unsigned short machine, int vkd3d, int combined,
                             enum dxvk_source source, const char *version, char installed[32] )
{
    struct graphics_catalog *c;
    const struct dxvk_release *release;

    if (!(c = open_catalog( g, vkd3d, source ))) return 0;
    release = find_release( c, version, combined && !vkd3d );
    if (c->thread && (!release || !version[0]))
    {
        char title[96];
        snprintf( title, sizeof(title), "Installing %s", backend_name( vkd3d, source ) );
        ui_progress_begin( g->ui );
        while (c->thread && g->ui->running)
        {
            ui_progress_update( g->ui, title,
                                !vkd3d && source == DXVK_SOURCE_GPLASYNC ?
                                "Checking GitLab releases..." : "Checking GitHub releases...", 0, 0 );
            poll_catalog( c );
            ui_wait( g->ui );
        }
        ui_progress_end( g->ui );
        if (!g->ui->running) { SDL_AtomicSet( &c->cancel, 1 ); return 0; }
        release = find_release( c, version, combined && !vkd3d );
    }
    if (!release)
    {
        char text[384];
        const char *base = vkd3d ? (machine == 0x014c ? "vkd3d" : "vkd3d64") : launcher_dxvk_directory( machine, source );

        /* Unreachable servers are a fact of some networks: say where a release
         * copied by hand is found, so the game needs no network at all. */
        snprintf( text, sizeof(text), "%s\n\nWithout a network, copy a release to the card as "
                  "switch/wine/drive_c/%s/versions/<version> and choose it again.",
                  dxvk_result_message( c->result == DXVK_OK ? DXVK_NOT_FOUND : c->result ), base ? base : "dxvk" );
        ui_message( g->ui, backend_name( vkd3d, source ), text );
        return 0;
    }
    if (!install_release( g, vkd3d, source, release )) return 0;
    snprintf( installed, 32, "%s", release->version );
    return 1;
}

/* A game's settings name our build of a release the card does not have:
 * Sarek's 1.13.0-autorun and 1.14.1-autorun left the package. The
 * release it was built from has the same DLLs: taken when on the card, else
 * offered for download; declined or not reached, our own DXVK the package
 * brings, as the runtime takes it (dxvk_own_build_stand_in). version and
 * source are what runs; 0 leaves the choice to ensure_backend. */
static int own_build_gone( struct launcher_graphics *g, unsigned short machine, int combined,
                           enum dxvk_source *source, char version[32] )
{
    struct dxvk_version selected;
    char release[32], own[32], text[384], title[64];

    if (!dxvk_own_build_gone( *source, g->root, machine, version, release )) return 0;
    dxvk_resolve_version( *source, g->root, machine, release, &selected );
    if (selected.installed)
    {
        strcpy( version, release );
        return 1;
    }
    snprintf( title, sizeof(title), "%s %s", source_names[*source], release );
    snprintf( text, sizeof(text), "%s %s is no longer part of Autorun. The release it was built from, %s %s, "
              "has the same files.\n\nDownload %s %s now?", source_names[*source], version,
              source_names[*source], release, source_names[*source], release );
    if (ui_confirm( g->ui, title, text, "Download" ) &&
        download_release( g, machine, 0, combined, *source, release, release ))
    {
        strcpy( version, release );
        return 1;
    }
    if (!g->ui->running || *source == DXVK_SOURCE_OFFICIAL || machine != 0x8664 ||
        !dxvk_newest_own_build( DXVK_SOURCE_OFFICIAL, g->root, machine, own )) return 0;
    snprintf( text, sizeof(text), "Autorun's DXVK %s in place of %s %s", own, source_names[*source], version );
    ui_toast( g->ui, text, 3000 );
    *source = DXVK_SOURCE_OFFICIAL;
    strcpy( version, own );
    return 1;
}

static int ensure_backend( struct launcher_graphics *g, unsigned short machine, int vkd3d,
                           int combined, enum dxvk_source *source_ptr, char version[32] )
{
    struct dxvk_version selected;
    enum dxvk_source source = *source_ptr;

    if (!vkd3d && combined)
    {
        if (source == DXVK_SOURCE_SAREK) source = *source_ptr = DXVK_SOURCE_OFFICIAL;
        if (version[0] && !launcher_dxvk_vkd3d_compatible( source, version )) version[0] = 0;
    }
    if (!vkd3d && own_build_gone( g, machine, combined, source_ptr, version )) source = *source_ptr;
    if (!g->ui->running) return 0;
    resolve_version( g, machine, vkd3d, source, version, &selected );
    if (!vkd3d && combined && !launcher_dxvk_vkd3d_compatible( source, selected.version ))
        selected.installed = 0;
    if (!selected.installed && use_installed( g, machine, vkd3d, combined, source_ptr, version )) return 1;
    if (!selected.installed)
    {
        char installed[32];

        if (!download_release( g, machine, vkd3d, combined, source, version, installed )) return 0;
        resolve_version( g, machine, vkd3d, source, installed, &selected );
    }
    if (!selected.installed) return 0;
    strcpy( version, selected.version );
    return 1;
}

int launcher_graphics_ensure( struct launcher_graphics *g, unsigned short machine,
                              int combined, enum dxvk_source *source,
                              char dxvk_version[32], char vkd3d_version[32] )
{
    char dxvk[32], vkd3d[32];
    enum dxvk_source dxvk_source = *source, vkd3d_source = DXVK_SOURCE_OFFICIAL;

    if (!g) return 0;
    strcpy( dxvk, dxvk_version );
    strcpy( vkd3d, vkd3d_version );
    if (!ensure_backend( g, machine, 0, combined, &dxvk_source, dxvk ) ||
        (combined && !ensure_backend( g, machine, 1, 0, &vkd3d_source, vkd3d ))) return 0;
    *source = dxvk_source;
    strcpy( dxvk_version, dxvk );
    strcpy( vkd3d_version, vkd3d );
    return 1;
}
