/* ELF files: programs, libraries and .o files of Linux, and the kernels of small machines. elf_info, elf_symbols and
 * elf_function read them for programs, and :elf shows them at the prompt. For 32 and 64 bits, and both orders of bytes.
 * A file can be broken, or made to break its reader. So nothing in it is believed: every number is read by number_at and
 * every name by name_at, which stay inside the file. The file is only read, and nothing of it is run.
 *
 * This file, elf.c, is used by builtins.c and prompt.c. What they use is declared in edit.h and prompt.h. */
#include "edit.h"
#include "colors.h"
#include "disassemble.h"
#include "prompt.h"
#include "table.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <limits.h>
#include <unistd.h>

#define CALLER __builtin_return_address(0)
#define MOST_WITHOUT_LENGTH 4096   /* how much code elf_function gives when the file doesn't say where it ends */

/* Not the structs of elf.h, because those are different for 32 and 64 bits. In these every number is a uint64_t, which holds both, and the
 * rest of this file needn't ask which it was. Addresses and offsets are numbers and not pointers: they come from the file, and can be
 * wrong.
 *
 * Who owns the names: a Section's is in the bytes of the file. A Symbol's is new memory. A Mark's is new memory in "slots", and in "stubs"
 * the same text once more: that's why it's const, and why elf_close only frees those of the slots. */
typedef struct { const char *name; uint64_t type, flags, address, offset, size, link, info, each; } Section;
typedef struct { uint64_t type, flags, offset, address, file_size, size; } Part;     /* what's loaded into memory, and where */
typedef enum { SYMBOL_FUNCTION, SYMBOL_OBJECT, SYMBOL_OTHER } SymbolKind;
typedef struct { char *name; uint64_t address, size, section; SymbolKind kind; bool imported, local; } Symbol;
typedef struct { uint64_t address, section; const char *name; } Mark;               /* a place that belongs to a name of another file */

typedef struct {
    const uint8_t *bytes;
    size_t         length;
    void          *mapped;                    /* or NULL */
    bool           wide, big;                 /* 64 bits; the highest byte first */
    uint64_t       type, machine, entry, flags;
    Section       *sections;
    Part          *parts;
    Symbol        *symbols;                   /* in the order of their addresses, the imported ones last */
    Mark          *slots, *stubs;             /* where an address gets filled in; the jumps through them (PLT) */
    size_t         section_count, part_count, symbol_count, slot_count, stub_count;
} Elf;

/* ---------- Reading ---------- */

/* Reads a number out of the file. Outside the file it's 0. All reading goes through here, so a broken file can't make edit read past its end.
 * It's put together byte by byte, and not read through a uint32_t *: the file can have the other order of bytes, and a number can be
 * anywhere. */
static uint64_t number_at(const Elf *elf, uint64_t offset, size_t size) {
    uint64_t number = 0;
    if (offset > elf->length || elf->length - offset < size) return 0;
    for (size_t i = 0; i < size; i++) number |= (uint64_t)elf->bytes[offset + i] << 8 * (elf->big ? size - 1 - i : i);
    return number;
}

/* A number that has 4 bytes in 32-bit files and 8 in 64-bit ones. */
static uint64_t word_at(const Elf *elf, uint64_t offset) { return number_at(elf, offset, elf->wide ? 8 : 4); }

/* "" if there's no text there that ends inside the file */
static const char *name_at(const Elf *elf, uint64_t offset) {
    if (offset >= elf->length || !memchr(elf->bytes + offset, 0, elf->length - offset)) return "";
    return (const char *)elf->bytes + offset;
}

/* Memory for a list, filled with zeros. */
static void *take_items(size_t count, size_t size) {
    void *items = calloc(count ? count : 1, size);
    if (!items) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    return items;
}

/* How many items of this size the file can hold from there on: a file that says it has 4 billion doesn't get them. */
static size_t at_most(const Elf *elf, uint64_t count, uint64_t offset, uint64_t size) {
    if (offset >= elf->length || size == 0) return 0;
    uint64_t room = (elf->length - offset) / size;
    return (size_t)(count < room ? count : room);
}

/* Reads the table of sections: how a compiler divides a file, by names like .text and .data. */
static void read_sections(Elf *elf) {
    uint64_t at = word_at(elf, elf->wide ? 0x28 : 0x20), size = number_at(elf, elf->wide ? 0x3a : 0x2e, 2);
    uint64_t count = number_at(elf, elf->wide ? 0x3c : 0x30, 2), names = number_at(elf, elf->wide ? 0x3e : 0x32, 2);
    if (at == 0 || size < (elf->wide ? 64 : 40)) { elf->sections = take_items(0, sizeof(Section)); return; }
    if (count == 0) count = word_at(elf, at + (elf->wide ? 32 : 20));        /* 65280 or more: the first one says how many */
    if (names == SHN_XINDEX) names = number_at(elf, at + (elf->wide ? 40 : 24), 4);
    elf->section_count = at_most(elf, count, at, size);
    elf->sections = take_items(elf->section_count, sizeof(Section));
    for (size_t i = 0; i < elf->section_count; i++) {
        uint64_t s = at + i * size;
        Section *section = &elf->sections[i];
        section->type = number_at(elf, s + 4, 4);
        section->flags = word_at(elf, s + 8);
        section->address = word_at(elf, s + (elf->wide ? 16 : 12));
        section->offset = word_at(elf, s + (elf->wide ? 24 : 16));
        section->size = word_at(elf, s + (elf->wide ? 32 : 20));
        section->link = number_at(elf, s + (elf->wide ? 40 : 24), 4);
        section->info = number_at(elf, s + (elf->wide ? 44 : 28), 4);
        section->each = word_at(elf, s + (elf->wide ? 56 : 36));
        section->name = "";
    }
    if (names < elf->section_count) for (size_t i = 0; i < elf->section_count; i++) {
        uint64_t name = number_at(elf, at + i * size, 4);
        if (name < elf->sections[names].size) elf->sections[i].name = name_at(elf, elf->sections[names].offset + name);
    }
}

