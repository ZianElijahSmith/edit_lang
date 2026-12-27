/* Which kind of file is this? For file_type and find_files (forensics.c).
 *
 * A file's name can say anything: holiday.jpg can be a program. But nearly every format starts with fixed bytes, its signature
 * (also "magic number"). That's what is looked at here; the name never is.
 *
 * Two questions, two functions:
 *   file_type_of      these bytes are a whole file: what kind?
 *   embedded_file_at  somewhere inside other bytes: does a file start here, and where does it end? That's how deleted files are
 *                     found on a disk. Deleting mostly takes away only the name; the bytes stay until something is written there.
 *
 * To add a format: put its signature in SIGNATURES. If it should be found inside a disk too, add a function that finds its end to
 * EMBEDDED. Bytes from a disk can be broken, or made to fool you, so such a function checks every length before it uses it.
 *
 * This file, file_types.c, is used by forensics.c. What they use is declared in file_types.h. */
#include "file_types.h"

#include <string.h>

/* ---------- Reading numbers, never past the end ---------- */

/* An address never says how much is behind it. So the two always go together, and every function here can check. It's passed as it is,
 * without a pointer: it's 16 bytes, which fit in two registers, and what a function does to its copy changes nothing for the caller. */
typedef struct { const uint8_t *bytes; size_t length; } Bytes;

/* size bytes at "at" as a number; 0 where the data has ended.
 *
 *   uint64_t at        a place that often comes from the file itself, where it has up to 8 bytes. It may be far past the end. The check
 *                      subtracts (length - at) instead of adding (at + size), because a sum near the biggest number goes around, and
 *                      would look small
 *   uint64_t answer    wide enough for every size. Most fields have 2 or 4 bytes, so the callers can add a few and it still fits */
static uint64_t number(Bytes in, uint64_t at, int size, bool big) {
    if (at > in.length || in.length - at < (size_t)size) return 0;
    uint64_t value = 0;
    for (int i = 0; i < size; i++) value |= (uint64_t)in.bytes[at + (size_t)i] << (big ? size - 1 - i : i) * 8;
    return value;
}

/* Two short names for reading numbers: with the lowest byte first (most formats of PCs), or the highest (png, jpeg and most of the network). */
static uint64_t little(Bytes in, uint64_t at, int size) { return number(in, at, size, false); }
static uint64_t big(Bytes in, uint64_t at, int size)    { return number(in, at, size, true); }

/* Are these bytes at this place? */
static bool is_at(Bytes in, uint64_t at, const char *wanted, size_t size) {
    return at <= in.length && in.length - at >= size && memcmp(in.bytes + at, wanted, size) == 0;
}

/* The next place with these bytes, from "at" on; in.length if there's none */
static size_t find(Bytes in, size_t at, const char *wanted, size_t size) {
    const uint8_t *found = at < in.length ? memmem(in.bytes + at, in.length - at, wanted, size) : NULL;
    return found ? (size_t)(found - in.bytes) : in.length;
}

/* ---------- file_type: signatures ---------- */

/* "bytes" is a const char *, because that's what a text in quotes is. But it's no text: it can have a 0 in it, like "II*\0", and strlen
 * would stop there. So "size" is written down as well; sizeof counts the zeros in the quotes too, and also one that C adds at
 * the end: that's the "- 1". */
typedef struct { const char *type; size_t at; const char *bytes; size_t size; } Signature;
#define SIGNATURE(type, at, bytes) { type, at, bytes, sizeof(bytes) - 1 }

