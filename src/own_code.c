/* edit's own functions are written in C, and the C compiler made machine code of them. This file finds that code in the
 * running program and shows it. Nothing is stored for it when edit is built:
 *
 * - Where a function starts is in the table of builtins.c.
 * - How long it is, is in the program's list for unwinding (.eh_frame), which is there even when the names were stripped.
 * - Names of what it calls come from the program file (.symtab), if they're there, and from the list of what it takes from
 *   the C library. Without a name the address is shown.
 *
 * This file, own_code.c, is used by prompt.c and runtime.c. What they use is declared in own_code.h. */
#include "own_code.h"
#include "colors.h"
#include "disassemble.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- The program in memory ---------- */

/* What's only calculated with is a uintptr_t, and what's read is a pointer. ElfW(Dyn) is Elf64_Dyn on a 64-bit system and Elf32_Dyn on a
 * 32-bit one. */
typedef struct {
    uintptr_t      inside;   /* in: an address in the program */
    uintptr_t      base;
    const uint8_t *frames;   /* the sorted list of its functions: .eh_frame_hdr */
    size_t         frames_size;
    const ElfW(Dyn)  *dynamic;
    const ElfW(Phdr) *parts;
    int            part_count;
} OwnFile;

/* Linux calls this for every file in memory (the program, and each library). It looks for the one that this function itself is in.
 * dl_iterate_phdr decides what this function looks like: an int as its answer (1: stop looking), and a void * for whatever the caller wants
 * to get to it, here an OwnFile. */
static int find_image(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    OwnFile *image = data;
    bool here = false;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *part = &info->dlpi_phdr[i];
        /* one comparison for "not before the start, and not after the end". These numbers have no sign: before the start, the difference
         * isn't negative but very big */
        if (part->p_type == PT_LOAD && image->inside - (info->dlpi_addr + part->p_vaddr) < part->p_memsz) here = true;
    }
    if (!here) return 0;
    image->base = info->dlpi_addr;
    image->parts = info->dlpi_phdr;
    image->part_count = info->dlpi_phnum;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *part = &info->dlpi_phdr[i];
        if (part->p_type == PT_GNU_EH_FRAME) { image->frames = (const uint8_t *)(image->base + part->p_vaddr); image->frames_size = part->p_memsz; }
        if (part->p_type == PT_DYNAMIC) image->dynamic = (const ElfW(Dyn) *)(image->base + part->p_vaddr);
    }
    return 1;
}

/* Where this program is in memory. Found once, then kept. */
static const OwnFile *the_image(void) {
    static OwnFile image;
    if (!image.inside) {
        image.inside = (uintptr_t)the_image;
        dl_iterate_phdr(find_image, &image);
    }
    return &image;
}

/* Reads 4 bytes as a number, wherever they are.
 * With a sign, because most of them are distances, and those can go backwards. memcpy and not *(int32_t *)place, because C only allows that
 * at a multiple of 4. For the compiler it's one load all the same. */
static int32_t number_at(const uint8_t *place) { int32_t number; memcpy(&number, place, sizeof(number)); return number; }

/* The bytes a function has, or 0. Each entry of the list is two distances from the list itself: to the function, and to what
 * is known about it: its own length, whose it is, the function again (as a distance from there) and the function's length. */
static size_t function_length(uintptr_t address) {
    const OwnFile *image = the_image();
    const uint8_t *frames = image->frames;
    if (!frames || image->frames_size < 12 || frames[0] != 1 || frames[2] != 0x03 || frames[3] != 0x3b) return 0;
    size_t low = 0, high = (uint32_t)number_at(frames + 8);
    if (high > (image->frames_size - 12) / 8) return 0;
    while (low < high) {
        size_t middle = (low + high) / 2;
        const uint8_t *entry = frames + 12 + middle * 8;
        /* first as wide as an address and with its sign (intptr_t), then without: -16 becomes the big number that a sum goes around with */
        uintptr_t start = (uintptr_t)frames + (uintptr_t)(intptr_t)number_at(entry);
        if (start == address) {
            const uint8_t *about = frames + number_at(entry + 4);
            bool same = (uintptr_t)about + 8 + (uintptr_t)(intptr_t)number_at(about + 8) == address;
            return same ? (uint32_t)number_at(about + 12) : 0;
        }
        if (start < address) low = middle + 1; else high = middle;
    }
    return 0;
}