/* Reads the table of segments: what Linux puts into memory when it starts the program. */
static void read_parts(Elf *elf) {
    uint64_t at = word_at(elf, elf->wide ? 0x20 : 0x1c), size = number_at(elf, elf->wide ? 0x36 : 0x2a, 2), count = number_at(elf, elf->wide ? 0x38 : 0x2c, 2);
    elf->part_count = at == 0 || size < (elf->wide ? 56 : 32) ? 0 : at_most(elf, count, at, size);
    elf->parts = take_items(elf->part_count, sizeof(Part));
    for (size_t i = 0; i < elf->part_count; i++) {
        uint64_t p = at + i * size;
        Part *part = &elf->parts[i];
        part->type = number_at(elf, p, 4);
        part->flags = number_at(elf, p + (elf->wide ? 4 : 24), 4);
        part->offset = word_at(elf, p + (elf->wide ? 8 : 4));
        part->address = word_at(elf, p + (elf->wide ? 16 : 8));
        part->file_size = word_at(elf, p + (elf->wide ? 32 : 16));
        part->size = word_at(elf, p + (elf->wide ? 40 : 20));
    }
}

/* Where the byte of this address is in the file, and how many follow it there. False: nowhere. In a .o file every section
 * starts at address 0, so there it needs to know which one. */
static bool find_offset(const Elf *elf, uint64_t address, uint64_t section, uint64_t *offset, uint64_t *room) {
    *offset = *room = 0;
    uint64_t start = 0, size = 0;
    bool found = false;
    if (elf->type == ET_REL) {
        if (section >= elf->section_count || elf->sections[section].type == SHT_NOBITS || address >= elf->sections[section].size) return false;
        start = elf->sections[section].offset + address;
        size = elf->sections[section].size - address;
        found = true;
    }
    for (size_t i = 0; i < elf->part_count && !found; i++) {
        const Part *part = &elf->parts[i];
        if (part->type != PT_LOAD || address < part->address || address - part->address >= part->file_size) continue;
        start = part->offset + (address - part->address);
        size = part->file_size - (address - part->address);
        found = true;
    }
    if (!found || start >= elf->length) return false;
    *offset = start;
    *room = size < elf->length - start ? size : elf->length - start;
    return true;
}

/* Goes through the list that the loader of programs reads. False after the last one. */
static bool next_dynamic(const Elf *elf, size_t *index, uint64_t *tag, uint64_t *value) {
    size_t each = elf->wide ? 16 : 8;
    for (size_t i = 0; i < elf->part_count; i++) {
        if (elf->parts[i].type != PT_DYNAMIC) continue;
        if (*index >= at_most(elf, elf->parts[i].file_size / each, elf->parts[i].offset, each)) return false;
        uint64_t at = elf->parts[i].offset + *index * each;
        *tag = word_at(elf, at);
        *value = word_at(elf, at + each / 2);
        (*index)++;
        return *tag != DT_NULL;
    }
    return false;
}

/* One value from the list for the loader, by its number. */
static uint64_t dynamic_value(const Elf *elf, uint64_t wanted) {
    size_t index = 0;
    uint64_t tag, value;
    while (next_dynamic(elf, &index, &tag, &value)) if (tag == wanted) return value;
    return 0;
}

/* The same for a name. */
static const char *dynamic_text(const Elf *elf, uint64_t value) {
    uint64_t offset, room;
    return find_offset(elf, dynamic_value(elf, DT_STRTAB), 0, &offset, &room) && value < room ? name_at(elf, offset + value) : "";
}

/* For qsort: by address, and imported ones last.
 * qsort sorts anything, so it hands over void *. The addresses are compared and not subtracted: the difference of two uint64_t doesn't fit
 * in the int that qsort wants. */
static int by_address(const void *a, const void *b) {
    const Symbol *x = a, *y = b;
    if (x->imported != y->imported) return x->imported ? 1 : -1;
    if (x->address != y->address) return x->address < y->address ? -1 : 1;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    if (x->local != y->local) return x->local ? 1 : -1;
    return strcmp(x->name, y->name);
}

/* One entry of a table of symbols: its name without what's behind an @ (puts@GLIBC_2.2.5), as new memory */
static char *symbol_name(const Elf *elf, const Section *table, uint64_t index) {
    size_t each = elf->wide ? 24 : 16;
    if (table->link >= elf->section_count || index >= table->size / each) return copy_string("");
    const Section *names = &elf->sections[table->link];
    uint64_t name = number_at(elf, table->offset + index * each, 4);
    const char *text = name < names->size ? name_at(elf, names->offset + name) : "";
    size_t length = strcspn(text, "@");
    return copy_string_part(text, length ? length : strlen(text));
}

/* Reads the names of functions and variables. */
static void read_symbols(Elf *elf) {
    /* .symtab has all of them. strip takes it out, and then .dynsym still has those that other files use. */
    const Section *table = NULL;
    for (size_t i = 0; i < elf->section_count; i++) {
        if (elf->sections[i].type == SHT_SYMTAB) table = &elf->sections[i];
        else if (elf->sections[i].type == SHT_DYNSYM && !table) table = &elf->sections[i];
    }
    size_t each = elf->wide ? 24 : 16, count = table ? at_most(elf, table->size / each, table->offset, each) : 0;
    elf->symbols = take_items(count, sizeof(Symbol));
    for (size_t i = 1; i < count; i++) {
        uint64_t s = table->offset + i * each;
        unsigned info = (unsigned)number_at(elf, s + (elf->wide ? 4 : 12), 1), kind = info & 15;
        uint64_t section = number_at(elf, s + (elf->wide ? 6 : 14), 2);
        if (kind == STT_SECTION || kind == STT_FILE) continue;
        char *name = symbol_name(elf, table, i);
        bool only_a_mark = name[0] == '$' && (elf->machine == EM_ARM || elf->machine == EM_AARCH64);   /* $x, $d: code or data starts here */
        if (!*name || only_a_mark) { free(name); continue; }
        elf->symbols[elf->symbol_count++] = (Symbol){
            .name = name, .section = section, .imported = section == SHN_UNDEF, .local = info >> 4 == STB_LOCAL,
            .address = word_at(elf, s + (elf->wide ? 8 : 4)), .size = word_at(elf, s + (elf->wide ? 16 : 8)),
            .kind = kind == STT_FUNC || kind == 10 /* chosen when it's loaded */ ? SYMBOL_FUNCTION : kind == STT_OBJECT ? SYMBOL_OBJECT : SYMBOL_OTHER };
    }
    qsort(elf->symbols, elf->symbol_count, sizeof(Symbol), by_address);
}