/* From top to bottom, and the first that fits is the answer: so the long ones go before short ones that start the same. */
static const Signature SIGNATURES[] = {
    /* pictures */
    SIGNATURE("png",    0, "\x89PNG\r\n\x1a\n"),   SIGNATURE("jpeg",   0, "\xff\xd8\xff"),
    SIGNATURE("gif",    0, "GIF87a"),              SIGNATURE("gif",    0, "GIF89a"),
    SIGNATURE("tiff",   0, "II*\0"),               SIGNATURE("tiff",   0, "MM\0*"),
    SIGNATURE("psd",    0, "8BPS"),                SIGNATURE("xcf",    0, "gimp xcf"),
    SIGNATURE("ico",    0, "\0\0\x01\0"),
    /* sound and film */
    SIGNATURE("mp3",    0, "ID3"),                 SIGNATURE("flac",   0, "fLaC"),
    SIGNATURE("ogg",    0, "OggS"),                SIGNATURE("matroska", 0, "\x1a\x45\xdf\xa3"),
    /* documents */
    SIGNATURE("pdf",    0, "%PDF-"),               SIGNATURE("postscript", 0, "%!PS"),
    SIGNATURE("rtf",    0, "{\\rtf"),              SIGNATURE("old_office", 0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"),
    /* packed files */
    SIGNATURE("zip",    0, "PK\x03\x04"),          SIGNATURE("zip",    0, "PK\x05\x06"),
    SIGNATURE("gzip",   0, "\x1f\x8b\x08"),        SIGNATURE("bzip2",  0, "BZh"),
    SIGNATURE("xz",     0, "\xfd" "7zXZ\0"),       SIGNATURE("zstd",   0, "\x28\xb5\x2f\xfd"),
    SIGNATURE("7z",     0, "7z\xbc\xaf\x27\x1c"),  SIGNATURE("rar",    0, "Rar!\x1a\x07"),
    SIGNATURE("cab",    0, "MSCF\0\0\0\0"),        SIGNATURE("tar",  257, "ustar"),
    /* programs */
    SIGNATURE("elf",    0, "\x7f" "ELF"),          SIGNATURE("java_class", 0, "\xca\xfe\xba\xbe"),
    SIGNATURE("macho",  0, "\xcf\xfa\xed\xfe"),    SIGNATURE("macho",  0, "\xce\xfa\xed\xfe"),
    SIGNATURE("wasm",   0, "\0asm"),               SIGNATURE("dex",    0, "dex\n03"),
    SIGNATURE("script", 0, "#!"),                  SIGNATURE("archive", 0, "!<arch>\n"),
    /* what an investigation often comes across */
    SIGNATURE("sqlite", 0, "SQLite format 3\0"),   SIGNATURE("windows_events", 0, "ElfFile\0"),
    SIGNATURE("windows_registry", 0, "regf"),      SIGNATURE("windows_link", 0, "L\0\0\0\x01\x14\x02\0"),
    SIGNATURE("windows_prefetch", 4, "SCCA"),      SIGNATURE("windows_dump", 0, "MDMP\x93\xa7"),
    SIGNATURE("outlook", 0, "!BDN"),               SIGNATURE("pcap",   0, "\xd4\xc3\xb2\xa1"),
    SIGNATURE("pcap",   0, "\xa1\xb2\xc3\xd4"),    SIGNATURE("pcapng", 0, "\x0a\x0d\x0d\x0a"),
    SIGNATURE("luks",   0, "LUKS\xba\xbe"),        SIGNATURE("ewf",    0, "EVF\x09\x0d\x0a\xff\x00"),
    SIGNATURE("qcow",   0, "QFI\xfb"),             SIGNATURE("vmdk",   0, "KDMV"),
    /* file systems, in a copy of a disk or of one part of it */
    SIGNATURE("ntfs",   3, "NTFS    "),            SIGNATURE("exfat",  3, "EXFAT   "),
    SIGNATURE("fat",   82, "FAT32   "),            SIGNATURE("fat",   54, "FAT1"),
    SIGNATURE("ext",  0x438, "\x53\xef"),          SIGNATURE("iso",  0x8001, "CD001"),
    SIGNATURE("disk", 0x200, "EFI PART"),
};

/* docx, xlsx, odt, jar and apk are zip files. The names of the files inside, which a zip doesn't pack, tell them apart. */
static const char *type_of_zip(Bytes in) {
    static const struct { const char *name, *type; } INSIDE[] = {
        { "word/", "docx" }, { "xl/", "xlsx" }, { "ppt/", "pptx" }, { "AndroidManifest.xml", "apk" }, { "META-INF/MANIFEST.MF", "jar" },
    };
    if (is_at(in, 30, "mimetype", 8)) {   /* the first file in these holds their type */
        if (is_at(in, 38, "application/epub+zip", 20)) return "epub";
        if (is_at(in, 38, "application/vnd.oasis.opendocument.text", 39)) return "odt";
        if (is_at(in, 38, "application/vnd.oasis.opendocument.spreadsheet", 46)) return "ods";
        if (is_at(in, 38, "application/vnd.oasis.opendocument.presentation", 47)) return "odp";
    }
    /* The list of all files is at the end, one entry after another, each with PK 01 02 in front */
    for (size_t at = find(in, 0, "PK\x01\x02", 4), seen = 0; at < in.length && seen < 10000; seen++) {
        uint64_t name = little(in, at + 28, 2);
        for (size_t i = 0; i < sizeof(INSIDE) / sizeof(INSIDE[0]); i++) {
            size_t size = strlen(INSIDE[i].name);
            if (name >= size && is_at(in, at + 46, INSIDE[i].name, size)) return INSIDE[i].type;
        }
        size_t next = at + 46 + (size_t)name;
        at = find(in, next, "PK\x01\x02", 4);
    }
    return "zip";
}

/* Letters, in UTF-8 or plain ASCII, and nothing a text doesn't have? Looks at the first 64 KB. */
static bool is_text(Bytes in) {
    size_t most = in.length < 65536 ? in.length : 65536;
    for (size_t i = 0; i < most;) {
        uint8_t byte = in.bytes[i];
        if (byte < 0x80) {
            if ((byte < 0x20 && !strchr("\t\n\r\f\x1b", byte)) || byte == 0 || byte == 0x7f) return false;
            i++;
            continue;
        }
        size_t more = byte >= 0xf0 && byte < 0xf5 ? 3 : byte >= 0xe0 ? 2 : 1;   /* the first byte of a letter says how many follow */
        if (byte < 0xc2 || byte >= 0xf5) return false;
        for (size_t k = 1; k <= more; k++) if (i + k < most && (in.bytes[i + k] & 0xc0) != 0x80) return false;
        i += more + 1;
    }
    return true;
}

static bool is_windows_program(Bytes in) {   /* "MZ" alone is only two letters: the real header has to be where it points to */
    return is_at(in, 0, "MZ", 2) && is_at(in, little(in, 0x3c, 4), "PE\0\0", 4);
}

/* "BM" is only two letters, and they turn up by chance. So the header behind them has to be right too. */
static bool is_bitmap(Bytes in) {
    uint64_t header = little(in, 14, 4);
    return is_at(in, 0, "BM", 2) && little(in, 6, 4) == 0 && (header == 12 || header == 40 || header == 52 || header == 56 || header == 64 || header == 108 || header == 124);
}
/* RIFF, the length, and then what's in it */
static const char *type_of_riff(Bytes in) {
    return is_at(in, 8, "WAVE", 4) ? "wav" : is_at(in, 8, "AVI ", 4) ? "avi" : is_at(in, 8, "WEBP", 4) ? "webp" : NULL;
}
/* mp4 and its family: a length, "ftyp", and which one it is */
static const char *type_of_boxes(Bytes in) {
    if (!is_at(in, 4, "ftyp", 4)) return NULL;
    if (is_at(in, 8, "heic", 4) || is_at(in, 8, "heix", 4) || is_at(in, 8, "mif1", 4)) return "heic";
    if (is_at(in, 8, "avif", 4)) return "avif";
    if (is_at(in, 8, "qt  ", 4)) return "mov";
    if (is_at(in, 8, "M4A ", 4)) return "m4a";
    return "mp4";
}

/* What are these bytes? The formats that need a closer look come first, then the table of signatures, and at the end: is it text? */
const char *file_type_of(const uint8_t *bytes, size_t length) {
    Bytes in = { bytes, length };
    if (length == 0) return "empty";
    if (is_windows_program(in)) return "exe";
    if (is_bitmap(in)) return "bmp";
    const char *type = is_at(in, 0, "RIFF", 4) ? type_of_riff(in) : type_of_boxes(in);
    if (type) return type;
    for (size_t i = 0; i < sizeof(SIGNATURES) / sizeof(SIGNATURES[0]); i++) {
        const Signature *one = &SIGNATURES[i];
        if (!is_at(in, one->at, one->bytes, one->size)) continue;
        return strcmp(one->type, "zip") == 0 ? type_of_zip(in) : one->type;
    }
    if (is_text(in)) return "text";
    if (length >= 512 && is_at(in, 510, "\x55\xaa", 2)) return "disk";   /* a boot sector: last, because two bytes prove little */
    return "unknown";
}

/* ---------- find_files: where does a file end? ----------
 * Each function gets the data from the start of the file up to the end of the disk. It gives false if this isn't really such a
 * file, and otherwise puts its size in *size, or 0 if the end can't be found. */

/* A png is a row of parts: a length, a name of 4 letters, the data, and 4 bytes to check it. The last is IEND. */
static bool end_of_png(Bytes in, size_t *size) {
    uint64_t at = 8;
    if (!is_at(in, 12, "IHDR", 4)) return false;
    while (at + 12 <= in.length) {
        uint64_t part = big(in, at, 4);
        bool last = is_at(in, at + 4, "IEND", 4);
        if (part > in.length - at - 12) return true;
        at += part + 12;
        if (last) { *size = (size_t)at; return true; }
    }
    return true;
}

/* A jpeg is parts too: ff, a letter, a length. After the part "da" comes the picture itself, without a length. In it, an ff that
 * belongs to the picture is followed by 00 (or d0 to d7), so ff d9 can only be the end. */
static bool end_of_jpeg(Bytes in, size_t *size) {
    uint64_t at = 2;
    if (in.length < 4 || in.bytes[3] < 0xc0 || in.bytes[3] == 0xff) return false;
    while (at + 4 <= in.length && in.bytes[at] == 0xff) {
        uint8_t kind = in.bytes[at + 1];
        if (kind == 0xd9) { *size = (size_t)at + 2; return true; }
        if (kind == 0xff) { at++; continue; }
        uint64_t part = big(in, at + 2, 2);
        if (part < 2) return at > 2;
        at += 2 + part;
        if (kind != 0xda) continue;
        for (; at + 1 < in.length; at++) {
            if (in.bytes[at] == 0xff && in.bytes[at + 1] != 0 && in.bytes[at + 1] != 0xff && (in.bytes[at + 1] & 0xf8) != 0xd0) break;
        }
    }
    return true;
}

static uint64_t past_gif_parts(Bytes in, uint64_t at) {   /* pieces with their length in one byte, up to one of length 0 */
    while (at < in.length && in.bytes[at]) at += 1 + in.bytes[at];
    return at + 1;
}

/* A gif is a row of blocks, up to one that's just ";". */
static bool end_of_gif(Bytes in, size_t *size) {
    if (in.length < 14) return false;
    uint64_t at = 13 + (in.bytes[10] & 0x80 ? 3u << ((in.bytes[10] & 7) + 1) : 0);   /* the header, and its colors */
    while (at < in.length) {
        if (in.bytes[at] == 0x3b) { *size = (size_t)at + 1; return true; }
        if (in.bytes[at] == 0x21) at = past_gif_parts(in, at + 2);
        else if (in.bytes[at] == 0x2c && at + 10 < in.length) at = past_gif_parts(in, at + 11 + (in.bytes[at + 9] & 0x80 ? 3u << ((in.bytes[at + 9] & 7) + 1) : 0));
        else return at > 13;
    }
    return true;
}

/* %%EOF ends a pdf. One that was changed later has several: the last one before the next pdf counts. */
static bool end_of_pdf(Bytes in, size_t *size) {
    size_t next = find(in, 5, "%PDF-", 5), at = 0, end = 0;
    Bytes own = { in.bytes, next };
    while ((at = find(own, at, "%%EOF", 5)) < own.length) { at += 5; end = at; }
    if (end && end < in.length && in.bytes[end] == '\r') end++;
    if (end && end < in.length && in.bytes[end] == '\n') end++;
    *size = end;
    return in.length > 5 && in.bytes[5] >= '1' && in.bytes[5] <= '2';
}

/* A zip ends with PK 05 06, which says where the list of its files starts and how long that is. Only if both fit this file is it
 * the end of this one, and not of the next zip on the disk. */
static bool end_of_zip(Bytes in, size_t *size) {
    if (little(in, 4, 2) > 100 || little(in, 26, 2) == 0) return false;   /* the version it needs, and the length of the first name */
    size_t tried = 0;
    for (size_t at = find(in, 30, "PK\x05\x06", 4); at < in.length && tried < 64; at = find(in, at + 4, "PK\x05\x06", 4), tried++) {
        uint64_t list = little(in, at + 16, 4), list_size = little(in, at + 12, 4), end = at + 22 + little(in, at + 20, 2);
        if (list + list_size != at || !is_at(in, list, "PK\x01\x02", 4) || end > in.length) continue;
        *size = (size_t)end;
        return true;
    }
    /* No end: part of it was overwritten. Then the files in it that still follow each other are what's left. */
    uint64_t at = 0;
    while (is_at(in, at, "PK\x03\x04", 4) && !(little(in, at + 6, 2) & 8)) {   /* 8: the length comes after the data, so it isn't here */
        uint64_t next = at + 30 + little(in, at + 26, 2) + little(in, at + 28, 2) + little(in, at + 18, 4);
        if (next > in.length) break;
        at = next;
    }
    *size = (size_t)at;
    return true;
}

/* An elf ends with its last section, or with the table of the sections. */
static bool end_of_elf(Bytes in, size_t *size) {
    if (in.length < 64 || in.bytes[4] < 1 || in.bytes[4] > 2 || in.bytes[5] < 1 || in.bytes[5] > 2 || in.bytes[6] != 1) return false;
    bool wide = in.bytes[4] == 2, high_first = in.bytes[5] == 2;
    uint64_t table = number(in, wide ? 40 : 32, wide ? 8 : 4, high_first);
    uint64_t each = number(in, wide ? 58 : 46, 2, high_first), count = number(in, wide ? 60 : 48, 2, high_first);
    if (table == 0 || table > in.length || each * count > in.length - table) return true;
    uint64_t end = table + each * count;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t at = table + i * each, kind = number(in, at + 4, 4, high_first);
        uint64_t start = number(in, at + (wide ? 24 : 16), wide ? 8 : 4, high_first), length = number(in, at + (wide ? 32 : 20), wide ? 8 : 4, high_first);
        if (kind == 8 || start > in.length || length > in.length - start) continue;   /* 8: variables that start as 0, which aren't in the file */
        if (start + length > end) end = start + length;
    }
    *size = (size_t)end;
    return true;
}