/* ---------- Names ---------- */

/* What the program takes from a library through this slot of its list of addresses: "printf" */
static const char *slot_name(uintptr_t slot) {
    const OwnFile *image = the_image();
    const ElfW(Rela) *lists[2] = { NULL, NULL };
    size_t sizes[2] = { 0, 0 };
    const ElfW(Sym) *symbols = NULL;
    const char *names = NULL;
    for (const ElfW(Dyn) *entry = image->dynamic; entry && entry->d_tag != DT_NULL; entry++) {
        uintptr_t place = entry->d_un.d_ptr < image->base ? image->base + entry->d_un.d_ptr : entry->d_un.d_ptr;   /* Android leaves the distance there */
        switch (entry->d_tag) {
            case DT_JMPREL:   lists[0] = (const ElfW(Rela) *)place; break;
            case DT_PLTRELSZ: sizes[0] = entry->d_un.d_val; break;
            case DT_RELA:     lists[1] = (const ElfW(Rela) *)place; break;
            case DT_RELASZ:   sizes[1] = entry->d_un.d_val; break;
            case DT_SYMTAB:   symbols = (const ElfW(Sym) *)place; break;
            case DT_STRTAB:   names = (const char *)place; break;
            default: break;
        }
    }
    if (!symbols || !names) return NULL;
    for (int k = 0; k < 2; k++) {
        for (size_t i = 0; lists[k] && i < sizes[k] / sizeof(ElfW(Rela)); i++) {
            size_t symbol = ELF64_R_SYM(lists[k][i].r_info);
            if (image->base + lists[k][i].r_offset == slot && symbol) return names + symbols[symbol].st_name;
        }
    }
    return NULL;
}

/* The program's own list of names. It's only in the file, not in memory, and "strip" takes it away. */
typedef struct { const ElfW(Sym) *symbols; size_t count; const char *names; size_t names_size; } Symbols;

/* The names in this file, if it's the program that's running: then it has own_code_find where it really is */
static bool read_symbols(const char *path, Symbols *found) {
    int file = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    struct stat about;
    if (file < 0) return false;
    size_t size = fstat(file, &about) == 0 && S_ISREG(about.st_mode) && about.st_size > 0 ? (size_t)about.st_size : 0;
    const uint8_t *bytes = size > sizeof(ElfW(Ehdr)) ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, file, 0) : MAP_FAILED;
    close(file);
    if (bytes == MAP_FAILED) return false;
    const ElfW(Ehdr) *head = (const ElfW(Ehdr) *)bytes;
    bool fits = memcmp(head->e_ident, ELFMAG, SELFMAG) == 0 && head->e_ident[EI_CLASS] == ELFCLASS64 && head->e_shoff <= size && head->e_shoff % 8 == 0 && head->e_shnum <= (size - head->e_shoff) / sizeof(ElfW(Shdr));
    const ElfW(Shdr) *sections = (const ElfW(Shdr) *)(bytes + (fits ? head->e_shoff : 0));
    for (int i = 0; fits && i < head->e_shnum; i++) {
        const ElfW(Shdr) *list = &sections[i];
        if (list->sh_type != SHT_SYMTAB || list->sh_link >= head->e_shnum) continue;
        const ElfW(Shdr) *names = &sections[list->sh_link];
        if (list->sh_offset > size || list->sh_offset % 8 || list->sh_size > size - list->sh_offset || names->sh_offset > size || names->sh_size > size - names->sh_offset) continue;
        if (!names->sh_size || bytes[names->sh_offset + names->sh_size - 1]) continue;
        Symbols all = { (const ElfW(Sym) *)(bytes + list->sh_offset), list->sh_size / sizeof(ElfW(Sym)), (const char *)(bytes + names->sh_offset), names->sh_size };
        for (size_t k = 0; k < all.count; k++) {
            if (the_image()->base + all.symbols[k].st_value != (uintptr_t)own_code_find || all.symbols[k].st_name >= all.names_size) continue;
            if (strcmp(all.names + all.symbols[k].st_name, "own_code_find") != 0) continue;
            *found = all;
            return true;   /* the file stays mapped: the names are in it */
        }
    }
    munmap((void *)(uintptr_t)bytes, size);
    return false;
}