/* Where addresses of other files get filled in when it's loaded, and in a .o file what the linker still has to fill in */
static void read_slots(Elf *elf) {
    size_t most = 0, each[2] = { elf->wide ? 24 : 12, elf->wide ? 16 : 8 };   /* SHT_RELA, SHT_REL */
    for (size_t i = 0; i < elf->section_count; i++) {
        const Section *section = &elf->sections[i];
        if (section->type == SHT_RELA || section->type == SHT_REL) most += at_most(elf, section->size / each[section->type == SHT_REL], section->offset, each[section->type == SHT_REL]);
    }
    elf->slots = take_items(most, sizeof(Mark));
    for (size_t i = 0; i < elf->section_count; i++) {
        const Section *section = &elf->sections[i];
        if ((section->type != SHT_RELA && section->type != SHT_REL) || section->link >= elf->section_count) continue;
        size_t size = each[section->type == SHT_REL], count = at_most(elf, section->size / size, section->offset, size);
        for (size_t k = 0; k < count; k++) {
            uint64_t at = section->offset + k * size, info = word_at(elf, at + size / (section->type == SHT_REL ? 2 : 3));
            uint64_t symbol = elf->wide ? info >> 32 : info >> 8;
            if (symbol == 0) continue;
            char *name = symbol_name(elf, &elf->sections[section->link], symbol);
            if (!*name) { free(name); continue; }
            elf->slots[elf->slot_count++] = (Mark){ .address = word_at(elf, at), .section = section->info, .name = name };
        }
    }
}

/* The name of the library function that a place in the table of jumps belongs to. */
static const char *slot_name(const Elf *elf, uint64_t address, uint64_t section, uint64_t length) {
    for (size_t i = 0; i < elf->slot_count; i++)
        if (elf->slots[i].address >= address && elf->slots[i].address - address < length && (elf->type != ET_REL || elf->slots[i].section == section)) return elf->slots[i].name;
    return NULL;
}

/* A call of puts goes to a small piece of code in .plt, which jumps to where the slot of puts says. */
static void read_stubs(Elf *elf) {
    size_t most = 0;
    for (size_t i = 0; i < elf->section_count; i++) if (strncmp(elf->sections[i].name, ".plt", 4) == 0) most += at_most(elf, elf->sections[i].size / 8, elf->sections[i].offset, 8);
    elf->stubs = take_items(most, sizeof(Mark));
    bool x86 = elf->machine == EM_X86_64 || elf->machine == EM_386;
    if (elf->type == ET_REL || (!x86 && elf->machine != EM_AARCH64)) return;
    for (size_t i = 0; i < elf->section_count; i++) {
        const Section *section = &elf->sections[i];
        if (strncmp(section->name, ".plt", 4) != 0 || !(section->flags & SHF_EXECINSTR)) continue;
        size_t size = at_most(elf, section->size, section->offset, 1);
        for (size_t at = 0; at + 8 <= size; at += x86 ? 1 : 4) {
            uint64_t slot = 0, here = section->address + at, start = here;
            if (x86) {
                if (number_at(elf, section->offset + at, 1) != 0xff || number_at(elf, section->offset + at + 1, 1) != 0x25) continue;   /* jmp [...] */
                uint32_t distance = (uint32_t)number_at(elf, section->offset + at + 2, 4);
                /* the distance can go backwards. int32_t gives it its sign, int64_t makes it wider with that sign, and as a uint64_t the
                 * sum may go around */
                slot = elf->machine == EM_386 ? distance : here + 6 + (uint64_t)(int64_t)(int32_t)distance;
                start = section->address + (at & ~(size_t)(section->each == 8 ? 7 : 15));
            } else {
                uint32_t page = (uint32_t)number_at(elf, section->offset + at, 4), load = (uint32_t)number_at(elf, section->offset + at + 4, 4);
                if ((page & 0x9f00001f) != 0x90000010 || (load & 0xffc003ff) != 0xf9400211) continue;   /* adrp x16, ...; ldr x17, [x16, #...] */
                /* 21 bits with a sign. Up without a sign, down with one: C doesn't define moving a one into the sign of an int32_t */
                int64_t pages = (int32_t)(((page >> 5 & 0x7ffff) << 2 | (page >> 29 & 3)) << 11) >> 11;
                slot = (here & ~0xfffull) + (uint64_t)(pages * 4096) + (load >> 10 & 0xfff) * 8;
                if (at >= 4 && number_at(elf, section->offset + at - 4, 4) == 0xd503245f) start -= 4;   /* bti c */
            }
            const char *name = slot_name(elf, slot, 0, 1);
            if (name && elf->stub_count < most) elf->stubs[elf->stub_count++] = (Mark){ .address = start, .name = name };
        }
    }
    for (size_t i = 0; i < elf->symbol_count; i++) {
        Symbol *symbol = &elf->symbols[i];
        for (size_t k = 0; symbol->imported && symbol->address == 0 && k < elf->stub_count; k++) if (strcmp(elf->stubs[k].name, symbol->name) == 0) symbol->address = elf->stubs[k].address;
    }
}

/* Frees everything that was read. */
static void elf_close(Elf *elf) {
    for (size_t i = 0; i < elf->symbol_count; i++) free(elf->symbols[i].name);
    for (size_t i = 0; i < elf->slot_count; i++) free((char *)(uintptr_t)elf->slots[i].name);
    free(elf->sections);
    free(elf->parts);
    free(elf->symbols);
    free(elf->slots);
    free(elf->stubs);
    if (elf->mapped) munmap(elf->mapped, elf->length);
}