/* A Windows program ends where its last section does. The numbers in the file have 32 bits. As uint64_t their sum can't go around, so a
 * broken file gives an end that's too big, and not a small one that looks right. */
static bool end_of_exe(Bytes in, size_t *size) {
    if (!is_windows_program(in)) return false;
    uint64_t header = little(in, 0x3c, 4), count = little(in, header + 6, 2), table = header + 24 + little(in, header + 20, 2), end = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t length = little(in, table + i * 40 + 16, 4), start = little(in, table + i * 40 + 20, 4);
        if (start + length > end) end = start + length;
    }
    *size = end <= in.length ? (size_t)end : 0;
    return true;
}

/* A bmp says how long it is. */
static bool end_of_bitmap(Bytes in, size_t *size) {
    uint64_t length = little(in, 2, 4);
    if (!is_bitmap(in) || length < 26) return false;
    *size = length <= in.length ? (size_t)length : 0;
    return true;
}

/* So do wav, avi and webp. */
static bool end_of_riff(Bytes in, size_t *size) {
    uint64_t length = little(in, 4, 4) + 8;
    if (!type_of_riff(in)) return false;
    *size = length <= in.length ? (size_t)length : 0;
    return true;
}

/* How many pages there are, and how big one is */
static bool end_of_sqlite(Bytes in, size_t *size) {
    uint64_t page = big(in, 16, 2), count = big(in, 28, 4);
    if (page == 1) page = 65536;
    if (page < 512 || (page & (page - 1))) return false;
    *size = page * count <= in.length ? (size_t)(page * count) : 0;
    return true;
}

