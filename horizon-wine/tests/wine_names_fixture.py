"""Wine's name rules from dlls/ntdll/unix/file.c for host fixtures of the Horizon
server's directory listing: match_filename, the short (8.3) names, and the
listing's own horizon_directory_name_matches; with a WCHAR of 16 bits, case
mapping by the C library (a UTF-8 locale) and RtlUTF8ToUnicodeN as the unix
ntdll has it (NULL: the size alone). The fixture must call
setlocale( LC_ALL, "C.UTF-8" ) before it compares names out of ASCII."""
import re


def function(source, head):
    start = source.index(head)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


PRELUDE = r'''
#include <locale.h>
#include <wctype.h>
#ifndef WINE_NAMES_TYPES
#define WINE_NAMES_TYPES
typedef unsigned short WCHAR;
typedef WCHAR *LPWSTR;
typedef const WCHAR *LPCWSTR;
typedef unsigned int DWORD;
typedef unsigned int ULONG;
typedef int BOOL;
typedef unsigned char BOOLEAN;
#endif
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
typedef struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } WINE_NAMES_STRING;
#define UNICODE_STRING WINE_NAMES_STRING
static WCHAR names_towupper( WCHAR c ) { return (WCHAR)towupper( c ); }
static WCHAR names_towlower( WCHAR c ) { return (WCHAR)towlower( c ); }
static const WCHAR *names_wcschr( const WCHAR *s, WCHAR c )
{
    for (; *s; s++) if (*s == c) return s;
    return NULL;
}
static WCHAR *names_wcsupr( WCHAR *s ) { WCHAR *r = s; for (; *s; s++) *s = names_towupper( *s ); return r; }
#define towupper(c) names_towupper(c)
#define towlower(c) names_towlower(c)
#define wcschr(s, c) names_wcschr(s, c)
#define wcsupr(s) names_wcsupr(s)

/* As the unix ntdll's: UTF-8 to UTF-16, dst NULL for the size in bytes. */
static unsigned int RtlUTF8ToUnicodeN( WCHAR *dst, DWORD dstlen, DWORD *reslen, const char *src, DWORD srclen )
{
    const unsigned char *s = (const unsigned char *)src, *end = s + srclen;
    DWORD n = 0;

    while (s < end)
    {
        unsigned int c = *s++, more = 0;
        if (c >= 0xf0) { c &= 0x07; more = 3; }
        else if (c >= 0xe0) { c &= 0x0f; more = 2; }
        else if (c >= 0xc0) { c &= 0x1f; more = 1; }
        while (more-- && s < end) c = (c << 6) | (*s++ & 0x3f);
        if (c >= 0x10000)
        {
            if (dst && (n + 2) * 2 <= dstlen) { dst[n] = 0xd800 | ((c - 0x10000) >> 10); dst[n + 1] = 0xdc00 | (c & 0x3ff); }
            n += 2;
        }
        else
        {
            if (dst && (n + 1) * 2 <= dstlen) dst[n] = c;
            n++;
        }
    }
    *reslen = n * 2;
    return 0;
}
'''


def wine_names(file_c):
    """The C text of Wine's name rules and the listing's matcher, from file_c."""
    defines = '\n'.join(re.findall(r'^#define (?:INVALID_NT_CHARS|INVALID_DOS_CHARS) .*$', file_c, re.M))
    parts = [PRELUDE, defines, 'static const BOOL is_case_sensitive = FALSE;']
    for head in ('static inline BOOL is_invalid_dos_char(', 'static BOOL is_wildcard(',
                 'static ULONG hash_short_file_name(', 'static BOOLEAN match_filename_part(',
                 'static BOOLEAN match_filename(', 'static BOOLEAN is_legal_8dot3_name('):
        parts.append(function(file_c, head))
    start = file_c.index('int wine_nx_dir_names_wine = 1;')
    parts.append(file_c[start:file_c.index('static char *horizon_dir_entry_unix_name(', start)])
    return '\n'.join(parts)