/* The names in the program file, read when they're needed first. */
static const Symbols *the_symbols(void) {
    /* static: the callers get the address of this one, and the file is only read the first time */
    static Symbols found;
    static bool looked;
    if (looked) return &found;
    looked = true;
    /* The path it was started with comes first, because melbox lets a program read that one. In Termux both of the others
     * can be Android's own program that starts programs; dladdr knows better. */
    Dl_info about;
    if (read_symbols((const char *)getauxval(AT_EXECFN), &found)) return &found;
    if (dladdr((const void *)(uintptr_t)own_code_find, &about) && read_symbols(about.dli_fname, &found)) return &found;
    read_symbols("/proc/self/exe", &found);
    return &found;
}

/* The name of the function at an address, or NULL. */
static const char *symbol_name(uintptr_t address) {
    const Symbols *all = the_symbols();
    uintptr_t base = the_image()->base;
    for (size_t i = 0; i < all->count; i++) {
        const ElfW(Sym) *symbol = &all->symbols[i];
        unsigned type = ELF64_ST_TYPE(symbol->st_info);
        if ((type == STT_FUNC || type == STT_OBJECT) && symbol->st_shndx != SHN_UNDEF && base + symbol->st_value == address && symbol->st_name < all->names_size) return all->names + symbol->st_name;
    }
    return NULL;
}

/* 1 if this address is in a part of the program that can be read: "how" are the PF_ flags it must have, "not" those it mustn't */
static bool in_the_program(uintptr_t address, size_t *left, unsigned how, unsigned not) {
    const OwnFile *image = the_image();
    for (int i = 0; i < image->part_count; i++) {
        const ElfW(Phdr) *part = &image->parts[i];
        uintptr_t from = image->base + part->p_vaddr;
        if (part->p_type != PT_LOAD || address - from >= part->p_filesz || (part->p_flags & how) != how || part->p_flags & not) continue;
        if (left) *left = from + part->p_filesz - address;
        return true;
    }
    return false;
}

/* C functions are called through a small jump in the program itself, which takes the address from a slot */
static const char *library_name(uintptr_t jump) {
    size_t left;
    if (!in_the_program(jump, &left, PF_R | PF_X, 0) || left < 16) return NULL;
    const uint8_t *code = (const uint8_t *)jump;
#if defined(__aarch64__)
    if ((uint32_t)number_at(code) == 0xd503245f) code += 4;   /* bti c */
    uint32_t page = (uint32_t)number_at(code), load = (uint32_t)number_at(code + 4);
    if ((page & 0x9f00001f) != 0x90000010 || (load & 0xffc003ff) != 0xf9400211) return NULL;   /* adrp x16, page; ldr x17, [x16, #n] */
    /* 19 bits with a sign. They're pushed up until their sign is the sign of all 64 bits (without a sign, or C doesn't define it), and come
     * down again as an int64_t, which copies the sign on the way: two places less, for the two bits that belong below them */
    int64_t distance = ((int64_t)((uint64_t)(page >> 5 & 0x7ffff) << 45) >> 43 | (page >> 29 & 3)) * 4096;
    return slot_name(((uintptr_t)code & ~(uintptr_t)4095) + (uintptr_t)distance + (load >> 10 & 0xfff) * 8);
#else
    if ((uint32_t)number_at(code) == 0xfa1e0ff3) code += 4;   /* endbr64 */
    if (code[0] == 0xf2) code++;
    if (code[0] != 0xff || code[1] != 0x25) return NULL;      /* jmp [rel slot] */
    return slot_name((uintptr_t)code + 6 + (uintptr_t)(intptr_t)number_at(code + 2));
#endif
}