/* Its header says where the list of files is, and that list is the end. */
static bool end_of_7z(Bytes in, size_t *size) {
    uint64_t start = little(in, 12, 8), length = little(in, 20, 8);
    if (in.length < 32) return false;
    *size = start <= in.length && length <= in.length && start + length <= in.length - 32 ? (size_t)(32 + start + length) : 0;
    return true;
}

/* An mp4 is boxes: a length and a name of 4 letters. The first that isn't one is behind the file. */
static bool end_of_boxes(Bytes in, size_t *size) {
    uint64_t at = 0;
    bool film = false;
    while (at + 8 <= in.length) {
        uint64_t box = big(in, at, 4);
        for (int i = 4; i < 8; i++) if (in.bytes[at + (size_t)i] < 0x20 || in.bytes[at + (size_t)i] > 0x7e) box = 0;
        if (box == 1) box = big(in, at + 8, 8);   /* too long for 4 bytes */
        if (box < 8 || box > in.length - at) break;
        film |= is_at(in, at + 4, "moov", 4) || is_at(in, at + 4, "meta", 4);
        at += box;
    }
    *size = film ? (size_t)at : 0;
    return at > 0;
}

/* For formats that don't say how long they are. The start is still worth reporting. */
static bool end_unknown(Bytes in, size_t *size) { (void)in; *size = 0; return true; }

