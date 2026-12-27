/* disassemble, instructions and find_texts: reading programs of other machines. edit itself only makes and runs 64-bit
 * code for the machine it's on; here the code is just bytes, in a <<...>> or from read_file, and nothing of it is run. */
#include "edit.h"
#include "disassemble.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)

/* bits: how long an address is; step: how many bytes to go on after something that isn't an instruction */
typedef struct { const char *name, *what; size_t (*decode)(Instruction *out); int bits, step; } Processor;
static const Processor PROCESSORS[] = {
    { "6502",    "8-bit: Commodore 64, Apple II, NES",               decode_6502,    16, 1 },
    { "z80",     "8-bit: ZX Spectrum, MSX, CP/M",                    decode_z80,     16, 1 },
    { "gameboy", "8-bit: Game Boy",                                  decode_gameboy, 16, 1 },
    { "avr",     "8-bit: Arduino Uno and other ATmega chips",        decode_avr,     22, 2 },
    { "8086",    "16-bit: DOS, boot sectors, a BIOS",                decode_x86_16,  20, 1 },
    { "80386",   "32-bit: PCs from the 386 on",                      decode_x86_32,  32, 1 },
    { "x86-64",  "64-bit: PCs and servers of today",                 decode_x86_64,  48, 1 },
    { "arm",     "32-bit: Raspberry Pi 1, 2 and Zero", decode_arm,     32, 4 },
    { "thumb",   "32-bit ARM with short instructions",   decode_thumb,   32, 2 },
    { "arm64",   "64-bit ARM: phones, Raspberry Pi 3, 4 and 5",      decode_arm64,   48, 4 },
};
#define PROCESSOR_COUNT (sizeof(PROCESSORS) / sizeof(PROCESSORS[0]))

void instruction_say(Instruction *out, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(out->text + out->text_length, sizeof(out->text) - out->text_length, format, arguments);
    va_end(arguments);
    if (written > 0) out->text_length += (size_t)written;
    if (out->text_length >= sizeof(out->text)) out->text_length = sizeof(out->text) - 1;
}

/* What the three functions check before they start. NULL: there was a mistake, and rt_error has said it. */
static const Processor *check(Runtime *rt, void *caller, const char *who, int64_t code, int64_t name, int64_t address) {
    if (!rt_is_text(code)) {
        rt_error(rt, caller, "%s takes a binary, like <<0x01, 0x10, 0xa0, 0xe3>> or read_file(path); bytes_at(address, length) makes one from memory", who);
        return NULL;
    }
    const Processor *found = NULL;
    char names[160] = "";
    for (size_t i = 0; i < PROCESSOR_COUNT; i++) {
        if (rt_is_text(name) && strcmp((const char *)(uintptr_t)name, PROCESSORS[i].name) == 0) found = &PROCESSORS[i];
        snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s\"%s\"", i ? ", " : "", PROCESSORS[i].name);
    }
    if (!found) {
        if (rt_is_text(name)) rt_error(rt, caller, "%s doesn't know the processor \"%s\": it knows %s", who, (const char *)(uintptr_t)name, names);
        else rt_error(rt, caller, "%s takes the name of a processor as a text: %s", who, names);
        return NULL;
    }
    if (address < 0 || (uint64_t)address >> found->bits) {
        rt_error(rt, caller, "%s: a %s has addresses from 0 to 0x%llx", who, found->name, (1ULL << found->bits) - 1);
        return NULL;
    }
    return found;
}

/* Goes through the code from its start. Constants that an instruction before them loads aren't decoded: they're data. */
typedef struct {
    const Processor *processor;
    const uint8_t *bytes;
    size_t length, at;
    uint64_t start;       /* the address of bytes[0] */
    uint8_t *constants;   /* for each byte the size of the constant that starts there, or 0 */
    Instruction now;
    size_t now_length;
    bool is_constant;
} Walk;

