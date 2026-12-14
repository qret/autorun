/* Host test of source/games/re2_config.h: Resident Evil 2's re2_config.ini
 * set to its lowest graphics settings, everything else kept. Run by
 * check_re2_config.py on the header and on mutants of it. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../source/games/re2_config.h"

static char out[RE2_CONFIG_MAX + 2048], changes[1024];

static int lower( const char *in )
{
    return re2_config_lower( in, strlen( in ), out, sizeof(out), changes, sizeof(changes) );
}

/* "<key>=<value>" as a whole line of out, line end either. */
static int has_line( const char *line )
{
    const char *at = out;
    size_t length = strlen( line );

    while ((at = strstr( at, line )))
    {
        if ((at == out || at[-1] == '\n') && (at[length] == '\r' || at[length] == '\n' || !at[length])) return 1;
        at++;
    }
    return 0;
}

static unsigned int count( const char *text, const char *what )
{
    unsigned int n = 0;
    const char *at = text;

    while ((at = strstr( at, what ))) { n++; at += strlen( what ); }
    return n;
}

static void lowest_all( void )
{
    unsigned int i;
    char line[96];

    for (i = 0; i < RE2_CONFIG_LOWEST_COUNT; i++)
    {
        snprintf( line, sizeof(line), "%s=%s", re2_config_lowest[i].key, re2_config_lowest[i].value );
        if (!has_line( line )) { fprintf( stderr, "missing %s in:\n%s\n", line, out ); assert( 0 ); }
        snprintf( line, sizeof(line), "\n%s=", re2_config_lowest[i].key );
        assert( count( out, line ) == 1 );
    }
}