/* The file at this path, or if path is NULL these bytes. False: the error has what's wrong, without the path. */
static bool elf_open(Elf *elf, const char *path, const uint8_t *bytes, size_t length, char *error, size_t error_size) {
    *elf = (Elf){ .bytes = bytes, .length = length };
    if (path) {
        struct stat about;
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) { snprintf(error, error_size, "%s", strerror(errno)); return false; }
        bool fine = fstat(fd, &about) == 0 && S_ISREG(about.st_mode);
        if (fine && about.st_size > 0) {
            elf->length = (size_t)about.st_size;
            elf->mapped = mmap(NULL, elf->length, PROT_READ, MAP_PRIVATE, fd, 0);
            if (elf->mapped == MAP_FAILED) { snprintf(error, error_size, "%s", strerror(errno)); close(fd); elf->mapped = NULL; return false; }
            elf->bytes = elf->mapped;
        }
        close(fd);
        if (!fine) { snprintf(error, error_size, S_ISDIR(about.st_mode) ? "this is a folder" : "this isn't an ordinary file"); return false; }
    }
    bool is_elf = elf->length >= 52 && memcmp(elf->bytes, ELFMAG, SELFMAG) == 0;
    if (!is_elf || elf->bytes[4] < 1 || elf->bytes[4] > 2 || elf->bytes[5] < 1 || elf->bytes[5] > 2) {
        snprintf(error, error_size, "this isn't an ELF file (those are the programs, libraries and .o files of Linux)");
        if (elf->mapped) munmap(elf->mapped, elf->length);
        return false;
    }
    elf->wide = elf->bytes[4] == ELFCLASS64;
    elf->big = elf->bytes[5] == ELFDATA2MSB;
    elf->type = number_at(elf, 16, 2);
    elf->machine = number_at(elf, 18, 2);
    elf->entry = word_at(elf, 24);
    elf->flags = number_at(elf, elf->wide ? 48 : 36, 4);
    read_sections(elf);
    read_parts(elf);
    read_symbols(elf);
    read_slots(elf);
    read_stubs(elf);
    return true;
}

/* ---------- What it says ---------- */