static bool walk_next(Walk *walk) {
    walk->at += walk->now_length;
    if (walk->at >= walk->length || rt_stop_wanted()) return false;
    const Processor *processor = walk->processor;
    size_t left = walk->length - walk->at;
    walk->now = (Instruction){ .bytes = walk->bytes + walk->at, .left = left, .address = (walk->start + walk->at) & ((1ULL << processor->bits) - 1), .target = -1, .if_then = walk->now.if_then };
    Instruction *now = &walk->now;
    walk->is_constant = walk->constants[walk->at] != 0;
    if (walk->is_constant) {
        now->if_then = 0;
        uint64_t number = 0;
        size_t size = walk->constants[walk->at];
        for (size_t i = 0; i < size; i++) number |= (uint64_t)now->bytes[i] << (i * 8);
        instruction_say(now, "%s 0x%0*llx", size == 1 ? ".byte" : size == 2 ? ".half" : size == 4 ? ".word" : ".double", (int)size * 2, (unsigned long long)number);
        walk->now_length = size;
        return true;
    }
    walk->now_length = processor->decode(now);
    for (size_t i = 1; i < walk->now_length; i++) if (walk->constants[walk->at + i]) { walk->now_length = 0; break; }
    if (walk->now_length == 0) {   /* not an instruction: the bytes as they are */
        size_t step = (size_t)processor->step < left ? (size_t)processor->step : left;
        *now = (Instruction){ .bytes = now->bytes, .left = left, .address = now->address, .target = -1, .flow = FLOW_UNKNOWN };
        instruction_say(now, step == 4 ? ".word" : step == 2 ? ".half" : ".byte");
        if (step == 3) for (size_t i = 0; i < step; i++) instruction_say(now, "%s 0x%02x", i ? "," : "", now->bytes[i]);
        else {
            uint32_t number = 0;
            for (size_t i = 0; i < step; i++) number |= (uint32_t)now->bytes[i] << (i * 8);
            instruction_say(now, " 0x%0*x", (int)step * 2, number);
        }
        walk->now_length = step;
        return true;
    }
    if (now->flow == FLOW_DATA && now->data_size && now->target >= 0) {
        uint64_t place = (uint64_t)now->target - walk->start, size = (uint64_t)now->data_size;
        bool free_place = (uint64_t)now->target >= walk->start && place >= walk->at + walk->now_length && place + size <= walk->length;
        for (uint64_t i = 0; free_place && i < size; i++) if (walk->constants[place + i]) free_place = false;
        for (uint64_t i = 0; free_place && i < size; i += 8) walk->constants[place + i] = (uint8_t)(size < 8 ? size : 8);   /* 16 bytes, for a vector: two of 8 */
    }
    return true;
}

static Walk walk_start(const Processor *processor, int64_t code, int64_t address) {
    Walk walk = { .processor = processor, .bytes = (const uint8_t *)(uintptr_t)code, .length = rt_text_length((const char *)(uintptr_t)code), .start = (uint64_t)address };
    walk.constants = rt_take_memory(walk.length + 1);
    memset(walk.constants, 0, walk.length + 1);
    return walk;
}

/* What a load from the code itself gets: the number at now->target, if it's in these bytes */
static bool constant_of(const Walk *walk, uint64_t *number) {
    const Instruction *now = &walk->now;
    if (now->flow != FLOW_DATA || !now->data_size || now->data_size > 8 || now->target < 0 || (uint64_t)now->target < walk->start) return false;
    uint64_t place = (uint64_t)now->target - walk->start;
    if (place + (uint64_t)now->data_size > walk->length) return false;
    *number = 0;
    for (int i = 0; i < now->data_size; i++) *number |= (uint64_t)walk->bytes[place + (uint64_t)i] << (i * 8);
    return true;
}

static int64_t show_code(Runtime *rt, void *caller, int64_t code, int64_t name, int64_t address) {
    const Processor *processor = check(rt, caller, "disassemble", code, name, address);
    if (!processor) return 0;
    Walk walk = walk_start(processor, code, address);
    int digits = processor->bits <= 16 ? 4 : processor->bits <= 22 ? 5 : processor->bits <= 32 ? 8 : 12, room = processor->bits == 16 ? 4 : processor->step == 1 ? (processor->bits > 32 ? 10 : 7) : 4;
    int64_t count = 0;
    while (walk_next(&walk)) {
        const Instruction *now = &walk.now;
        printf("0x%0*llx: ", digits, (unsigned long long)now->address);
        for (size_t i = 0; i < walk.now_length || i < (size_t)room; i++) if (i < walk.now_length) printf("%02x ", now->bytes[i]); else printf("   ");
        uint64_t number;
        if (constant_of(&walk, &number)) printf(" %-30s ; 0x%llx\n", now->text, (unsigned long long)number);
        else if (now->flow == FLOW_DATA && processor->bits == 32 && strstr(now->text, "pc")) printf(" %-30s ; 0x%llx\n", now->text, (unsigned long long)now->target);
        else printf(" %s\n", now->text);
        if (!walk.is_constant && now->flow != FLOW_UNKNOWN) count++;
    }
    free(walk.constants);
    fflush(stdout);
    return count;
}