int main( void )
{
    /* The PC's file after the game's first run, its
     * lines as the game wrote them, CRLF. */
    static const char pc[] =
        "[Render]\r\nAdapter=1\r\n\r\n"
        "[RenderConfig]\r\nPCDXver=DirectX12\r\nPCResolution=10\r\nPCRenderingMethod=0\r\nPCImage_Quality=5\r\nPCTextureQuality=3\r\n"
        "PCSamplerQuality=3\r\nPCMeshQuality=1\r\nPCAntiAliasing=3\r\nPCMotionBlurEnable=0\r\nPCShadowQuality=1\r\n"
        "PCShadowCacheEnable=0\r\nPCAOSetting=1\r\nPCBloomEnable=0\r\nPCLensFlareEnable=0\r\nPCVolumeLight=1\r\n"
        "PCReflection=0\r\nPCSSSS=0\r\nPCDOF=0\r\nPCLensDistortion=0\r\nPCFilmGrainNoise=0\r\nPCContactShadow=0\r\n"
        "PCParticleLight=0\r\nPCGIReflection=1\r\nPCRaytracingReflection=1\r\nPCFidelityFXResolution=1\r\n"
        "PCRaytracingAO=0\r\nHDRmode=false\r\n\r\n[Sound]\r\nVolume=10\r\n";
    /* The console's: no quality lines at all, LF. */
    static const char console[] =
        "[Render]\nAdapter=0\n[Render/Adapter]\nVendorId=4098\n[RenderConfig]\nFullScreenMode=false\n"
        "PCDXver=DirectX11\n";
    int result;

    /* Every line changed to the lowest, the rest of the file as it was. */
    result = lower( pc );
    assert( result > 0 );
    lowest_all();
    assert( has_line( "PCDXver=DirectX12" ) );
    assert( has_line( "PCResolution=10" ) );
    assert( has_line( "HDRmode=false" ) );
    assert( has_line( "Volume=10" ) );
    assert( !strncmp( out, "[Render]\r\nAdapter=1\r\n\r\n[RenderConfig]\r\nPCDXver=DirectX12\r\n", 54 ) );
    assert( count( out, "\r\n" ) == count( pc, "\r\n" ) );   /* no line added or lost */
    assert( count( out, "\r\n" ) == count( out, "\n" ) );     /* CRLF throughout */
    assert( strstr( changes, "PCImage_Quality 5->0" ) );
    assert( strstr( changes, "PCRaytracingReflection 1->0" ) );
    assert( strstr( changes, "PCBloomEnable 0->1" ) );
    assert( !strstr( changes, "PCRaytracingAO" ) );          /* 0 already */
    assert( result == 23 );   /* all but PCRaytracingAO */
    assert( strstr( changes, "PCRenderingMethod 0->1" ) );
    assert( strstr( changes, "PCLensDistortion 0->2" ) && strstr( changes, "PCAntiAliasing 3->0" ) );
    /* The ini's own order: [Sound] after [RenderConfig], nothing added after it. */
    assert( strstr( out, "[Sound]\r\nVolume=10\r\n" ) && !strcmp( strstr( out, "[Sound]" ), "[Sound]\r\nVolume=10\r\n" ) );

    /* Once lowered, the same text again: nothing to do. */
    {
        static char again[sizeof(out)];

        strcpy( again, out );
        assert( lower( again ) == 0 );
        assert( !strcmp( out, again ) );
        assert( !changes[0] );
    }

    /* Lines missing: added at the section's end, the file's line ends. */
    result = lower( console );
    assert( result == (int)RE2_CONFIG_LOWEST_COUNT );
    lowest_all();
    assert( !strncmp( out, console, strlen( console ) ) );
    assert( !strstr( out, "\r" ) );
    assert( strstr( changes, "PCTextureQuality (none)->0" ) );
    /* Done, its last line without an end of its own: left byte for byte. */
    {
        static char again[sizeof(out)];

        strcpy( again, out );
        again[strlen( again ) - 1] = 0;
        assert( lower( again ) == 0 );
        assert( !strcmp( out, again ) );
    }

    /* The section in the middle: missing lines go before the next section. */
    result = lower( "[RenderConfig]\nPCTextureQuality=2\n[Sound]\nPCImage_Quality=7\n" );
    assert( result == (int)RE2_CONFIG_LOWEST_COUNT );
    {
        char *sound = strstr( out, "[Sound]" );

        assert( sound );
        *sound = 0;
        lowest_all();
        *sound = '[';
    }
    assert( has_line( "PCImage_Quality=7" ) );   /* another section's line is not the game's setting */
    assert( strstr( out, "PCRenderingMethod=1\n[Sound]\nPCImage_Quality=7\n" ) );
    assert( !strncmp( out, "[RenderConfig]\nPCTextureQuality=0\n", 34 ) );

    /* No section, and a last line without its end. */
    result = lower( "[Render]\nAdapter=0" );
    assert( result == (int)RE2_CONFIG_LOWEST_COUNT );
    assert( !strncmp( out, "[Render]\nAdapter=0\n[RenderConfig]\n", 34 ) );
    lowest_all();

    /* No file at all: one section of its lines. */
    result = lower( "" );
    assert( result == (int)RE2_CONFIG_LOWEST_COUNT );
    assert( !strncmp( out, "[RenderConfig]\n", 15 ) );
    lowest_all();

    /* Blanks and case as a person would write them; the line's own blanks kept. */
    result = lower( "[renderconfig]\r\n  pctexturequality = 3  \r\n" );
    assert( result == (int)RE2_CONFIG_LOWEST_COUNT );
    assert( strstr( out, "  pctexturequality = 0  \r\n" ) );
    assert( !strstr( out, "PCTextureQuality=" ) );
    assert( has_line( "PCDOF=1" ) && count( out, "\r\n" ) == count( out, "\n" ) );   /* added in CRLF */

    /* A key that only starts like one is another key. */
    result = lower( "[RenderConfig]\nPCSSSSX=4\nPCDOFEnable=0\nPCShadow=4\nPCAO=3\n" );
    assert( has_line( "PCSSSSX=4" ) && has_line( "PCDOFEnable=0" ) );
    assert( has_line( "PCShadow=4" ) && has_line( "PCAO=3" ) );
    lowest_all();

    /* Too small an out: -1, not a file cut short. */
    {
        static char small[64];

        assert( re2_config_lower( pc, strlen( pc ), small, sizeof(small), changes, sizeof(changes) ) == -1 );
    }

    /* The table: the fixed set, and nothing beyond it. */
    {
        static const char want[] =
            "PCRenderingMethod=1 PCImage_Quality=0 PCTextureQuality=0 PCSamplerQuality=0 PCMeshQuality=0 "
            "PCAntiAliasing=0 PCMotionBlurEnable=1 PCShadowQuality=0 PCShadowCacheEnable=1 PCAOSetting=0 "
            "PCBloomEnable=1 PCLensFlareEnable=1 PCVolumeLight=0 PCReflection=1 PCSSSS=1 PCDOF=1 "
            "PCLensDistortion=2 PCFilmGrainNoise=1 PCContactShadow=1 PCParticleLight=1 PCGIReflection=0 "
            "PCRaytracingReflection=0 PCFidelityFXResolution=0 PCRaytracingAO=0 ";
        unsigned int i;
        char line[96];

        for (i = 0; i < RE2_CONFIG_LOWEST_COUNT; i++)
        {
            snprintf( line, sizeof(line), "%s=%s ", re2_config_lowest[i].key, re2_config_lowest[i].value );
            assert( !strncmp( want, line, strlen( line ) ) || strstr( want, line ) );
            snprintf( line, sizeof(line), " %s=%s ", re2_config_lowest[i].key, re2_config_lowest[i].value );
            assert( !strncmp( want, line + 1, strlen( line + 1 ) ) || strstr( want, line ) );
        }
        assert( RE2_CONFIG_LOWEST_COUNT == 24 );
    }
    puts( "re2_config: PC and console files lowered, the rest kept, idempotent, CRLF and LF, sections found" );
    return 0;
}