/* As disassemble calls them, if it knows them */
static const char *processor_name(const Elf *elf, char *buffer, size_t size) {
    static const struct { unsigned machine; const char *name; } NAMES[] = {
        { EM_X86_64, "x86-64" }, { EM_386, "80386" }, { EM_AARCH64, "arm64" }, { EM_ARM, "arm" }, { EM_AVR, "avr" },
        { EM_MIPS, "mips" }, { EM_PPC, "powerpc" }, { EM_PPC64, "powerpc64" }, { 243, "riscv" }, { EM_SPARC, "sparc" },
        { EM_SPARCV9, "sparc64" }, { EM_68K, "68000" }, { EM_S390, "s390" }, { EM_SH, "superh" }, { 258, "loongarch" }, { 94, "xtensa" }, { 105, "msp430" },
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (NAMES[i].machine == elf->machine) { snprintf(buffer, size, "%s", NAMES[i].name); return buffer; }
    snprintf(buffer, size, "number %llu", (unsigned long long)elf->machine);
    return buffer;
}

/* The program that loads this one, usually ld-linux. */
static const char *interpreter(const Elf *elf) {
    for (size_t i = 0; i < elf->part_count; i++) if (elf->parts[i].type == PT_INTERP) return name_at(elf, elf->parts[i].offset);
    return "";
}

/* Programs of today can be loaded anywhere, and look the same as libraries. A flag tells them apart; older ones don't have it. */
static const char *kind_name(const Elf *elf) {
    switch (elf->type) {
        case ET_REL:  return "object";
        case ET_EXEC: return "program";
        case ET_CORE: return "core";
        case ET_DYN:  return dynamic_value(elf, 0x6ffffffb) & 0x08000000 ? "program" : dynamic_value(elf, DT_SONAME) || !*interpreter(elf) ? "library" : "program";
        default:      return "unknown";
    }
}

/* "rx" and the like: what's allowed with this memory.
 * The buffer needs room for 4: three letters and the 0. */
static void flags_text(uint64_t flags, bool of_section, char *buffer) {   /* "rx", as ls writes it */
    bool read = of_section ? flags & SHF_ALLOC : flags & PF_R, write = of_section ? flags & SHF_WRITE : flags & PF_W, run = of_section ? flags & SHF_EXECINSTR : flags & PF_X;
    snprintf(buffer, 4, "%s%s%s", read ? "r" : "", write ? "w" : "", run ? "x" : "");
}

/* Is it a function that's in this file? */
static bool is_code_symbol(const Symbol *symbol) { return symbol->kind == SYMBOL_FUNCTION && !symbol->imported; }

/* processor is a constant ("thumb") or the address of processor_text in this same struct. So a Function is always handed over by its
 * address: in a copy, processor would still point into the first one. */
typedef struct { const char *name, *processor; char processor_text[32]; uint64_t address, offset, size, section; } Function;

/* The code at an address: a function that covers it, or from there on up to the next name. */
static bool function_at(const Elf *elf, uint64_t address, uint64_t section, const Symbol *symbol, Function *out, char *error, size_t error_size) {
    *out = (Function){ .name = symbol ? symbol->name : "", .address = address, .section = section };
    out->processor = processor_name(elf, out->processor_text, sizeof(out->processor_text));
    if (elf->machine == EM_ARM && (address & 1)) { out->address = address & ~1ull; out->processor = "thumb"; }   /* the lowest bit says it's Thumb */
    uint64_t room;
    if (!find_offset(elf, out->address, section, &out->offset, &room)) {
        snprintf(error, error_size, "there's nothing at address 0x%llx in this file", (unsigned long long)address);
        return false;
    }
    out->size = symbol ? symbol->size : 0;
    if (out->size == 0) {   /* the file doesn't say how long it is */
        out->size = MOST_WITHOUT_LENGTH;
        for (size_t i = 0; i < elf->symbol_count; i++) {
            const Symbol *next = &elf->symbols[i];
            if (next->imported || next->address <= out->address + 1 || (elf->type == ET_REL && next->section != section)) continue;
            if (next->address - out->address < out->size) out->size = next->address - out->address;
        }
        for (size_t i = 0; i < elf->section_count && elf->type != ET_REL; i++) {
            const Section *around = &elf->sections[i];
            if (!(around->flags & SHF_ALLOC) || out->address < around->address || out->address - around->address >= around->size) continue;
            if (around->address + around->size - out->address < out->size) out->size = around->address + around->size - out->address;
        }
    }
    if (out->size > room) out->size = room;
    return true;
}

/* Finds a function by its name. If it isn't there, the error says why, or names one that's close. */
static bool find_function(const Elf *elf, const char *name, Function *out, char *error, size_t error_size) {
    const Symbol *found = NULL;
    bool imported = false, any = false;
    for (size_t i = 0; i < elf->symbol_count; i++) {
        const Symbol *symbol = &elf->symbols[i];
        any |= is_code_symbol(symbol);
        if (strcmp(symbol->name, name) != 0) continue;
        if (symbol->imported) imported = true;
        else if (symbol->kind != SYMBOL_OBJECT && (!found || (found->kind != SYMBOL_FUNCTION && symbol->kind == SYMBOL_FUNCTION) || (found->local && !symbol->local))) found = symbol;
    }
    if (found) return function_at(elf, found->address, found->section, found, out, error, error_size);
    if (imported) snprintf(error, error_size, "%.100s isn't in this file: it comes from a library", name);
    else snprintf(error, error_size, "no function is called %.100s%s", name, any ? "" : " (strip took the names out of this file. An address works too: elf_info(file) has \"entry\", where it starts)");
    return false;
}

/* The function called "name" (a text), or the one at the address "which" (a number). False: the error says why not. */
static bool resolve_function(const Elf *elf, int64_t which, Function *out, char *error, size_t error_size) {
    if (rt_is_text(which)) return find_function(elf, (const char *)(uintptr_t)which, out, error, error_size);
    const Symbol *around = NULL;
    for (size_t i = 0; i < elf->symbol_count && elf->type != ET_REL; i++)
        if (is_code_symbol(&elf->symbols[i]) && (elf->symbols[i].address == (uint64_t)which || (uint64_t)which - elf->symbols[i].address < elf->symbols[i].size)) { around = &elf->symbols[i]; break; }
    uint64_t section = 0;
    while (elf->type == ET_REL && section < elf->section_count && !(elf->sections[section].flags & SHF_EXECINSTR)) section++;   /* a .o file: in its first code */
    return function_at(elf, around ? around->address : (uint64_t)which, around ? around->section : section, around, out, error, error_size);
}

/* ---------- For programs ---------- */

/* Opens what a program gave: a path, or a binary with the whole file. */
static bool open_value(Runtime *rt, void *caller, const char *who, int64_t file, Elf *elf) {
    char error[256];
    size_t length = 0;
    if (!rt_is_text(file)) { rt_error(rt, caller, "%s takes the path of a file, like \"/bin/ls\", or a binary from read_file", who); return false; }
    const char *text = (const char *)(uintptr_t)file;
    bool is_content = rt_known_bytes(file, &length);
    if (elf_open(elf, is_content ? NULL : text, (const uint8_t *)text, length, error, sizeof(error))) return true;
    if (is_content) rt_error(rt, caller, "%s: %s", who, error);
    else rt_error(rt, caller, "%s(\"%.200s\"): %s", who, text, error);
    return false;
}

/* elf_info(file): what the file is, as a map. */
int64_t rt_builtin_elf_info(Runtime *rt, int64_t file) {
    Elf elf;
    char text[40];
    if (!open_value(rt, CALLER, "elf_info", file, &elf)) return 0;
    int64_t map = rt_map_new(), libraries = rt_list_new(), sections = rt_list_new(), parts = rt_list_new();
    rt_map_put(rt, map, "kind", rt_literal(kind_name(&elf)));
    rt_map_put(rt, map, "processor", rt_new_text(processor_name(&elf, text, sizeof(text))));
    rt_map_put(rt, map, "bits", elf.wide ? 64 : 32);
    rt_map_put(rt, map, "byte_order", rt_literal(elf.big ? "big" : "little"));
    rt_map_put(rt, map, "entry", (int64_t)elf.entry);
    rt_map_put(rt, map, "interpreter", rt_new_text(interpreter(&elf)));
    size_t index = 0;
    uint64_t tag, value;
    while (next_dynamic(&elf, &index, &tag, &value)) if (tag == DT_NEEDED) rt_builtin_list_add(rt, libraries, rt_new_text(dynamic_text(&elf, value)));
    rt_map_put(rt, map, "libraries", libraries);
    for (size_t i = 1; i < elf.section_count; i++) {
        const Section *section = &elf.sections[i];
        int64_t one = rt_map_new();
        rt_map_put(rt, one, "name", rt_new_text(section->name));
        rt_map_put(rt, one, "address", (int64_t)section->address);
        rt_map_put(rt, one, "offset", (int64_t)section->offset);
        rt_map_put(rt, one, "size", (int64_t)section->size);
        flags_text(section->flags, true, text);
        rt_map_put(rt, one, "flags", rt_new_text(text));
        rt_builtin_list_add(rt, sections, one);
    }
    rt_map_put(rt, map, "sections", sections);
    for (size_t i = 0; i < elf.part_count; i++) {
        const Part *part = &elf.parts[i];
        if (part->type != PT_LOAD) continue;
        int64_t one = rt_map_new();
        rt_map_put(rt, one, "address", (int64_t)part->address);
        rt_map_put(rt, one, "offset", (int64_t)part->offset);
        rt_map_put(rt, one, "size", (int64_t)part->size);
        rt_map_put(rt, one, "file_size", (int64_t)part->file_size);
        flags_text(part->flags, false, text);
        rt_map_put(rt, one, "flags", rt_new_text(text));
        rt_builtin_list_add(rt, parts, one);
    }
    rt_map_put(rt, map, "segments", parts);
    elf_close(&elf);
    return map;
}

static const char *const SYMBOL_KINDS[] = { "function", "object", "other" };

/* elf_symbols(file): its functions and variables, as a list of maps. */
int64_t rt_builtin_elf_symbols(Runtime *rt, int64_t file) {
    Elf elf;
    if (!open_value(rt, CALLER, "elf_symbols", file, &elf)) return 0;
    int64_t list = rt_list_new();
    for (size_t i = 0; i < elf.symbol_count && !rt_stop_wanted(); i++) {
        const Symbol *symbol = &elf.symbols[i];
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "name", rt_new_text(symbol->name));
        rt_map_put(rt, map, "address", (int64_t)symbol->address);
        rt_map_put(rt, map, "size", (int64_t)symbol->size);
        rt_map_put(rt, map, "kind", rt_literal(SYMBOL_KINDS[symbol->kind]));
        rt_map_put(rt, map, "imported", symbol->imported);
        rt_builtin_list_add(rt, list, map);
    }
    elf_close(&elf);
    return list;
}

