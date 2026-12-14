#ifndef AUTORUN_RE2_CONFIG_H
#define AUTORUN_RE2_CONFIG_H

/* Resident Evil 2 (2019), RE Engine, its newest build on Direct3D 12: the
 * console runs it with Direct3D DXVK + VKD3D, and there it ran out of memory
 * in its first scene, 2.9 GB taken, 1.3 GB of it Vulkan's
 * vkd3d-proton keeps little beside what the game asks for on a
 * GPU whose memory is the system's: what the game asks for is set
 * by its graphics settings, which it keeps in re2_config.ini beside its
 * program, [RenderConfig], one PC<name>=<index> line each, and reads as it
 * starts (a PC: lines written with other values were
 * kept and taken). Its lowest settings took 300 MB less of the GPU's memory
 * and 480 MB less of the process's on that PC.
 *
 * What an index means is the game's menu's: it was read there
 * with every line at 0 and with the game's own
 * re2_config_default.ini, a lowest preset. 0 is the lowest or off for the
 * qualities below; for most effects 0 is on and 1 off; lens distortion is off
 * at 2, particle lighting Low at 1, the rendering method Interlaced at 1.
 * Bloom, lens flare, motion blur, depth of field, lens distortion and film
 * grain are off by that preset, not yet read in the menu. With them all the
 * game's own count of graphics memory was 1.65 GB, 1.79 GB with every line at
 * 0; the PC's GPU took 2008 MB in the game against 2443 MB at its defaults.
 * The API, resolution, frame rate, window and HDR are left as they are. */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define RE2_CONFIG_FILE    "re2_config.ini"
#define RE2_CONFIG_SECTION "RenderConfig"
#define RE2_CONFIG_MAX     65536

struct re2_config_line
{
    const char *key;
    const char *value;
};

static const struct re2_config_line re2_config_lowest[] =
{
    /* the lowest or off at 0 */
    { "PCImage_Quality", "0" },          /* 50 % of the screen */
    { "PCTextureQuality", "0" },         /* Low (0 GB) */
    { "PCSamplerQuality", "0" },         /* Low (bilinear) */
    { "PCMeshQuality", "0" },            /* Low */
    { "PCAntiAliasing", "0" },           /* Off */
    { "PCShadowQuality", "0" },          /* Min */
    { "PCAOSetting", "0" },              /* Off */
    { "PCVolumeLight", "0" },            /* Off */
    { "PCGIReflection", "0" },           /* GI and reflection Low */
    { "PCRaytracingReflection", "0" },   /* ray tracing Off */
    { "PCRaytracingAO", "0" },           /* light reflection Low */
    { "PCFidelityFXResolution", "0" },   /* Off */
    /* on at 0, off at 1 */
    { "PCShadowCacheEnable", "1" },
    { "PCContactShadow", "1" },
    { "PCReflection", "1" },             /* screen-space reflections */
    { "PCSSSS", "1" },                   /* subsurface scattering */
    { "PCBloomEnable", "1" },
    { "PCLensFlareEnable", "1" },
    { "PCMotionBlurEnable", "1" },
    { "PCDOF", "1" },
    { "PCFilmGrainNoise", "1" },
    /* others */
    { "PCLensDistortion", "2" },         /* Off; 0 is on with chromatic aberration */
    { "PCParticleLight", "1" },          /* Low; 0 is High */
    { "PCRenderingMethod", "1" },        /* Interlaced; 0 is Normal */
};

#define RE2_CONFIG_LOWEST_COUNT (sizeof(re2_config_lowest) / sizeof(re2_config_lowest[0]))

/* <start, start + length> without blanks at either end. */
static inline void re2_config_trim( const char **start, size_t *length )
{
    while (*length && (**start == ' ' || **start == '\t')) { (*start)++; (*length)--; }
    while (*length && ((*start)[*length - 1] == ' ' || (*start)[*length - 1] == '\t')) (*length)--;
}

static inline int re2_config_put( char *out, size_t size, size_t *used, const char *text, size_t length )
{
    if (length >= size - *used) return 0;
    memcpy( out + *used, text, length );
    *used += length;
    out[*used] = 0;
    return 1;
}

/* "<key>=<value><eol>" for each line not seen in the section. */
static inline int re2_config_put_missing( char *out, size_t size, size_t *used, const unsigned char *seen,
                                          const char *eol, unsigned int *added, char *changes, size_t changes_size )
{
    unsigned int i;

    for (i = 0; i < RE2_CONFIG_LOWEST_COUNT; i++)
    {
        size_t length;

        if (seen[i]) continue;
        if (!re2_config_put( out, size, used, re2_config_lowest[i].key, strlen( re2_config_lowest[i].key ) ) ||
            !re2_config_put( out, size, used, "=", 1 ) ||
            !re2_config_put( out, size, used, re2_config_lowest[i].value, strlen( re2_config_lowest[i].value ) ) ||
            !re2_config_put( out, size, used, eol, strlen( eol ) )) return 0;
        (*added)++;
        length = strlen( changes );
        snprintf( changes + length, changes_size - length, "%s%s (none)->%s", length ? ", " : "",
                  re2_config_lowest[i].key, re2_config_lowest[i].value );
    }
    return 1;
}

