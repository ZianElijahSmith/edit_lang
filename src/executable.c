/* Makes the file of a program for edit_lang --build, and finds the program again when that file runs.
 *
 * A program in C is its own machine code plus the C library, which has print and the like in it. For a program in edit, edit_lang is that
 * library: it has print_string, the lists, the error messages, and the compiler that "alter" and "rewrite" need while the program runs.
 * So --build takes the file of edit_lang, and adds the machine code of the program to it. In the comments here, that edit_lang is the
 * "engine". For --target=ARM64 it's the file of an edit_lang for ARM64.
 *
 * Linux programs are ELF files. An ELF file begins with a list of segments. Each one says: put these bytes of the file at that address in
 * memory. We add one, and Linux loads it with the rest before main() starts:
 *
 *     engine's file             program's file
 *     list of segments          list of segments, with one more
 *     code and data             code and data, the same; only g_built is filled in
 *                               .edit.tables    (image.c: names, links, lines)
 *                               .edit.code      the machine code of the program
 *     debugging information     (left out)
 *     names of functions        names of functions, with those of the program
 *     list of sections          list of sections, with two more
 *
 * The list of segments has no room for another line, so one is given up: a "note", which only tells other programs something about the file.
 * Linux doesn't need the sections and the names. They're for people: with them, "objdump -d hello" shows the machine code of each function.
 *
 * This file, executable.c, is used by build.c. What they use is declared in executable.h and image.h. */
#include "executable.h"

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <unistd.h>

/* The Makefile gives a number that's different for every change in the source. */
#ifndef EDIT_SOURCE_ID
#define EDIT_SOURCE_ID "unknown"
#endif

/* In edit_lang itself, the lengths are 0. --build looks for the mark in the file, and fills in what comes behind it. The mark may be in the
 * file only once, so nothing else may write it out. volatile: the C compiler mustn't believe that these stay 0.
 * The widths are written out (uint64_t, not size_t or long), because this struct lies in a file: with --target, the edit_lang that
 * reads it was made by another compiler than the one that wrote it, and both have to find each field at the same place. The texts are
 * arrays and not pointers for the same reason: an address would mean nothing in the file. */
typedef struct {
    char     mark[32];
    char     engine[64];           /* "ARM64 0.9.0 1234567-890": for which processor, and made from which source */
    uint64_t tables_distance;      /* from here to the tables, in memory. Linux puts the program somewhere else each time, but all of it together */
    uint64_t tables_length;
    uint64_t code_distance;
    uint64_t code_length;
    uint64_t place;                /* where this struct is in the file */
} Built;
static const volatile Built g_built = { .mark = "\x7f" "edit_lang: a program in here?\n", .engine = EDIT_MACHINE_NAME " " EDIT_VERSION " " EDIT_SOURCE_ID };

/* ---------- In every edit_lang ---------- */

bool executable_has_program(void) { return g_built.tables_length != 0; }

void executable_get_image(const uint8_t **tables, size_t *tables_length, const uint8_t **code, size_t *code_length) {
    uintptr_t here = (uintptr_t)&g_built;
    *tables = (const uint8_t *)(here + (uintptr_t)g_built.tables_distance);
    *tables_length = g_built.tables_length;
    *code = (const uint8_t *)(here + (uintptr_t)g_built.code_distance);
    *code_length = g_built.code_length;
}

/* In Termux, /proc/self/exe can be Android's own program that starts programs, so there's more than one place to look. */
const char *executable_own_path(int which) {
    Dl_info about;
    if (which == 0) return "/proc/self/exe";
    if (which == 1) return (const char *)getauxval(AT_EXECFN) ? (const char *)getauxval(AT_EXECFN) : "/proc/self/exe";
    return which == 2 && dladdr((const void *)&g_built, &about) ? about.dli_fname : NULL;
}