/* elf_function(file, name): the machine code of one function, as a binary. */
int64_t rt_builtin_elf_function(Runtime *rt, int64_t file, int64_t which) {
    Elf elf;
    Function function;
    char error[300];
    if (!open_value(rt, CALLER, "elf_function", file, &elf)) return 0;
    bool found = resolve_function(&elf, which, &function, error, sizeof(error));
    int64_t map = 0;
    if (found) {
        char *code = rt_take_memory(function.size + 1);
        memcpy(code, elf.bytes + function.offset, function.size);
        code[function.size] = '\0';
        map = rt_map_new();
        rt_map_put(rt, map, "name", rt_new_text(function.name));
        rt_map_put(rt, map, "processor", rt_new_text(function.processor));
        rt_map_put(rt, map, "address", (int64_t)function.address);
        rt_map_put(rt, map, "offset", (int64_t)function.offset);
        rt_map_put(rt, map, "size", (int64_t)function.size);
        rt_map_put(rt, map, "code", rt_hand_out(code, HANDED_BYTES, function.size));
    }
    elf_close(&elf);
    if (!found) rt_error(rt, CALLER, "elf_function: %s", error);
    return map;
}

/* Reads a whole small file (like /proc/PID/maps, which has no size) into new memory, ending it with a 0. NULL: the error
 * tells what went wrong, without the path. */
static char *read_whole(const char *path, char *error, size_t error_size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { snprintf(error, error_size, "%s", strerror(errno)); return NULL; }
    size_t size = 0, room = 1 << 16;
    char *text = malloc(room);
    if (!text) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    for (;;) {
        if (size + 4096 >= room) { room *= 2; char *bigger = realloc(text, room); if (!bigger) { fprintf(stderr, "edit: out of memory\n"); exit(1); } text = bigger; }
        ssize_t got = read(fd, text + size, room - size - 1);
        if (got < 0) { snprintf(error, error_size, "%s", strerror(errno)); free(text); close(fd); return NULL; }
        if (got == 0) break;
        size += (size_t)got;
    }
    close(fd);
    text[size] = '\0';
    return text;
}

/* Where a function of a file sits in the memory of a running program. /proc/PID/maps names each file the program loaded and
 * where (start-end perms offset ... path): the byte at file offset "off" is at start + (off - map_offset) of the mapping
 * that holds it. It goes by the offset in the file, so it's the same for a program that's always at one address and one
 * that can be loaded anywhere. Only the maps and the file are read; reading or changing the memory is a step you take
 * yourself, with open on /proc/PID/mem, so it's plain what reaches into the program. */
int64_t rt_builtin_live_function(Runtime *rt, int64_t pid, int64_t file, int64_t which) {
    Elf elf;
    Function function;
    char error[300];
    size_t length = 0;
    if (!rt_is_text(file) || rt_known_bytes(file, &length)) {
        rt_error(rt, CALLER, "live_function takes the path of the file the program runs, like \"/bin/ls\", not its bytes");
        return 0;
    }
    const char *path = (const char *)(uintptr_t)file;
    if (!open_value(rt, CALLER, "live_function", file, &elf)) return 0;
    /* 1. Where is the function in the file? */
    bool found = resolve_function(&elf, which, &function, error, sizeof(error));
    char name[256] = "", processor[32] = "";
    uint64_t file_offset = 0, size = 0;
    if (found) {
        snprintf(name, sizeof(name), "%s", function.name);
        snprintf(processor, sizeof(processor), "%s", function.processor);
        file_offset = function.offset;
        size = function.size;
    }
    char real[PATH_MAX];
    char want[PATH_MAX];
    snprintf(want, sizeof(want), "%s", realpath(path, real) ? real : path);
    elf_close(&elf);
    if (!found) { rt_error(rt, CALLER, "live_function: %s", error); return 0; }

    /* 2. Which part of the file is where in the memory of the program? Linux tells it in /proc/PID/maps, one line for each part. */
    char maps_path[64];
    snprintf(maps_path, sizeof(maps_path), "/proc/%lld/maps", (long long)pid);
    char *maps = read_whole(maps_path, error, sizeof(error));
    if (!maps) { rt_error(rt, CALLER, "live_function: can't read %s (%s)", maps_path, error); return 0; }

    uint64_t live = 0;
    bool mapped = false, in_file = false;
    /* 3. Find the part that can run and has the function in it. Its place in memory is as far from the start of that part as it is in the
     * file. */
    for (char *line = maps; *line;) {
        char *stop_at = line + strcspn(line, "\n");
        char saved = *stop_at;
        *stop_at = '\0';
        /* unsigned long, because that's what %lx in sscanf writes. It has 64 bits on the systems that edit runs on */
        unsigned long start = 0, stop = 0, off = 0;
        char perms[8] = "";
        int after = 0;
        if (sscanf(line, "%lx-%lx %7s %lx %*x:%*x %*u %n", &start, &stop, perms, &off, &after) >= 4 && after > 0) {
            char *mapped_name = line + after;
            mapped_name += strspn(mapped_name, " \t");
            size_t name_length = strlen(mapped_name);
            if (name_length > 10 && strcmp(mapped_name + name_length - 10, " (deleted)") == 0) mapped_name[name_length - 10] = '\0';
            if (strcmp(mapped_name, want) == 0) {
                in_file = true;
                if (strchr(perms, 'x') && file_offset >= off && file_offset - off < stop - start) { live = start + (file_offset - off); mapped = true; }
            }
        }
        *stop_at = saved;
        line = saved ? stop_at + 1 : stop_at;
    }
    free(maps);
    if (!mapped) {
        if (in_file) rt_error(rt, CALLER, "live_function: %.180s runs in process %lld, but %.80s isn't in the part of it that's loaded to run", want, (long long)pid, name);
        else rt_error(rt, CALLER, "live_function: process %lld isn't running %.180s (its /proc/%lld/maps doesn't name that file)", (long long)pid, want, (long long)pid);
        return 0;
    }
    /* 4. The answer */
    int64_t map = rt_map_new();
    rt_map_put(rt, map, "name", rt_new_text(name));
    rt_map_put(rt, map, "processor", rt_new_text(processor));
    rt_map_put(rt, map, "address", (int64_t)live);
    rt_map_put(rt, map, "size", (int64_t)size);
    rt_map_put(rt, map, "offset", (int64_t)file_offset);
    rt_map_put(rt, map, "pid", pid);
    return map;
}