/* gzip's signature is short, so the rest of its header has to make sense too */
static bool end_of_gzip(Bytes in, size_t *size) {
    *size = 0;
    return in.length >= 18 && in.bytes[3] < 0x20 && (in.bytes[8] == 0 || in.bytes[8] == 2 || in.bytes[8] == 4) && (in.bytes[9] <= 13 || in.bytes[9] == 255);
}

/* find_end is one of the functions above. They have two answers: "is it such a file" as a bool, and its size in *size. One size_t would
 * not be enough, because 0 already means "yes, but nobody knows how long". */
typedef struct { size_t at; const char *bytes; size_t size; bool (*find_end)(Bytes in, size_t *size); } EmbeddedFile;
#define EMBEDDED_FILE(at, bytes, find_end) { at, bytes, sizeof(bytes) - 1, find_end }
static const EmbeddedFile EMBEDDED[] = {
    EMBEDDED_FILE(0, "\x89PNG\r\n\x1a\n", end_of_png),     EMBEDDED_FILE(0, "\xff\xd8\xff", end_of_jpeg),
    EMBEDDED_FILE(0, "GIF87a", end_of_gif),                EMBEDDED_FILE(0, "GIF89a", end_of_gif),
    EMBEDDED_FILE(0, "%PDF-", end_of_pdf),                 EMBEDDED_FILE(0, "PK\x03\x04", end_of_zip),
    EMBEDDED_FILE(0, "\x7f" "ELF", end_of_elf),            EMBEDDED_FILE(0, "MZ", end_of_exe),
    EMBEDDED_FILE(0, "BM", end_of_bitmap),                 EMBEDDED_FILE(0, "RIFF", end_of_riff),
    EMBEDDED_FILE(0, "SQLite format 3\0", end_of_sqlite),  EMBEDDED_FILE(0, "7z\xbc\xaf\x27\x1c", end_of_7z),
    EMBEDDED_FILE(0, "\x1f\x8b\x08", end_of_gzip),         EMBEDDED_FILE(0, "\xfd" "7zXZ\0", end_unknown),
    EMBEDDED_FILE(0, "Rar!\x1a\x07", end_unknown),         EMBEDDED_FILE(0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", end_unknown),
    EMBEDDED_FILE(0, "ElfFile\0", end_unknown),            EMBEDDED_FILE(0, "LUKS\xba\xbe", end_unknown),
    EMBEDDED_FILE(4, "ftyp", end_of_boxes),
};

/* Does a file start exactly here? find_files asks this at every byte of a disk. So the first thing is to compare the first bytes, which nearly
 * always says no at once. The cast to uint8_t is needed there: "\x89" in quotes is a char, and on x86-64 that's -119, which is never
 * equal to the 137 in the data. */
const char *embedded_file_at(const uint8_t *bytes, size_t length, size_t *size) {
    Bytes in = { bytes, length };
    *size = 0;
    for (size_t i = 0; i < sizeof(EMBEDDED) / sizeof(EMBEDDED[0]); i++) {
        const EmbeddedFile *one = &EMBEDDED[i];
        if (length <= one->at || bytes[one->at] != (uint8_t)one->bytes[0]) continue;   /* the quick look, for nearly every byte */
        if (!is_at(in, one->at, one->bytes, one->size) || !one->find_end(in, size)) continue;
        return file_type_of(bytes, *size ? *size : length);
    }
    return NULL;
}
