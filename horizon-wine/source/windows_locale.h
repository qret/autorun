/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The Windows system locale for programs without Unicode: the language of
 * their own texts' code page. On Windows it is the one the computer was set
 * up in, so here it follows the console's language, as a Windows set to that
 * language would (runtime.c, wine_nx_windows_locale; dlls/ntdll/unix/env.c,
 * init_locale). A game's locale= setting chooses another. */
#ifndef WINE_NX_WINDOWS_LOCALE_H
#define WINE_NX_WINDOWS_LOCALE_H

#include <string.h>
#include <strings.h>

/* The console's language, as setMakeLanguage gives it (libnx's SetLanguage,
 * 0 Japanese to 17 Brazilian Portuguese), to a Windows locale name. English,
 * and a language not known here (-1 when the console did not say), is
 * American English, which is what every program got before. */
static inline const char *windows_locale_for_console_language( int language )
{
    static const char *const locales[] =
    {
        "ja-JP", "en-US", "fr-FR", "de-DE", "it-IT", "es-ES", "zh-CN", "ko-KR", "nl-NL", "pt-PT",
        "ru-RU", "zh-TW", "en-US" /* British English */, "fr-CA", "es-MX" /* Latin American Spanish */,
        "zh-CN", "zh-TW", "pt-BR",
    };

    if (language < 0 || (unsigned int)language >= sizeof(locales) / sizeof(locales[0])) return "en-US";
    return locales[language];
}

/* A locale= value Wine can be given: a name such as ru-RU, ja-JP or sr-Latn-RS,
 * letters and digits in parts of 1 to 8 joined by '-'. "auto" (the console's
 * language) is not one. */
static inline int windows_locale_name_valid( const char *name )
{
    size_t length = name ? strlen( name ) : 0, part = 0, i;

    if (!length || length >= 24) return 0;
    for (i = 0; i < length; i++)
    {
        char c = name[i];

        if (c == '-')
        {
            if (!part) return 0;
            part = 0;
        }
        else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
        {
            if (++part > 8) return 0;
        }
        else return 0;
    }
    return part && strcasecmp( name, "auto" );
}

#endif