/* Reads a part of a file. Linux may give less than was asked for, so it goes on until everything is there. */
static bool read_part(int file, void *to, size_t length, uint64_t offset) {
    for (size_t done = 0; done < length;) {
        ssize_t count = pread(file, (char *)to + done, length - done, (off_t)(offset + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

/* Is this the file of the program that's running? Then it has the same g_built in it, at its place. */
static bool is_own_file(const char *path) {
    char there[sizeof(Built)];
    int file = open(path, O_RDONLY | O_CLOEXEC);
    if (file < 0) return false;
    /* memcmp takes no volatile, so the cast takes it away. That's safe here: the values are only compared. */
    bool same = read_part(file, there, sizeof(there), g_built.place) && memcmp(there, (const void *)(uintptr_t)&g_built, sizeof(there)) == 0;
    close(file);
    return same;
}

const char *executable_folder(void) {
    /* static: the caller gets the address of this text, so it has to be there after the function is left */
    static char folder[PATH_MAX];
    const char *path = NULL, *known = NULL;
    for (int which = 0; (path = executable_own_path(which)); which++) if (is_own_file(path)) { known = path; break; }
    /* None of them? "strip" moves things, and a file can be made unreadable. Then Linux's own answer is the best guess. */
    if (!known) known = executable_own_path(0);
    if (!realpath(known, folder)) return ".";
    char *slash = strrchr(folder, '/');
    if (slash) *slash = '\0';
    return folder;
}

/* ---------- Reading the engine ---------- */

/* Where g_built is in these bytes; 0 if it isn't there, or more than once. */
static size_t find_mark(const uint8_t *bytes, size_t length) {
    char needle[sizeof(g_built.mark)];
    /* byte by byte, because g_built is volatile and memcpy takes only ordinary memory */
    for (size_t i = 0; i < sizeof(needle); i++) needle[i] = g_built.mark[i];
    const uint8_t *found = memmem(bytes, length, needle, sizeof(needle));
    if (!found || length - (size_t)(found - bytes) < sizeof(Built)) return 0;
    size_t after = (size_t)(found - bytes) + sizeof(needle);
    return memmem(bytes + after, length - after, needle, sizeof(needle)) ? 0 : (size_t)(found - bytes);
}

/* All the bytes of a file that has g_built in it, or NULL. */
static uint8_t *read_edit(const char *path, size_t *length, char *error, size_t error_size) {
    int file = open(path, O_RDONLY | O_CLOEXEC);
    struct stat about;
    uint8_t *bytes = NULL;
    if (file >= 0 && fstat(file, &about) == 0 && S_ISREG(about.st_mode) && about.st_size > 0) {
        *length = (size_t)about.st_size;
        bytes = malloc(*length);
        if (bytes && !read_part(file, bytes, *length, 0)) { free(bytes); bytes = NULL; }
    }
    if (!bytes) snprintf(error, error_size, "can't read %s", path);
    if (file >= 0) close(file);
    if (bytes && !find_mark(bytes, *length)) {
        snprintf(error, error_size, "%s isn't an edit_lang", path);
        free(bytes);
        bytes = NULL;
    }
    return bytes;
}

uint8_t *executable_read_engine(const char *path, const char *machine, size_t *length, char *error, size_t error_size) {
    uint8_t *bytes = NULL;
    const char *own;
    if (path) bytes = read_edit(path, length, error, error_size);
    else for (int which = 0; !bytes && (own = executable_own_path(which)); which++) bytes = read_edit(own, length, error, error_size);
    if (!bytes) return NULL;

    /* An image only fits the engine that it was made for: the same C functions with the same names, the same kinds of tree nodes. */
    char wanted[sizeof(g_built.engine)] = "", own_source[sizeof(g_built.engine)], there[sizeof(g_built.engine)];
    for (size_t i = 0; i < sizeof(own_source); i++) own_source[i] = g_built.engine[i];
    snprintf(wanted, sizeof(wanted), "%.20s %.40s", machine, own_source + strlen(EDIT_MACHINE_NAME) + 1);
    memcpy(there, bytes + find_mark(bytes, *length) + offsetof(Built, engine), sizeof(there));
    there[sizeof(there) - 1] = '\0';
    if (strcmp(there, wanted) == 0) return bytes;
    if (strncmp(there, machine, strlen(machine)) != 0) snprintf(error, error_size, "%s is an edit_lang for %.*s, and not for %s", path ? path : "this", (int)strcspn(there, " "), there, machine);
    else snprintf(error, error_size, "%s was made from another version of the source than this edit_lang: run \"make\" in edit's source folder again", path ? path : "this");
    free(bytes);
    return NULL;
}

/* ---------- Writing the program ---------- */

/* The new file, which grows. */
typedef struct { uint8_t *bytes; size_t length, capacity; } File;

/* Adds bytes (or zeros, if there's nothing to copy) and gives the place where they begin. */
static size_t add(File *file, const void *bytes, size_t count) {
    if (file->length + count > file->capacity) {
        file->capacity = (file->length + count) * 2;
        uint8_t *grown = realloc(file->bytes, file->capacity);
        if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        file->bytes = grown;
    }
    size_t place = file->length;
    if (bytes && count) memcpy(file->bytes + place, bytes, count);
    else memset(file->bytes + place, 0, count);
    file->length += count;
    return place;
}

/* Zeros until the length is a multiple of "step". */
static void align(File *file, size_t step) { add(file, NULL, (step - file->length % step) % step); }
static uint64_t round_up(uint64_t number, uint64_t step) { return (number + step - 1) / step * step; }

/* The parts of the engine's file.
 * The Elf64_ types are structs from elf.h, with fields as wide as the ELF format says. They're addresses inside "bytes": nothing is copied
 * and nothing has to be freed. In take_engine the bytes go through uintptr_t on their way to such a struct. That says that it's meant:
 * bytes can begin anywhere, and these structs should begin at a multiple of 8. */
typedef struct {
    const uint8_t    *bytes;
    size_t            length;
    const Elf64_Ehdr *head;
    const Elf64_Phdr *segments;
    const Elf64_Shdr *sections;   /* there may be none */
    size_t            section_count;
} Engine;

/* Is this part of the file really in the file? */
static bool inside(const Engine *engine, uint64_t offset, uint64_t size) { return offset <= engine->length && size <= engine->length - offset; }

/* The name of a section. "" if the file is damaged, and the name isn't in it, or has no 0 at its end. */
static const char *section_name(const Engine *engine, const Elf64_Shdr *section) {
    const Elf64_Shdr *names = &engine->sections[engine->head->e_shstrndx];
    if (!inside(engine, names->sh_offset, names->sh_size) || section->sh_name >= names->sh_size) return "";
    const char *name = (const char *)engine->bytes + names->sh_offset + section->sh_name;
    return memchr(name, '\0', names->sh_size - section->sh_name) ? name : "";
}

/* Finds the parts in the file. False: it isn't a program for a 64-bit Linux, or it's damaged. A table that doesn't begin at a multiple of 8 counts
 * as damaged too: C doesn't define reading these structs from other places. */
static bool take_engine(Engine *engine, const uint8_t *bytes, size_t length) {
    *engine = (Engine){ .bytes = bytes, .length = length, .head = (const Elf64_Ehdr *)(uintptr_t)bytes };
    const Elf64_Ehdr *head = engine->head;
    if (length < sizeof(*head) || memcmp(head->e_ident, ELFMAG, SELFMAG) != 0 || head->e_ident[EI_CLASS] != ELFCLASS64 || head->e_ident[EI_DATA] != ELFDATA2LSB) return false;
    if (head->e_phentsize != sizeof(Elf64_Phdr) || head->e_phoff % 8 || !inside(engine, head->e_phoff, (uint64_t)head->e_phnum * sizeof(Elf64_Phdr))) return false;
    engine->segments = (const Elf64_Phdr *)(uintptr_t)(bytes + head->e_phoff);
    if (head->e_shnum && head->e_shoff % 8 == 0 && head->e_shentsize == sizeof(Elf64_Shdr) && head->e_shstrndx < head->e_shnum && inside(engine, head->e_shoff, (uint64_t)head->e_shnum * sizeof(Elf64_Shdr))) {
        engine->sections = (const Elf64_Shdr *)(uintptr_t)(bytes + head->e_shoff);
        engine->section_count = head->e_shnum;
    }
    return true;
}

/* The sections of the new file, while they're being put together */
typedef struct {
    Elf64_Shdr *list;
    size_t      count;
    File        names;
} Sections;

/* Adds a section and gives its number.
 * The section comes in as a copy, and not as an address: it gets another name here, and the one in the engine has to stay as it is. */
static size_t add_section(Sections *to, const char *name, Elf64_Shdr section) {
    section.sh_name = (Elf64_Word)add(&to->names, name, strlen(name) + 1);
    Elf64_Shdr *grown = realloc(to->list, (to->count + 1) * sizeof(Elf64_Shdr));
    if (!grown) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    to->list = grown;
    to->list[to->count] = section;
    return to->count++;
}

/* One name in the list of names: a function of the program, or where ARM64 code changes to numbers. */
static void add_symbol(File *symbols, File *texts, const char *name, int type, size_t section, uint64_t address, uint64_t size) {
    Elf64_Sym symbol = { .st_name = (Elf64_Word)add(texts, name, strlen(name) + 1), .st_info = ELF64_ST_INFO(STB_LOCAL, type),
                         .st_shndx = (Elf64_Half)section, .st_value = address, .st_size = size };
    add(symbols, &symbol, sizeof(symbol));
}

/* The lists that people's tools use: sections, and names of functions. The program would run without them. */
static void add_lists(File *file, const Engine *engine, const Image *image, uint64_t tables_place, uint64_t code_place, uint64_t tables_address, uint64_t code_address) {
    Sections sections = { 0 };
    add_section(&sections, "", (Elf64_Shdr){ 0 });   /* number 0 always means "none" */

    /* The engine's sections that are in memory when it runs. The others are debugging information, and that's more than half of the file.
     * Sections call each other by number, and these numbers change.
     * moved[old number] = new number; 0 for a section that's left out */
    size_t *moved = calloc(engine->section_count + 1, sizeof(size_t));
    if (!moved) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    const Elf64_Shdr *old_symbols = NULL;
    for (size_t i = 1; i < engine->section_count; i++) {
        const Elf64_Shdr *section = &engine->sections[i];
        if (section->sh_type == SHT_SYMTAB && section->sh_link < engine->section_count && section->sh_offset % 8 == 0 && inside(engine, section->sh_offset, section->sh_size)) old_symbols = section;
        if (section->sh_flags & SHF_ALLOC) moved[i] = add_section(&sections, section_name(engine, section), *section);
    }
    for (size_t i = 1; i < sections.count; i++) {
        Elf64_Shdr *section = &sections.list[i];
        if (section->sh_link < engine->section_count) section->sh_link = (Elf64_Word)moved[section->sh_link];
        if ((section->sh_flags & SHF_INFO_LINK) && section->sh_info < engine->section_count) section->sh_info = (Elf64_Word)moved[section->sh_info];
    }
    add_section(&sections, ".edit.tables", (Elf64_Shdr){ .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC, .sh_addr = tables_address,
                                                         .sh_offset = tables_place, .sh_size = image->tables_length, .sh_addralign = 16 });
    size_t code = add_section(&sections, ".edit.code", (Elf64_Shdr){ .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC | SHF_EXECINSTR, .sh_addr = code_address,
                                                         .sh_offset = code_place, .sh_size = image->code_length, .sh_addralign = 16 });

    /* The names. Those of the program come first, because in this list the local ones have to be before the global ones. */
    File symbols = { 0 }, texts = { 0 };
    add(&texts, "", 1);
    add(&symbols, NULL, sizeof(Elf64_Sym));
    for (size_t i = 0; i < image->symbol_count; i++) {
        const ImageSymbol *symbol = &image->symbols[i];
        uint64_t address = code_address + symbol->offset;
        add_symbol(&symbols, &texts, symbol->name, STT_FUNC, code, address, symbol->length);
        if (engine->head->e_machine != EM_AARCH64) continue;
        add_symbol(&symbols, &texts, "$x", STT_NOTYPE, code, address, 0);   /* "from here on: instructions" */
        if (symbol->pool_start) add_symbol(&symbols, &texts, "$d", STT_NOTYPE, code, address + symbol->pool_start, 0);   /* "numbers" */
    }
    size_t locals = symbols.length / sizeof(Elf64_Sym);
    if (old_symbols && inside(engine, engine->sections[old_symbols->sh_link].sh_offset, engine->sections[old_symbols->sh_link].sh_size)) {
        const Elf64_Shdr *old_texts = &engine->sections[old_symbols->sh_link];
        size_t start = add(&texts, engine->bytes + old_texts->sh_offset, old_texts->sh_size);
        const Elf64_Sym *old = (const Elf64_Sym *)(uintptr_t)(engine->bytes + old_symbols->sh_offset);
        for (size_t i = 1; i < old_symbols->sh_size / sizeof(Elf64_Sym); i++) {
            Elf64_Sym symbol = old[i];
            if (symbol.st_shndx != SHN_UNDEF && symbol.st_shndx < SHN_LORESERVE) {
                symbol.st_shndx = symbol.st_shndx < engine->section_count ? (Elf64_Half)moved[symbol.st_shndx] : 0;
                if (!symbol.st_shndx) continue;   /* it was in a section that's gone */
            }
            symbol.st_name += (Elf64_Word)start;
            add(&symbols, &symbol, sizeof(symbol));
            if (i < old_symbols->sh_info) locals = symbols.length / sizeof(Elf64_Sym);
        }
    }

    align(file, 8);
    size_t symbols_place = add(file, symbols.bytes, symbols.length), texts_place = add(file, texts.bytes, texts.length);
    add_section(&sections, ".symtab", (Elf64_Shdr){ .sh_type = SHT_SYMTAB, .sh_offset = symbols_place, .sh_size = symbols.length, .sh_addralign = 8,
                                                    .sh_entsize = sizeof(Elf64_Sym), .sh_link = (Elf64_Word)sections.count + 1, .sh_info = (Elf64_Word)locals });
    add_section(&sections, ".strtab", (Elf64_Shdr){ .sh_type = SHT_STRTAB, .sh_offset = texts_place, .sh_size = texts.length, .sh_addralign = 1 });
    size_t last = add_section(&sections, ".shstrtab", (Elf64_Shdr){ .sh_type = SHT_STRTAB, .sh_addralign = 1 });
    sections.list[last].sh_offset = add(file, sections.names.bytes, sections.names.length);
    sections.list[last].sh_size = sections.names.length;
    align(file, 8);
    size_t list_place = add(file, sections.list, sections.count * sizeof(Elf64_Shdr));

    Elf64_Ehdr head;
    memcpy(&head, file->bytes, sizeof(head));
    head.e_shoff = list_place;
    head.e_shnum = (Elf64_Half)sections.count;
    head.e_shstrndx = (Elf64_Half)last;
    head.e_shentsize = sizeof(Elf64_Shdr);
    memcpy(file->bytes, &head, sizeof(head));

    free(moved);
    free(sections.list);
    free(sections.names.bytes);
    free(symbols.bytes);
    free(texts.bytes);
}

uint8_t *executable_make(const uint8_t *bytes, size_t length, const Image *image, size_t *made_length, char *error, size_t error_size) {
    Engine engine;
    size_t mark = find_mark(bytes, length);
    if (!mark || !take_engine(&engine, bytes, length)) { snprintf(error, error_size, "edit_lang's file isn't an ELF file that --build can add to"); return NULL; }

    /* Where do the engine's segments end, in the file and in memory? And which is the last note? */
    uint64_t file_end = 0, memory_end = 0, step = 4096, mark_address = 0;
    /* int and not size_t: -1 means that none was found */
    int last_load = -1, note = -1;
    for (int i = 0; i < engine.head->e_phnum; i++) {
        const Elf64_Phdr *segment = &engine.segments[i];
        if (segment->p_type == PT_NOTE) note = i;
        if (segment->p_type != PT_LOAD) continue;
        if (!inside(&engine, segment->p_offset, segment->p_filesz)) { snprintf(error, error_size, "edit_lang's file is damaged"); return NULL; }
        last_load = i;
        if (segment->p_offset + segment->p_filesz > file_end) file_end = segment->p_offset + segment->p_filesz;
        if (segment->p_vaddr + segment->p_memsz > memory_end) memory_end = segment->p_vaddr + segment->p_memsz;
        if (segment->p_align > step) step = segment->p_align;
        if (mark >= segment->p_offset && mark - segment->p_offset < segment->p_filesz) mark_address = segment->p_vaddr + (mark - segment->p_offset);
    }
    if (last_load < 0 || note < 0 || !mark_address) { snprintf(error, error_size, "edit_lang's file has no note that --build could put the program in the place of"); return NULL; }

    File file = { 0 };
    add(&file, bytes, file_end);
    align(&file, 16);
    size_t tables_place = add(&file, image->tables, image->tables_length);
    align(&file, 16);
    size_t code_place = add(&file, image->code, image->code_length);

    /* Linux loads whole pages. So the address and the place in the file must be equally far into their page, and it has to be a new page. */
    uint64_t tables_address = round_up(memory_end, step) + tables_place % step, code_address = tables_address + (code_place - tables_place);

    /* The list of segments: the note goes out, and ours comes in after the last one that's loaded, because they have to be in order. The ones
     * between them move up or down by one. */
    Elf64_Phdr *segments = malloc(engine.head->e_phnum * sizeof(Elf64_Phdr));
    if (!segments) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    size_t count = 0;
    for (int i = 0; i < engine.head->e_phnum; i++) {
        if (i != note) segments[count++] = engine.segments[i];
        if (i != last_load) continue;
        segments[count++] = (Elf64_Phdr){ .p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_offset = tables_place, .p_vaddr = tables_address, .p_paddr = tables_address,
                                          .p_filesz = file.length - tables_place, .p_memsz = file.length - tables_place, .p_align = step };
    }
    memcpy(file.bytes + engine.head->e_phoff, segments, count * sizeof(Elf64_Phdr));
    free(segments);

    Built built;
    memcpy(&built, file.bytes + mark, sizeof(built));
    built.tables_distance = tables_address - mark_address;
    built.tables_length = image->tables_length;
    built.code_distance = code_address - mark_address;
    built.code_length = image->code_length;
    built.place = mark;
    memcpy(file.bytes + mark, &built, sizeof(built));

    add_lists(&file, &engine, image, tables_place, code_place, tables_address, code_address);
    *made_length = file.length;
    return file.bytes;
}