typedef enum { GOES_THERE, USES_WHAT_IS_THERE, MAKES_THE_ADDRESS } Purpose;

/* "; printf" or "; \"a text\"" after an instruction, or nothing. Only an instruction that makes an address is shown with a
 * text: what the others read or write there is a number. */
static void add_note(char *text, size_t size, uintptr_t target, Purpose purpose) {
    size_t used = strlen(text), left;
    const char *name = symbol_name(target);
    if (!name) name = purpose == GOES_THERE ? library_name(target) : slot_name(target);
    if (name) { snprintf(text + used, size - used, "  ; %.*s", (int)strcspn(name, "@"), name); return; }   /* stdout@GLIBC_2.2.5 */
    if (purpose != MAKES_THE_ADDRESS || !in_the_program(target, &left, PF_R, PF_W | PF_X)) return;
    const char *letters = (const char *)target;
    char shown[48];
    size_t length = 0;
    bool whole = true;
    for (; left && *letters; letters++, left--) {
        bool newline = *letters == '\n', tab = *letters == '\t';
        if (!newline && !tab && (*letters < 0x20 || *letters >= 0x7f)) return;
        if (length >= 40) { whole = false; continue; }
        if (newline || tab) { shown[length++] = '\\'; shown[length++] = newline ? 'n' : 't'; }
        else shown[length++] = *letters;
    }
    if (!left || !length) return;
    snprintf(text + used, size - used, "  ; \"%.*s%s\"", (int)length, shown, whole ? "" : "...");
}

/* ---------- The functions ---------- */

/* All the ways to call it: ":range/1, :range/2, :range/3". The answer: how many. */
static int list_calls(const char *name, char *buffer, size_t size) {
    int count = 0;
    size_t used = 0;
    buffer[0] = '\0';
    for (size_t arguments = 0; arguments <= EDIT_MAX_ARGS; arguments++) {
        if (!find_builtin_call(name, arguments)) continue;
        if (used < size) used += (size_t)snprintf(buffer + used, size - used, "%s:%s/%zu", count ? ", " : "", name, arguments);
        count++;
    }
    return count;
}

/* The machine code of a builtin. If it can take different numbers of values, it's several functions, and name/count says which. */
OwnAnswer own_code_find(const char *name, OwnCode *own, char *error, size_t error_size) {
    /* static: own->builtin keeps its address after this function is left */
    static const Builtin PATCH = { "patch_hex", 3, true, (AnyFunction)rt_builtin_patch_byte, "rt_builtin_patch_byte" };   /* patch_byte and poke too: called for every byte */
    if (!name || !rt_could_be_address((int64_t)(uintptr_t)name) || rt_func_cell((int64_t)(uintptr_t)name)) return OWN_NOT;
    char base[EDIT_MAX_NAME], calls[160];
    const char *slash = strrchr(name, '/');
    bool exact = slash && slash[1] >= '0' && slash[1] <= '9' && !slash[2];
    size_t length = exact ? (size_t)(slash - name) : strlen(name);
    if (length >= sizeof(base)) return OWN_NOT;
    snprintf(base, sizeof(base), "%.*s", (int)length, name);
    if (!is_builtin_name(base)) return OWN_NOT;
    if (is_memory_name(base) || is_byte_swap_name(base)) {
        snprintf(error, error_size, "%s has no code of its own: edit puts its instruction right into the function that uses it, and inspect_asm of that function shows it", base);
        return OWN_UNCLEAR;
    }
    if (is_patch_name(base)) own->builtin = &PATCH;
    else {
        int count = list_calls(base, calls, sizeof(calls));
        if (!exact && count > 1) { snprintf(error, error_size, "more than one function is named %s: say which one (%s)", base, calls); return OWN_UNCLEAR; }
        own->builtin = exact ? find_builtin_call(base, (size_t)(slash[1] - '0')) : find_builtin(base);
    }
    if (exact && (!own->builtin || own->builtin->arity != slash[1] - '0')) {
        if (is_patch_name(base)) snprintf(calls, sizeof(calls), ":%s/3", base);
        snprintf(error, error_size, "unknown function :%s (there's %s)", name, calls);
        return OWN_UNCLEAR;
    }
    own->code = (const uint8_t *)(uintptr_t)own->builtin->function;
    own->length = function_length((uintptr_t)own->code);
    if (!own->length) {
        snprintf(error, error_size, "can't tell how long the machine code of %s is: this edit_lang was built without its list of functions (.eh_frame)", base);
        return OWN_UNCLEAR;
    }
    return OWN_FOUND;
}

