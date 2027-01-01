/* chd2iso IN.chd OUT.iso: the data of a CHD disc image as 2048-byte sectors (what scripts/disc.py and the game read).
 *
 * DVD images (chdman createdvd, or createraw with 2048-byte units) hold those sectors as they are. CD images (chdman
 * createcd) hold 2448-byte frames (a 2352-byte sector and its subcode); the first track's user data is taken from them.
 * libchdr checks each block's CRC as it reads. The last line printed on failure is the reason, for the setup scripts. */
#include <libchdr/chd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

enum { kSector = 2048, kFrame = 2448 };

static int fail(const char *what, const char *why)
{
    fprintf(stderr, "chd2iso: %s%s%s\n", what, why ? ": " : "", why ? why : "");
    return 1;
}

/* The first track: where its user data starts in a frame, and its frames. 0, or a reason. */
static const char *firstTrack(chd_file *chd, uint32_t *offset, uint64_t *first, uint64_t *count)
{
    char text[256] = "", type[32] = "", sub[32] = "", pgtype[32] = "", pgsub[32] = "";
    uint32_t got = 0;
    int track = 0, frames = 0, pregap = 0, postgap = 0;
    if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, 0, text, sizeof text - 1, &got, NULL, NULL) == CHDERR_NONE)
    {
        if (sscanf(text, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &track, type,
                   sub, &frames, &pregap, pgtype, pgsub, &postgap) < 4)
            return "its track list can't be read";
    }
    else if (chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, 0, text, sizeof text - 1, &got, NULL, NULL) == CHDERR_NONE)
    {
        if (sscanf(text, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d", &track, type, sub, &frames) < 4)
            return "its track list can't be read";
    }
    else
        return "it has no track list: not a disc image";
    if (!strcmp(type, "MODE1") || !strcmp(type, "MODE2_FORM1"))
        *offset = 0;
    else if (!strcmp(type, "MODE1_RAW"))
        *offset = 16;
    else if (!strcmp(type, "MODE2_RAW"))
        *offset = 24;
    else
        return "its first track is not a data track";
    /* A pregap is in the file, and counted in FRAMES, only when its type starts with V. */
    *first = pgtype[0] == 'V' && pregap > 0 ? (uint64_t)pregap : 0;
    if (frames <= 0 || (uint64_t)frames <= *first)
        return "its first track is empty";
    *count = (uint64_t)frames - *first;
    return NULL;
}

static int convert(FILE *in, FILE *out)
{
    chd_file *chd = NULL;
    chd_error err = chd_open_file(in, CHD_OPEN_READ, NULL, &chd);
    if (err == CHDERR_REQUIRES_PARENT)
        return fail("this .chd only holds the differences from another .chd", "make a complete one");
    if (err != CHDERR_NONE)
        return fail("not a .chd disc image this can read", chd_error_string(err));

    const chd_header *h = chd_get_header(chd);
    const char *why = NULL;
    uint32_t unit = h->unitbytes, offset = 0;
    uint64_t first = 0, count = 0;
    if (unit == kFrame || (unit != kSector && h->hunkbytes % kFrame == 0))
    {
        unit = kFrame;
        why = firstTrack(chd, &offset, &first, &count);
    }
    else if (unit == kSector || (h->version < 5 && h->hunkbytes % kSector == 0))
    {
        unit = kSector;
        count = h->logicalbytes / kSector;
    }
    else
        why = "it is not a CD or DVD image";
    if (!why && (h->hunkbytes < unit || h->hunkbytes % unit || !count || (first + count) * unit > h->logicalbytes))
        why = "its sizes do not add up";
    if (why)
    {
        chd_close(chd);
        return fail("this .chd can't be used", why);
    }

    const uint32_t perHunk = h->hunkbytes / unit;
    uint8_t *hunk = malloc(h->hunkbytes), *data = malloc((size_t)perHunk * kSector);
    int status = hunk && data ? 0 : fail("out of memory", NULL), shown = -1;
    for (uint64_t n = first; !status && n < first + count;)
    {
        const uint32_t at = (uint32_t)(n % perHunk);
        uint32_t take = perHunk - at;
        if (take > first + count - n)
            take = (uint32_t)(first + count - n);
        if ((err = chd_read(chd, (uint32_t)(n / perHunk), hunk)) != CHDERR_NONE)
        {
            status = fail("the .chd is damaged", chd_error_string(err));
            break;
        }
        for (uint32_t i = 0; i < take; ++i)
            memcpy(data + (size_t)i * kSector, hunk + (size_t)(at + i) * unit + offset, kSector);
        if (fwrite(data, kSector, take, out) != take)
        {
            status = fail("the disc image can't be written", "is the disk full?");
            break;
        }
        n += take;
        const int percent = (int)((n - first) * 100 / count);
        if (percent / 10 != shown)
        {
            shown = percent / 10;
            printf("chd2iso: %d%%\n", percent);
            fflush(stdout);
        }
    }
    free(hunk);
    free(data);
    chd_close(chd);
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return fail("usage: chd2iso IN.chd OUT.iso", NULL);
#ifdef _WIN32
    /* main's argv is in the PC's own code page, which loses other letters in a path. */
    int wargc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc != 3)
        return fail("the command line can't be read", NULL);
    FILE *in = _wfopen(wargv[1], L"rb"), *out = in ? _wfopen(wargv[2], L"wb") : NULL;
#else
    FILE *in = fopen(argv[1], "rb"), *out = in ? fopen(argv[2], "wb") : NULL;
#endif
    (void)argv;
    if (!in)
        return fail("the .chd can't be opened", NULL);
    if (!out)
        return fail("the disc image can't be written", NULL);
    int status = convert(in, out);
    if (fclose(out) != 0 && !status)
        status = fail("the disc image can't be written", "is the disk full?");
    return status;
}