static int64_t literal(const char *word) {
    int64_t address = (int64_t)(uintptr_t)word;
    return rt_kind_of(address) == HANDED_LITERAL ? address : rt_hand_out((void *)(uintptr_t)word, HANDED_LITERAL, 0);
}
static void put_word(Runtime *rt, int64_t map, const char *key, int64_t value) { rt_builtin_map_set(rt, map, literal(key), value); }

static int64_t text_of(const char *text) {
    size_t length = strlen(text);
    char *copy = rt_take_memory(length + 1);
    memcpy(copy, text, length + 1);
    return rt_hand_out(copy, HANDED_TEXT, length);
}

static int64_t list_code(Runtime *rt, void *caller, int64_t code, int64_t name, int64_t address) {
    static const char *const FLOWS[] = { "next", "jump", "branch", "call", "return", "next", "stop", "unknown" };
    const Processor *processor = check(rt, caller, "instructions", code, name, address);
    if (!processor) return 0;
    int64_t list = rt_list_new();
    Walk walk = walk_start(processor, code, address);
    while (walk_next(&walk)) {
        const Instruction *now = &walk.now;
        int64_t map = rt_map_new();
        put_word(rt, map, "address", (int64_t)now->address);
        put_word(rt, map, "length", (int64_t)walk.now_length);
        put_word(rt, map, "text", text_of(now->text));
        put_word(rt, map, "flow", literal(walk.is_constant ? "constant" : FLOWS[now->flow]));
        if (now->target >= 0) put_word(rt, map, now->flow == FLOW_DATA ? "data" : "target", now->target);
        rt_builtin_list_add(rt, list, map);
    }
    free(walk.constants);
    return list;
}

int64_t rt_builtin_disassemble(Runtime *rt, int64_t code, int64_t name)                     { return show_code(rt, CALLER, code, name, 0); }
int64_t rt_builtin_disassemble_at(Runtime *rt, int64_t code, int64_t name, int64_t address) { return show_code(rt, CALLER, code, name, address); }
int64_t rt_builtin_instructions(Runtime *rt, int64_t code, int64_t name)                    { return list_code(rt, CALLER, code, name, 0); }
int64_t rt_builtin_instructions_at(Runtime *rt, int64_t code, int64_t name, int64_t address) { return list_code(rt, CALLER, code, name, address); }

/* find_texts(binary, shortest): a map from the position to the text, for every run of readable letters */
static int64_t find_texts(Runtime *rt, void *caller, int64_t binary, int64_t shortest) {
    if (!rt_is_text(binary)) { rt_error(rt, caller, "find_texts takes a binary, like read_file(path); bytes_at(address, length) makes one from memory"); return 0; }
    if (shortest < 1) { rt_error(rt, caller, "find_texts: the shortest text has 1 letter or more, not %lld", (long long)shortest); return 0; }
    const char *bytes = (const char *)(uintptr_t)binary;
    size_t length = rt_text_length(bytes), start = 0;
    int64_t map = rt_map_new();
    for (size_t i = 0; i <= length; i++) {
        if (i < length && bytes[i] >= 0x20 && bytes[i] < 0x7f) continue;
        if (i - start >= (size_t)shortest) {
            char *copy = rt_take_memory(i - start + 1);
            memcpy(copy, bytes + start, i - start);
            copy[i - start] = '\0';
            rt_builtin_map_set(rt, map, (int64_t)start, rt_hand_out(copy, HANDED_TEXT, i - start));
        }
        start = i + 1;
        if ((i & 0xffff) == 0 && rt_stop_wanted()) break;
    }
    return map;
}
int64_t rt_builtin_find_texts(Runtime *rt, int64_t binary)                       { return find_texts(rt, CALLER, binary, 4); }
int64_t rt_builtin_find_texts_from(Runtime *rt, int64_t binary, int64_t shortest) { return find_texts(rt, CALLER, binary, shortest); }

int64_t rt_builtin_signed_8(int64_t value)  { return (int8_t)value; }
int64_t rt_builtin_signed_16(int64_t value) { return (int16_t)value; }