/* ---------- For the prompt ---------- */

/* What note_address has to know. It gets there as the void *context of a NoteMaker (disassemble.h). */
typedef struct { const Elf *elf; const Function *function; } Noting;

/* What's at the address that an instruction goes to or uses: a name, or the text that's there */
static void note_address(void *context, const Instruction *now, uint64_t address, char *note, size_t size) {
    const Elf *elf = ((const Noting *)context)->elf;
    const Function *function = ((const Noting *)context)->function;
    if (elf->type == ET_REL) {   /* its addresses are still 0: the linker fills them in */
        const char *name = slot_name(elf, now->address, function->section, now->left < 4 ? now->left : now->bytes[0] == 0xe8 || now->bytes[0] == 0xe9 ? 5 : 4);
        if (name) snprintf(note, size, "%.150s", name);
        return;
    }
    if (address == 0) return;
    if (address >= function->address && address - function->address < function->size) {
        if (now->flow == FLOW_CALL && address == function->address) snprintf(note, size, "%.150s, itself", function->name);
        return;
    }
    for (size_t i = 0; i < elf->stub_count; i++) if (elf->stubs[i].address == address) { snprintf(note, size, "%.150s", elf->stubs[i].name); return; }
    const char *slot = slot_name(elf, address, 0, 1);
    if (slot) { snprintf(note, size, "%.150s", slot); return; }
    size_t low = 0, high = 0;
    while (high < elf->symbol_count && !elf->symbols[high].imported) high++;
    size_t own = high;
    while (low < high) { size_t middle = (low + high) / 2; if (elf->symbols[middle].address <= address) low = middle + 1; else high = middle; }
    for (size_t back = 0; back < 16 && low > back && low - back <= own; back++) {
        const Symbol *symbol = &elf->symbols[low - 1 - back];
        uint64_t behind = address - (elf->machine == EM_ARM ? symbol->address & ~1ull : symbol->address);
        if (behind == 0) { snprintf(note, size, "%.150s", symbol->name); return; }
        if (behind < symbol->size) { snprintf(note, size, "%.150s+0x%llx", symbol->name, (unsigned long long)behind); return; }
    }
    for (size_t i = 0; i < elf->section_count; i++) {
        const Section *section = &elf->sections[i];
        if (!(section->flags & SHF_ALLOC) || (section->flags & (SHF_EXECINSTR | SHF_WRITE)) || address < section->address || address - section->address >= section->size) continue;
        const char *text = name_at(elf, section->offset + (address - section->address));
        size_t letters = 0;
        while ((text[letters] >= 0x20 && text[letters] < 0x7f) || text[letters] == '\n' || text[letters] == '\t') letters++;
        if (letters < 2 || text[letters]) return;
        size_t used = (size_t)snprintf(note, size, "\"");
        for (size_t c = 0; c < letters && c < 50 && used + 8 < size; c++) used += (size_t)snprintf(note + used, size - used, text[c] == '\n' ? "\\n" : text[c] == '\t' ? "\\t" : "%c", text[c]);
        snprintf(note + used, size - used, letters > 50 ? "...\"" : "\"");
        return;
    }
}

/* What a section is for, in plain words. */
static const char *section_meaning(const Section *section) {
    static const struct { const char *name, *text; } MEANINGS[] = {
        { ".text", "the machine code" }, { ".rodata", "constants, like texts" }, { ".data", "variables with a value at the start" },
        { ".bss", "variables that start as 0 (not in the file)" }, { ".plt", "jumps to functions of libraries" }, { ".plt.got", "jumps to functions of libraries" },
        { ".plt.sec", "jumps to functions of libraries" }, { ".got", "addresses, filled in when it's loaded" }, { ".got.plt", "addresses of library functions" },
        { ".symtab", "names of functions and variables" }, { ".strtab", "the letters of those names" }, { ".dynsym", "names shared with other files" },
        { ".dynstr", "the letters of the shared names" }, { ".shstrtab", "the names of the sections" }, { ".dynamic", "what the loader has to know" },
        { ".interp", "the program that loads it" }, { ".init", "code that runs first" }, { ".fini", "code that runs last" },
        { ".init_array", "functions that run before main" }, { ".fini_array", "functions that run after main" }, { ".comment", "which compiler made it" },
        { ".eh_frame", "how to go back from each function" }, { ".eh_frame_hdr", "a sorted list for .eh_frame" }, { ".gnu.hash", "to find a shared name fast" }, { ".hash", "to find a shared name fast" },
        { ".gnu.version", "versions of the shared names" }, { ".gnu.version_r", "versions it needs" }, { ".data.rel.ro", "constants with addresses in them" }, { ".tdata", "variables of each thread" }, { ".tbss", "variables of each thread that start as 0" },
    };
    for (size_t i = 0; i < sizeof(MEANINGS) / sizeof(MEANINGS[0]); i++) if (strcmp(MEANINGS[i].name, section->name) == 0) return MEANINGS[i].text;
    if (section->type == SHT_RELA || section->type == SHT_REL) return "where addresses get filled in";
    if (strncmp(section->name, ".debug", 6) == 0) return "for a debugger: lines, variables, types";
    if (section->type == SHT_NOTE) return "a note";
    if (section->flags & SHF_EXECINSTR) return "machine code";
    return "";
}