/* The game's re2_config.ini, in, with every line of re2_config_lowest in its
 * [RenderConfig] at the value there: a line with another value gets it, a
 * line missing is added at the section's end, a file with no such section
 * gets one at its end. Everything else -- other sections and lines, their
 * order, the file's line ends -- is kept. changes gets "<key> <old>-><new>"
 * for each line changed or added. Returns the count changed and added, 0 when
 * the file has them all already (out is then the same text), -1 when out is
 * too small. */
static inline int re2_config_lower( const char *in, size_t in_size, char *out, size_t size,
                                    char *changes, size_t changes_size )
{
    unsigned char seen[RE2_CONFIG_LOWEST_COUNT] = {0};
    const char *eol = memchr( in, '\r', in_size ) ? "\r\n" : "\n";
    unsigned int changed = 0, added = 0, i;
    int in_section = 0, had_section = 0;
    size_t used = 0, at = 0;

    if (!size) return -1;
    out[0] = 0;
    if (changes_size) changes[0] = 0;
    while (at < in_size)
    {
        const char *line = in + at, *newline = memchr( line, '\n', in_size - at ), *text = line, *equals;
        size_t length = newline ? (size_t)(newline - line) + 1 : in_size - at, body = length, trimmed;

        at += length;
        while (body && (line[body - 1] == '\n' || line[body - 1] == '\r')) body--;
        trimmed = body;
        re2_config_trim( &text, &trimmed );
        if (trimmed && text[0] == '[')
        {
            /* The section ends: what it lacks goes before the next one. */
            if (in_section &&
                !re2_config_put_missing( out, size, &used, seen, eol, &added, changes, changes_size )) return -1;
            in_section = trimmed >= sizeof(RE2_CONFIG_SECTION) + 1 && text[trimmed - 1] == ']' &&
                         trimmed - 2 == sizeof(RE2_CONFIG_SECTION) - 1 &&
                         !strncasecmp( text + 1, RE2_CONFIG_SECTION, sizeof(RE2_CONFIG_SECTION) - 1 );
            if (in_section) had_section = 1;
        }
        else if (in_section && (equals = memchr( text, '=', trimmed )))
        {
            const char *key = text, *value = equals + 1;
            size_t key_length = equals - text, value_length = trimmed - (key_length + 1);

            re2_config_trim( &key, &key_length );
            re2_config_trim( &value, &value_length );
            for (i = 0; i < RE2_CONFIG_LOWEST_COUNT; i++)
            {
                const struct re2_config_line *want = re2_config_lowest + i;
                size_t end;

                if (strlen( want->key ) != key_length || strncasecmp( key, want->key, key_length )) continue;
                seen[i] = 1;
                if (strlen( want->value ) == value_length && !strncmp( value, want->value, value_length )) break;
                /* The line again with the value wanted, its line end kept. */
                if (!re2_config_put( out, size, &used, line, value - line ) ||
                    !re2_config_put( out, size, &used, want->value, strlen( want->value ) ) ||
                    !re2_config_put( out, size, &used, value + value_length,
                                     length - (size_t)(value + value_length - line) )) return -1;
                changed++;
                end = strlen( changes );
                snprintf( changes + end, changes_size - end, "%s%s %.*s->%s", end ? ", " : "", want->key,
                          (int)value_length, value, want->value );
                line = NULL;
                break;
            }
            if (!line) continue;
        }
        if (!re2_config_put( out, size, &used, line, length )) return -1;
    }
    for (i = 0; i < RE2_CONFIG_LOWEST_COUNT && seen[i]; i++) {}
    if ((!had_section || in_section) && i < RE2_CONFIG_LOWEST_COUNT)
    {
        /* The last line may have no end of its own. */
        if (used && out[used - 1] != '\n' && !re2_config_put( out, size, &used, eol, strlen( eol ) )) return -1;
        if (!had_section &&
            (!re2_config_put( out, size, &used, "[" RE2_CONFIG_SECTION "]", sizeof(RE2_CONFIG_SECTION) + 1 ) ||
             !re2_config_put( out, size, &used, eol, strlen( eol ) ))) return -1;
        if (!re2_config_put_missing( out, size, &used, seen, eol, &added, changes, changes_size )) return -1;
    }
    return (int)(changed + added);
}

#endif