#if defined(__aarch64__)
#define DECODE decode_arm64
#define SMALLEST 4
#else
#define DECODE decode_x86_64
#define SMALLEST 1
#endif

void own_code_instruction(const uint8_t *code, size_t left, char *text, size_t size) {
    Instruction now = { .bytes = code, .left = left, .address = (uintptr_t)code, .target = NO_TARGET };
    if (DECODE(&now)) snprintf(text, size, "%s", now.text);
    else snprintf(text, size, "(no instruction)");   /* ARM64: a number behind the function */
}

/* Shows that code, with the names of what it calls. */
void own_code_show(const OwnCode *own) {
    printf("%s--- " EDIT_MACHINE_NAME " [%s/%d, one of edit's own, in C: %s, %zu bytes @ %p] ---%s\n", color(COLOR_INFO), own->builtin->name, own->builtin->arity,
           own->builtin->label, own->length, (const void *)own->code, color_end());
    uintptr_t start = (uintptr_t)own->code;
#if defined(__aarch64__)
    uint64_t pages[32] = { 0 };
#endif
    for (size_t at = 0, length; at < own->length && !rt_stop_wanted(); at += length) {
        Instruction now = { .bytes = own->code + at, .left = own->length - at, .address = start + at, .target = NO_TARGET };
        char text[320];
        length = DECODE(&now);
        if (!length) { length = SMALLEST; now.text_length = 0; now.target = NO_TARGET; instruction_say(&now, SMALLEST == 4 ? ".word 0x%08x" : ".byte 0x%02x", SMALLEST == 4 ? (unsigned)number_at(now.bytes) : now.bytes[0]); }
        snprintf(text, sizeof(text), "%s", now.text);
        uintptr_t target = now.target == NO_TARGET ? 0 : (uintptr_t)now.target;
        Purpose purpose = now.flow != FLOW_DATA ? GOES_THERE : strncmp(text, "lea ", 4) == 0 ? MAKES_THE_ADDRESS : USES_WHAT_IS_THERE;
#if defined(__aarch64__)
        uintptr_t made = (uintptr_t)arm64_second_step(pages, &now);
        if (made) { target = made; purpose = now.bytes[3] == 0x91 ? MAKES_THE_ADDRESS : USES_WHAT_IS_THERE; }
        else if (purpose != GOES_THERE && (now.bytes[3] & 0x9f) == 0x90) target = 0;     /* only half of an address */
        else if (purpose != GOES_THERE && (now.bytes[3] & 0x9f) == 0x10) purpose = MAKES_THE_ADDRESS;   /* adr */
#endif
        char *shown = purpose == GOES_THERE && target - start < own->length ? strstr(text, " 0x") : NULL;
        for (char *next = shown; next; next = strstr(next + 1, " 0x")) shown = next;
        if (shown && now.target != NO_TARGET) snprintf(shown, sizeof(text) - (size_t)(shown - text), " +0x%zx", (size_t)(target - start));   /* a jump inside the function */
        else if (target) add_note(text, sizeof(text), target, purpose);
        printf("  %s+0x%03zx:%s ", color(COLOR_INFO), at, color_end());
        for (size_t k = 0; k < 10 || k < length; k++) { if (k < length) printf("%02x ", now.bytes[k]); else fputs("   ", stdout); }
        fputc(' ', stdout);
        show_instruction(stdout, text);
        fputc('\n', stdout);
    }
    fflush(stdout);
}