/* :elf FILE at the prompt. */
static void show_summary(const Elf *elf, const char *path) {
    static const char *const HEADS[] = { "What", "This file" }, *const SECTION_HEADS[] = { "Section", "Address", "In the file", "Size", "What it's for" };
    char text[1000];
    Table table = { 0 };
    size_t functions = 0, imported = 0, used = 0, index = 0;
    for (size_t i = 0; i < elf->symbol_count; i++) { functions += is_code_symbol(&elf->symbols[i]); imported += elf->symbols[i].imported; }
#define ROW(what, ...) (table_add(&table, "%s", what), table_add(&table, __VA_ARGS__))
    ROW("File", "%s, %zu bytes", path, elf->length);
    ROW("Kind", "%s%s", kind_name(elf), elf->type == ET_EXEC ? ", always at the same address" : elf->type == ET_DYN ? ", can be loaded anywhere" : elf->type == ET_REL ? ", not linked yet" : "");
    char processor[32];
    ROW("Processor", "%s, %d bits, the %s byte first", processor_name(elf, processor, sizeof(processor)), elf->wide ? 64 : 32, elf->big ? "highest" : "lowest");
    if (elf->entry) ROW("Starts at", "0x%llx", (unsigned long long)elf->entry);
    if (*interpreter(elf)) ROW("Loaded by", "%s", interpreter(elf));
    uint64_t tag, value;
    text[0] = '\0';
    while (next_dynamic(elf, &index, &tag, &value) && used < sizeof(text) - 100) if (tag == DT_NEEDED) used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%.90s", used ? ", " : "", dynamic_text(elf, value));
    if (used) ROW("Libraries", "%s", text);
    if (functions || imported) ROW("Functions", "%zu of its own, and %zu names from libraries", functions, imported);
    else ROW("Functions", "strip took the names out");
#undef ROW
    table_print(HEADS, 2, &table);
    table_free(&table);
    for (size_t i = 1; i < elf->section_count; i++) {
        const Section *section = &elf->sections[i];
        table_add(&table, "%s", section->name);
        if (section->flags & SHF_ALLOC) table_add(&table, "0x%llx", (unsigned long long)section->address); else table_add(&table, "-");
        table_add(&table, "0x%llx", (unsigned long long)section->offset);
        table_add(&table, "%llu", (unsigned long long)section->size);
        table_add(&table, "%s", section_meaning(section));
    }
    if (table.count) { putchar('\n'); table_print(SECTION_HEADS, 5, &table); }
    table_free(&table);
    printf("%s(:elf FILE functions lists them, :elf FILE NAME shows the code of one; elf_info gives this to a program)%s\n", color(COLOR_INFO), color_end());
}

/* The names with this in them, or with NULL all functions */
static size_t show_symbols(const Elf *elf, const char *part) {
    static const char *const HEADS[] = { "Address", "Size", "Kind", "Name" };
    Table table = { 0 };
    for (size_t i = 0; i < elf->symbol_count && !rt_stop_wanted(); i++) {
        const Symbol *symbol = &elf->symbols[i];
        if (part ? !strcasestr(symbol->name, part) : !is_code_symbol(symbol)) continue;
        if (symbol->address || !symbol->imported) table_add(&table, "0x%llx", (unsigned long long)symbol->address); else table_add(&table, "-");
        table_add(&table, "%llu", (unsigned long long)symbol->size);
        table_add(&table, "%s", symbol->imported ? "from a library" : SYMBOL_KINDS[symbol->kind]);
        table_add(&table, "%s", symbol->name);
    }
    size_t count = table.count / 4;
    if (count) table_print(HEADS, 4, &table);
    table_free(&table);
    return count;
}

/* :elf FILE, :elf FILE functions, :elf FILE NAME, :elf FILE 0x1139. False: the error has what went wrong. */
bool show_elf(const char *path, const char *what, char *error, size_t error_size) {
    Elf elf;
    Function function;
    char full[4096], why[300];
    snprintf(full, sizeof(full), "%s", path);
    const char *folders = getenv("PATH");
    if (!strchr(path, '/') && access(path, F_OK) != 0) {   /* ":elf ls": the program ls, as the shell finds it */
        for (const char *at = folders; at && *at; at += strcspn(at, ":"), at += *at == ':') {
            snprintf(full, sizeof(full), "%.*s/%s", (int)strcspn(at, ":"), at, path);
            if (access(full, X_OK) == 0) break;
            snprintf(full, sizeof(full), "%s", path);
        }
    }
    if (!elf_open(&elf, full, NULL, 0, why, sizeof(why))) { snprintf(error, error_size, "%.200s: %s", full, why); return false; }
    bool ok = true, is_address = strncmp(what, "0x", 2) == 0;
    if (!*what) show_summary(&elf, full);
    else if (strcmp(what, "functions") == 0) {
        ok = show_symbols(&elf, NULL) > 0;
        if (!ok) snprintf(error, error_size, "%.200s: strip took the names of its functions out. :elf FILE 0x%llx shows the code where it starts", full, (unsigned long long)elf.entry);
    } else if (is_address ? function_at(&elf, strtoull(what, NULL, 16), 0, NULL, &function, why, sizeof(why)) : find_function(&elf, what, &function, why, sizeof(why))) {
        printf("%s--- %s [%s%s%s, %llu bytes @ 0x%llx, in the file at 0x%llx] ---%s\n", color(COLOR_INFO), function.processor, function.name, *function.name ? " in " : "", full,
               (unsigned long long)function.size, (unsigned long long)function.address, (unsigned long long)function.offset, color_end());
        Noting noting = { &elf, &function };
        if (!disassemble_with_notes(function.processor, elf.bytes + function.offset, function.size, function.address, note_address, &noting)) {
            snprintf(error, error_size, "edit can't read the code of this processor yet (:help disassemble has those it knows)");
            ok = false;
        }
    } else if (!is_address && show_symbols(&elf, what) > 0) {
        printf("%s(no function in it is called %s; these names have that in them)%s\n", color(COLOR_INFO), what, color_end());
    } else {
        snprintf(error, error_size, "%.200s: %s", full, why);
        ok = false;
    }
    fflush(stdout);
    elf_close(&elf);
    return ok;
}
