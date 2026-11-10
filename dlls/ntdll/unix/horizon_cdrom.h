/*
 * The disc drive: a folder on the card that programs see as a CD-ROM.
 *
 * A game that checks for its disc asks each drive letter for its type and
 * reads its files from the one that is DRIVE_CDROM: Command & Conquer:
 * Generals Zero Hour (GetDriveType, then Music.big and genseczh.big there).
 * The player copies their own disc into sdmc:/switch/wine/drive_d, and that
 * folder is D:, a CD-ROM drive, read only, as CDFS lets nothing write. Its
 * label and serial number come from .windows-label and .windows-serial in its
 * root, the files Wine's mount manager reads for a drive. Without the folder,
 * nothing changes.
 *
 * Nothing here needs libnx or Wine's headers, so the host tests run it.
 */

#ifndef __WINE_HORIZON_CDROM_H
#define __WINE_HORIZON_CDROM_H

#include <stddef.h>

#define HORIZON_CDROM_LETTER 'D'

/* An ISO 9660 volume identifier: 32 characters. */
#define HORIZON_CDROM_LABEL_CHARS 32
/* In UTF-8, with its terminating zero. */
#define HORIZON_CDROM_LABEL_SIZE (HORIZON_CDROM_LABEL_CHARS * 4 + 1)

#define HORIZON_CDROM_STATUS_ACCESS_DENIED 0xc0000022u

/* Whether path is root or under it. The card does not tell case apart, and a
 * name may carry a doubled slash ("Zero Hour//._MSS"), so neither counts. */
static inline int horizon_cdrom_path_on( const char *root, const char *path )
{
    size_t i = 0, j = 0;

    if (!root || !path) return 0;
    while (root[i])
    {
        char a = root[i], b = path[j];

        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
        i++;
        j++;
        if (a == '/') while (path[j] == '/') j++;
    }
    return !path[j] || path[j] == '/';
}

/* The label from .windows-label's bytes: its first line, without a UTF-8
 * byte order mark (Notepad writes one) or trailing blanks, at most 32
 * characters, control characters cut. Wine's mount manager strips trailing
 * blanks and line ends the same way. Returns its length in bytes. */
static inline size_t horizon_cdrom_parse_label( const char *data, size_t size, char *label, size_t label_size )
{
    size_t i = 0, len = 0, chars = 0;

    if (!label_size) return 0;
    if (size >= 3 && (unsigned char)data[0] == 0xef && (unsigned char)data[1] == 0xbb &&
        (unsigned char)data[2] == 0xbf)
        i = 3;
    for (; i < size; i++)
    {
        unsigned char c = (unsigned char)data[i];

        if (c == '\r' || c == '\n' || !c) break;
        if (c < 0x20 || c == 0x7f) continue;
        /* A character starts at any byte but a continuation byte. */
        if ((c & 0xc0) != 0x80 && chars++ == HORIZON_CDROM_LABEL_CHARS) break;
        if (len + 1 >= label_size) break;
        label[len++] = (char)c;
    }
    /* Drop a character the size cut in the middle. */
    if (len && ((unsigned char)label[len - 1] & 0x80))
    {
        size_t start = len - 1, need;
        unsigned char lead;

        while (start && ((unsigned char)label[start] & 0xc0) == 0x80) start--;
        lead = (unsigned char)label[start];
        need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        if (len - start < need) len = start;
    }
    while (len && label[len - 1] == ' ') len--;
    label[len] = 0;
    return len;
}

/* The serial number from .windows-serial's bytes: hexadecimal, as Wine reads
 * it, and also as Windows shows it ("vol D:" says 1A2B-3C4D). 0 when the file
 * gives none. */
static inline unsigned int horizon_cdrom_parse_serial( const char *data, size_t size )
{
    unsigned int serial = 0;
    size_t i = 0, digits = 0;

    if (size >= 3 && (unsigned char)data[0] == 0xef && (unsigned char)data[1] == 0xbb &&
        (unsigned char)data[2] == 0xbf)
        i = 3;
    while (i < size && (data[i] == ' ' || data[i] == '\t')) i++;
    if (i + 1 < size && data[i] == '0' && (data[i + 1] == 'x' || data[i + 1] == 'X')) i += 2;
    for (; i < size && digits < 8; i++)
    {
        char c = data[i];
        unsigned int v;

        if (c == '-' && digits == 4) continue;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else break;
        serial = serial << 4 | v;
        digits++;
    }
    return serial;
}

/* What CDFS answers an open on a disc with (Windows-driver-samples,
 * filesys/cdfs: CdCommonCreate and CdIllegalFcbAccess): no access that
 * writes, deletes or changes the security, no extended attributes, and of
 * the dispositions only FILE_OPEN and FILE_OPEN_IF -- except that a file not
 * on the disc stays "not found" for FILE_OPEN and FILE_OVERWRITE. Delete on
 * close needs DELETE, so it is refused too. 0 lets the open go on. */
static inline unsigned int horizon_cdrom_open_status( unsigned int access, unsigned int disposition,
                                                      unsigned int options, unsigned int ea_length,
                                                      int exists )
{
    const unsigned int writes = 0x00000002u   /* FILE_WRITE_DATA, FILE_ADD_FILE */
                              | 0x00000004u   /* FILE_APPEND_DATA, FILE_ADD_SUBDIRECTORY */
                              | 0x00000010u   /* FILE_WRITE_EA */
                              | 0x00000040u   /* FILE_DELETE_CHILD */
                              | 0x00000100u   /* FILE_WRITE_ATTRIBUTES */
                              | 0x00010000u   /* DELETE */
                              | 0x00040000u   /* WRITE_DAC */
                              | 0x40000000u   /* GENERIC_WRITE */
                              | 0x10000000u;  /* GENERIC_ALL */
    const unsigned int file_open = 1, file_overwrite = 4, file_open_if = 3;

    if (!exists && (disposition == file_open || disposition == file_overwrite)) return 0;
    if (disposition != file_open && disposition != file_open_if) return HORIZON_CDROM_STATUS_ACCESS_DENIED;
    if (!exists) return HORIZON_CDROM_STATUS_ACCESS_DENIED;
    if ((access & writes) || ea_length || (options & 0x00001000u /* FILE_DELETE_ON_CLOSE */))
        return HORIZON_CDROM_STATUS_ACCESS_DENIED;
    return 0;
}

#endif /* __WINE_HORIZON_CDROM_H */
