#ifndef WINE_NX_DXVK_RELEASES_H
#define WINE_NX_DXVK_RELEASES_H

#include <stddef.h>

#define DXVK_MAX_RELEASES 128

enum dxvk_source
{
    DXVK_SOURCE_OFFICIAL,
    DXVK_SOURCE_SAREK,
    DXVK_SOURCE_GPLASYNC,
    DXVK_SOURCE_COUNT
};

struct dxvk_release
{
    char version[32];
    char url[768];
    char digest[65];
    unsigned long long size;
    int prerelease;
};

struct dxvk_version
{
    char version[32];
    int installed, bundled;
};

enum dxvk_result
{
    DXVK_OK,
    DXVK_NETWORK_ERROR,
    DXVK_NOT_FOUND,
    DXVK_INVALID_RESPONSE,
    DXVK_INVALID_ARCHIVE,
    DXVK_HASH_MISMATCH,
    DXVK_IO_ERROR,
    DXVK_CANCELLED
};

enum dxvk_progress_stage
{
    DXVK_PROGRESS_DOWNLOAD,
    DXVK_PROGRESS_VERIFY,
    DXVK_PROGRESS_INSTALL
};

typedef int (*dxvk_progress_callback)( void *opaque, enum dxvk_progress_stage stage,
                                        unsigned long long current, unsigned long long total );

enum dxvk_result dxvk_release_catalog( enum dxvk_source source, const char *runtime_dir, struct dxvk_release *releases,
                                       int max_releases, int *count, int cache_only,
                                       dxvk_progress_callback progress, void *opaque );
enum dxvk_result dxvk_install_release( enum dxvk_source source, const char *runtime_dir, const struct dxvk_release *release,
                                       dxvk_progress_callback progress, void *opaque );
int dxvk_release_installed( enum dxvk_source source, const char *runtime_dir, unsigned short machine, const char *version );
int dxvk_root_version( enum dxvk_source source, const char *runtime_dir, unsigned short machine, char *version, size_t size );
void dxvk_resolve_version( enum dxvk_source source, const char *runtime_dir, unsigned short machine, const char *requested,
                           struct dxvk_version *selected );
/* The versions installed under versions/ of the build, newest first: the
 * downloaded releases and those copied to the card, Autorun's own builds of a
 * release (LAUNCHER_DXVK_OWN_SUFFIX) among them. The count. */
int dxvk_installed_versions( enum dxvk_source source, const char *runtime_dir, unsigned short machine,
                             char (*versions)[32], int max_versions );
/* A DXVK already on the card, for a console that cannot reach the release
 * servers: the newest of the preferred build, else of another; with
 * vkd3d_compatible, only one VKD3D-Proton can run beside. 1 when found. */
int dxvk_find_installed( const char *runtime_dir, unsigned short machine, enum dxvk_source preferred,
                         int vkd3d_compatible, enum dxvk_source *source, struct dxvk_version *selected );
/* The newest of Autorun's own builds (LAUNCHER_DXVK_OWN_SUFFIX) of a build on
 * the card, which no release server lists. 1 when there is one. */
int dxvk_newest_own_build( enum dxvk_source source, const char *runtime_dir, unsigned short machine,
                           char version[32] );
/* The folders of our builds the package no longer brings
 * (launcher_dxvk_retired: 3.1.1-carafe-autorun), for either machine,
 * removed from the card: the unpacked package never takes them away, and
 * another build of ours does not run in their place. removed gets the
 * folders, those not removed whole said so. The count removed, -1 when
 * there were some and none could be. */
int dxvk_remove_retired( const char *runtime_dir, char *removed, size_t size );
/* A game's settings name one of our builds the card does not have: the
 * package once brought Sarek's 1.13.0-autorun and 1.14.1-autorun, and
 * the games that chose one keep its name. release gets the release it was
 * built from, the same DLLs, which the launcher downloads. 1 when so. */
int dxvk_own_build_gone( enum dxvk_source source, const char *runtime_dir, unsigned short machine,
                         const char *version, char release[32] );
enum dxvk_stand_in
{
    DXVK_STAND_IN_NONE,     /* not one of our builds, or on the card */
    DXVK_STAND_IN_RELEASE,  /* the release it was built from, downloaded */
    DXVK_STAND_IN_AUTORUN,  /* our Official build, for a Sarek or GPLAsync one */
    DXVK_STAND_IN_MISSING   /* none of them: Wine's Direct3D */
};
/* What runs in place of such a build, in this order: the release, when
 * downloaded; for a build other than Official, our Official build the
 * package brings (the newest on the card); else nothing. source and version
 * are changed to what stands in. */
enum dxvk_stand_in dxvk_own_build_stand_in( enum dxvk_source *source, const char *runtime_dir,
                                            unsigned short machine, char version[32] );
const char *dxvk_result_message( enum dxvk_result result );

enum dxvk_result vkd3d_release_catalog( const char *runtime_dir, struct dxvk_release *releases,
                                       int max_releases, int *count, int cache_only,
                                       dxvk_progress_callback progress, void *opaque );
enum dxvk_result vkd3d_install_release( const char *runtime_dir, const struct dxvk_release *release,
                                       dxvk_progress_callback progress, void *opaque );
int vkd3d_release_installed( const char *runtime_dir, unsigned short machine, const char *version );
int vkd3d_root_version( const char *runtime_dir, unsigned short machine, char *version, size_t size );
void vkd3d_resolve_version( const char *runtime_dir, unsigned short machine, const char *requested,
                            struct dxvk_version *selected );

#endif
