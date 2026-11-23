/*
 * Making a forwarder: an application the console installs and lists on the home
 * menu, whose only job is to start the homebrew loader with Autorun's NRO, in
 * the address space the forwarder's own NPDM asks for: 39 bits, or 32 bits for
 * Win32 images linked for a fixed low address on an Atmosphere without the
 * low-window patch. The 32-bit spaces begin at 0x200000 rather than 0x8000000,
 * which is what lets such an image map; they cap the whole space at 4 GiB.
 *
 * The pieces are sphaira's (src/owo.cpp, ISC, TotalJustice), as is the loader
 * the program NCA carries (hbl/, nx-hbloader).
 */
#ifndef WINE_NX_FORWARDER_H
#define WINE_NX_FORWARDER_H

#include <stddef.h>

struct wine_nx_forwarder
{
    const char *nro_path;   /* sdmc:/switch/wine/wine-nx-runtime.nro */
    const char *args;       /* what follows the path, or NULL */
    const char *name;       /* what the home menu shows */
    const char *author;
    const unsigned char *icon;  /* a 256x256 JPEG */
    size_t icon_size;
    unsigned int game_id;
    /* 1 for the 32-bit address space without the alias region (NPDM type 2),
     * 0 for the 39-bit one. Not for game forwarders. */
    int address_space_32bit;
};

/* The application id a forwarder for this NRO and these arguments has: 39-bit,
 * or with the address space given. It comes from them alone, so the same
 * request always names the same entry -- and two spaces are two entries. */
unsigned long long wine_nx_forwarder_title_id( const char *nro_path, const char *args );
unsigned long long wine_nx_forwarder_title_id_space( const char *nro_path, const char *args, int address_space_32bit );
unsigned long long wine_nx_forwarder_game_title_id( unsigned int game_id );

/* The kernel resource a forwarder's NPDM asks for (forwarder.c): 48 MB for
 * Autorun, which runs every 64-bit game, 16 MB for Autorun 32-bit and a game
 * shortcut. A process started from an older Autorun has 16 MB and
 * wants it rebuilt (runtime.c, runtime_find_stale_forwarders). */
unsigned int wine_nx_forwarder_sys_resource( int address_space_32bit, unsigned int game_id );

/* Where the installer says what the console made of what it wrote. */
extern void (*wine_nx_forwarder_report)( const char *line );

/* Build the forwarder and install it. Returns 0, or the Result that failed;
 * step, when given, is left pointing at what was being done. */
unsigned int wine_nx_forwarder_install( const struct wine_nx_forwarder *request, const char **step );

/* What the NACP's VideoCapture says in every forwarder built now: 1, manual,
 * recorded only into memory the program itself hands over, which ours never
 * does. With 2 (automatic), which forwarders once had, am asks pm to move
 * 96 MB (0x6000000) of the application pool to the system for the recording
 * buffer before the application starts (switchbrew NACP; pm
 * BoostSystemMemoryResourceLimit), and the game had that much less. Manual
 * rather than 0: patches that force recording on test the field against 1
 * (dvr-patches) and would treat 0 as automatic again. */
#define WINE_NX_FORWARDER_VIDEO_CAPTURE 1

/* Whether the control NACP an installed forwarder has is one of ours, and
 * built as now: 1 it is current, 0 it is ours and built before (it wants
 * rebuilding), -1 it is not ours to touch. Ours is what nacp_build writes:
 * the id in the presence group and save owner, "autorun" as the error code
 * category. */
int wine_nx_forwarder_nacp_state( const void *nacp, size_t size, unsigned long long tid );

/* The installed control of an application, as ns has it: the NACP into nacp
 * (0x4000 bytes) and, when icon is given, a copy of its JPEG icon that the
 * caller frees. Returns 0 or the Result that failed: not installed, among
 * others. */
unsigned int wine_nx_forwarder_read_control( unsigned long long tid, void *nacp, size_t nacp_size,
                                             unsigned char **icon, size_t *icon_size );

/* Rebuild a forwarder that is installed, in place: what is new is written
 * first, the entry is switched over to it in one commit, and only then are
 * the contents it no longer uses taken away. Nothing of the entry is removed
 * before the new one is in place, so a failure leaves it as it was -- which
 * is what makes it safe for the application that is running. The program a
 * running application was started from is left on the card. Returns 0 or the
 * Result that failed; refuses a forwarder that is not installed. */
unsigned int wine_nx_forwarder_update( const struct wine_nx_forwarder *request, const char **step );

/* What the launcher carries to build one with (generated: forwarder_embed.c).
 * The host test supplies its own, so it declares them as pointers. */
#ifndef WINE_NX_FORWARDER_EMBED_EXTERN
extern const unsigned char wine_nx_hbl_main[];
extern const size_t wine_nx_hbl_main_size;
extern const unsigned char wine_nx_game_forwarder_main[];
extern const size_t wine_nx_game_forwarder_main_size;
extern const unsigned char wine_nx_hbl_npdm[];
extern const size_t wine_nx_hbl_npdm_size;
extern const unsigned char wine_nx_icon_any[];
extern const size_t wine_nx_icon_any_size;
extern const unsigned char wine_nx_icon_32bit[];
extern const size_t wine_nx_icon_32bit_size;
/* The mark the launcher shows in the corner of its own screens. */
extern const unsigned char wine_nx_logo[];
extern const size_t wine_nx_logo_size;
#endif

#endif
