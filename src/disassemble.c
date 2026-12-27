/* disassemble, instructions and find_texts: reading programs of other machines. edit itself only makes and runs 64-bit
 * code for the machine it's on; here the code is just bytes, in a <<...>> or from read_file, and nothing of it is run.
 *
 * This file, disassemble.c, is used by builtins.c, disassemble_8bit.c, disassemble_arm.c, disassemble_arm64.c, disassemble_x86.c,
 * elf.c and own_code.c. What they use is declared in disassemble.h and edit.h. */
#include "edit.h"
#include "colors.h"
#include "disassemble.h"
#include "table.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define CALLER __builtin_return_address(0)

/* bits: how long an address is; step: how many bytes to go on after something that isn't an instruction;
 * decode: the address of the function that reads this processor's code */
typedef struct { const char *name, *what; size_t (*decode)(Instruction *out); int bits, step; } Processor;
static const Processor PROCESSORS[] = {
    { "6502",    "8-bit: Commodore 64, Apple II, NES",               decode_6502,    16, 1 },
    { "z80",     "8-bit: ZX Spectrum, MSX, CP/M",                    decode_z80,     16, 1 },
    { "gameboy", "8-bit: Game Boy",                                  decode_gameboy, 16, 1 },
    { "avr",     "8-bit: Arduino Uno and other ATmega chips",        decode_avr,     22, 2 },
    { "8086",    "16-bit: DOS, boot sectors, a BIOS",                decode_x86_16,  20, 1 },
    { "80386",   "32-bit: PCs from the 386 on",                      decode_x86_32,  32, 1 },
    { "x86-64",  "64-bit: PCs and servers of today",                 decode_x86_64,  64, 1 },
    { "arm",     "32-bit: Raspberry Pi 1, 2 and Zero", decode_arm,     32, 4 },
    { "thumb",   "32-bit ARM with short instructions",   decode_thumb,   32, 2 },
    { "arm64",   "64-bit ARM: phones, Raspberry Pi 3, 4 and 5",      decode_arm64,   64, 4 },
};
#define PROCESSOR_COUNT (sizeof(PROCESSORS) / sizeof(PROCESSORS[0]))

/* Adds to the text of an instruction, written like printf. The functions for each processor use it as "say". */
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
    if (found->bits < 64 && (address < 0 || (uint64_t)address >> found->bits)) {   /* with 64 bits every word is an address, also a negative one */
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

/* The part of a number that's an address of this processor. C doesn't define a shift by all 64 bits, so that case is on its own. */
static uint64_t cut_address(const Processor *processor, uint64_t address) {
    return processor->bits == 64 ? address : address & ((1ULL << processor->bits) - 1);
}

/* Takes the next instruction. A walk goes through the bytes from start to end. Bytes that aren't an instruction are shown as data, and it goes
 * on behind them. */
static bool walk_next(Walk *walk) {
    walk->at += walk->now_length;
    if (walk->at >= walk->length || rt_stop_wanted()) return false;
    const Processor *processor = walk->processor;
    size_t left = walk->length - walk->at;
    walk->now = (Instruction){ .bytes = walk->bytes + walk->at, .left = left, .address = cut_address(processor, walk->start + walk->at), .target = NO_TARGET, .if_then = walk->now.if_then };
    Instruction *now = &walk->now;
    walk->is_constant = walk->constants[walk->at] != 0;
    if (walk->is_constant) {
        now->if_then = 0;
        uint64_t number = 0;
        size_t size = walk->constants[walk->at];
        /* a uint8_t counts as an int when it's shifted: 32 bits. So it's made 64 bits wide first */
        for (size_t i = 0; i < size; i++) number |= (uint64_t)now->bytes[i] << (i * 8);
        instruction_say(now, "%s 0x%0*llx", size == 1 ? ".byte" : size == 2 ? ".half" : size == 4 ? ".word" : ".double", (int)size * 2, (unsigned long long)number);
        walk->now_length = size;
        return true;
    }
    walk->now_length = processor->decode(now);
    for (size_t i = 1; i < walk->now_length; i++) if (walk->constants[walk->at + i]) { walk->now_length = 0; break; }
    if (walk->now_length == 0) {   /* not an instruction: the bytes as they are */
        size_t step = (size_t)processor->step < left ? (size_t)processor->step : left;
        *now = (Instruction){ .bytes = now->bytes, .left = left, .address = now->address, .target = NO_TARGET, .flow = FLOW_UNKNOWN };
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
    if (now->flow == FLOW_DATA && now->data_size && now->target != NO_TARGET) {
        uint64_t place = (uint64_t)now->target - walk->start, size = (uint64_t)now->data_size;
        bool free_place = (uint64_t)now->target >= walk->start && place >= walk->at + walk->now_length && place + size <= walk->length;
        for (uint64_t i = 0; free_place && i < size; i++) if (walk->constants[place + i]) free_place = false;
        for (uint64_t i = 0; free_place && i < size; i += 8) walk->constants[place + i] = (uint8_t)(size < 8 ? size : 8);   /* 16 bytes, for a vector: two of 8 */
    }
    return true;
}

/* Starts a walk. "constants" notes which bytes the code loads as numbers, so they aren't taken for instructions later.
 * The Walk is given back as a copy, but "constants" in it is new memory, and who asked for the walk frees it. */
static Walk walk_bytes(const Processor *processor, const uint8_t *bytes, size_t length, uint64_t address) {
    Walk walk = { .processor = processor, .bytes = bytes, .length = length, .start = address };
    walk.constants = rt_take_memory(walk.length + 1);
    memset(walk.constants, 0, walk.length + 1);
    return walk;
}

/* The same for a binary from a program. */
static Walk walk_start(const Processor *processor, int64_t code, int64_t address) {
    return walk_bytes(processor, (const uint8_t *)(uintptr_t)code, rt_text_length((const char *)(uintptr_t)code), (uint64_t)address);
}

/* What a load from the code itself gets: the number at now->target, if it's in these bytes */
static bool constant_of(const Walk *walk, uint64_t *number) {
    const Instruction *now = &walk->now;
    if (now->flow != FLOW_DATA || !now->data_size || now->data_size > 8 || now->target == NO_TARGET || (uint64_t)now->target < walk->start) return false;
    uint64_t place = (uint64_t)now->target - walk->start;
    if (place + (uint64_t)now->data_size > walk->length) return false;
    *number = 0;
    for (int i = 0; i < now->data_size; i++) *number |= (uint64_t)walk->bytes[place + (uint64_t)i] << (i * 8);
    return true;
}

/* Prints a line for each instruction. */
static int64_t show_walk(Walk walk, NoteMaker make_note, void *context) {
    const Processor *processor = walk.processor;
    uint64_t pages[32] = { 0 };
    bool is_arm64 = processor->decode == decode_arm64;
    int digits = processor->bits <= 16 ? 4 : processor->bits <= 22 ? 5 : processor->bits <= 32 ? 8 : 12, room = processor->bits == 16 ? 4 : processor->step == 1 ? (processor->bits > 32 ? 10 : 7) : 4;
    int64_t count = 0;
    while (walk_next(&walk)) {
        const Instruction *now = &walk.now;
        printf("0x%0*llx: ", digits, (unsigned long long)now->address);
        for (size_t i = 0; i < walk.now_length || i < (size_t)room; i++) if (i < walk.now_length) printf("%02x ", now->bytes[i]); else printf("   ");
        uint64_t number;
        if (make_note) {
            char note[200] = "", line[420];
            uint64_t made = is_arm64 && !walk.is_constant && walk.now_length == 4 ? arm64_second_step(pages, now) : 0;
            if (made) make_note(context, now, made, note, sizeof(note));
            else if (constant_of(&walk, &number)) make_note(context, now, number, note, sizeof(note));
            else if (!walk.is_constant) make_note(context, now, now->target != NO_TARGET ? (uint64_t)now->target : 0, note, sizeof(note));
            clean_text(note);
            snprintf(line, sizeof(line), *note ? "%-34s ; %s" : "%s%s", now->text, note);
            putchar(' ');
            show_instruction(stdout, line);
            putchar('\n');
        } else if (constant_of(&walk, &number)) printf(" %-30s ; 0x%llx\n", now->text, (unsigned long long)number);
        else if (now->flow == FLOW_DATA && processor->bits == 32 && strstr(now->text, "pc")) printf(" %-30s ; 0x%llx\n", now->text, (unsigned long long)now->target);
        else printf(" %s\n", now->text);
        if (!walk.is_constant && now->flow != FLOW_UNKNOWN) count++;
    }
    free(walk.constants);
    fflush(stdout);
    return count;
}

/* Behind disassemble(code, processor). */
static int64_t show_instructions(Runtime *rt, void *caller, int64_t code, int64_t name, int64_t address) {
    const Processor *processor = check(rt, caller, "disassemble", code, name, address);
    return processor ? show_walk(walk_start(processor, code, address), NULL, NULL) : 0;
}

/* For inspect_asm and :elf: the same, with a note behind each line where "make_note" has one. */
bool disassemble_with_notes(const char *name, const uint8_t *bytes, size_t length, uint64_t address, NoteMaker make_note, void *context) {
    for (size_t i = 0; i < PROCESSOR_COUNT; i++) {
        if (strcmp(PROCESSORS[i].name, name) != 0) continue;
        show_walk(walk_bytes(&PROCESSORS[i], bytes, length, address), make_note, context);
        return true;
    }
    return false;
}

/* ---------- code_blocks: where code can go ---------- */

/* A block runs from its first instruction to its last without a choice. A new one starts where a jump goes to, and after
 * anything that can leave. */
typedef struct { uint64_t address; size_t length; Flow flow; int64_t target; bool starts, code; } Step;

/* Does the code not simply go on after this instruction? */
static bool is_leaving(Flow flow) { return flow == FLOW_JUMP || flow == FLOW_BRANCH || flow == FLOW_RETURN || flow == FLOW_STOP; }

/* The step at this address, or count. They're in order. */
static size_t step_at(const Step *steps, size_t count, uint64_t address) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t middle = (low + high) / 2;
        if (steps[middle].address < address) low = middle + 1; else high = middle;
    }
    return low < count && steps[low].address == address ? low : count;
}

/* Behind code_blocks: first it notes every place that something jumps to, then it cuts the code there and after each jump. */
static int64_t blocks_of(Runtime *rt, void *caller, int64_t code, int64_t name, int64_t address) {
    /* the numbers of the enum Flow are the places in this table, so both have to stay in the same order */
    static const char *const ENDS[] = { "next", "jump", "branch", "next", "return", "next", "stop", "unknown" };
    const Processor *processor = check(rt, caller, "code_blocks", code, name, address);
    if (!processor) return 0;
    Walk walk = walk_start(processor, code, address);
    size_t count = 0, size = 256;
    Step *steps = rt_take_memory(size * sizeof(*steps));
    while (walk_next(&walk)) {
        if (count == size) {
            Step *bigger = rt_take_memory(size * 2 * sizeof(*steps));
            memcpy(bigger, steps, size * sizeof(*steps));
            free(steps);
            steps = bigger;
            size *= 2;
        }
        bool is_code = !walk.is_constant && walk.now.flow != FLOW_UNKNOWN;
        steps[count] = (Step){ .address = walk.now.address, .length = walk.now_length, .flow = walk.now.flow, .target = walk.now.target, .code = is_code };
        steps[count].starts = count == 0 || is_leaving(steps[count - 1].flow) || steps[count - 1].code != is_code;
        count++;
    }
    free(walk.constants);
    for (size_t i = 0; i < count; i++) {
        if (!steps[i].code || (steps[i].flow != FLOW_JUMP && steps[i].flow != FLOW_BRANCH) || steps[i].target == NO_TARGET) continue;
        size_t there = step_at(steps, count, (uint64_t)steps[i].target);
        if (there < count) steps[there].starts = true;
    }
    int64_t list = rt_list_new();
    for (size_t i = 0; i < count;) {
        size_t end = i + 1;
        while (end < count && !steps[end].starts) end++;
        if (steps[i].code) {
            const Step *last = &steps[end - 1];
            int64_t map = rt_map_new(), next = rt_list_new(), calls = rt_list_new();
            for (size_t k = i; k < end; k++) if (steps[k].flow == FLOW_CALL && steps[k].target != NO_TARGET) rt_builtin_list_add(rt, calls, steps[k].target);
            if ((last->flow == FLOW_JUMP || last->flow == FLOW_BRANCH) && last->target != NO_TARGET) rt_builtin_list_add(rt, next, last->target);
            bool goes_on = last->flow != FLOW_JUMP && last->flow != FLOW_RETURN && last->flow != FLOW_STOP;
            if (goes_on && end < count && steps[end].code && steps[end].address != (uint64_t)last->target) rt_builtin_list_add(rt, next, (int64_t)steps[end].address);
            rt_map_put(rt, map, "address", (int64_t)steps[i].address);
            rt_map_put(rt, map, "length", (int64_t)(last->address + last->length - steps[i].address));
            rt_map_put(rt, map, "count", (int64_t)(end - i));
            rt_map_put(rt, map, "ends", rt_literal(ENDS[last->flow]));
            rt_map_put(rt, map, "next", next);
            rt_map_put(rt, map, "calls", calls);
            rt_builtin_list_add(rt, list, map);
        }
        i = end;
    }
    free(steps);
    return list;
}
int64_t rt_builtin_code_blocks(Runtime *rt, int64_t code, int64_t name)                     { return blocks_of(rt, CALLER, code, name, 0); }
int64_t rt_builtin_code_blocks_at(Runtime *rt, int64_t code, int64_t name, int64_t address) { return blocks_of(rt, CALLER, code, name, address); }

/* Behind instructions(code, processor): a list of maps. */
static int64_t list_code(Runtime *rt, void *caller, int64_t code, int64_t name, int64_t address) {
    static const char *const FLOWS[] = { "next", "jump", "branch", "call", "return", "next", "stop", "unknown" };
    const Processor *processor = check(rt, caller, "instructions", code, name, address);
    if (!processor) return 0;
    int64_t list = rt_list_new();
    Walk walk = walk_start(processor, code, address);
    while (walk_next(&walk)) {
        const Instruction *now = &walk.now;
        int64_t map = rt_map_new();
        rt_map_put(rt, map, "address", (int64_t)now->address);
        rt_map_put(rt, map, "length", (int64_t)walk.now_length);
        rt_map_put(rt, map, "text", rt_new_text(now->text));
        rt_map_put(rt, map, "flow", rt_literal(walk.is_constant ? "constant" : FLOWS[now->flow]));
        if (now->target != NO_TARGET) rt_map_put(rt, map, now->flow == FLOW_DATA ? "data" : "target", now->target);
        rt_builtin_list_add(rt, list, map);
    }
    free(walk.constants);
    return list;
}

int64_t rt_builtin_disassemble(Runtime *rt, int64_t code, int64_t name)                     { return show_instructions(rt, CALLER, code, name, 0); }
int64_t rt_builtin_disassemble_at(Runtime *rt, int64_t code, int64_t name, int64_t address) { return show_instructions(rt, CALLER, code, name, address); }
int64_t rt_builtin_instructions(Runtime *rt, int64_t code, int64_t name)                    { return list_code(rt, CALLER, code, name, 0); }
int64_t rt_builtin_instructions_at(Runtime *rt, int64_t code, int64_t name, int64_t address) { return list_code(rt, CALLER, code, name, address); }

/* find_texts(binary, shortest): a map from the position to the text, for every run of readable letters */
static int64_t find_texts(Runtime *rt, void *caller, int64_t binary, int64_t shortest) {
    if (!rt_is_text(binary)) { rt_error(rt, caller, "find_texts takes a binary, like read_file(path); bytes_at(address, length) makes one from memory"); return 0; }
    if (shortest < 1) { rt_error(rt, caller, "find_texts: the shortest text has 1 letter or more, not %lld", (long long)shortest); return 0; }
    /* char is fine here, with a sign or without: a byte above 127 is either below 0x20 or above 0x7e, and no letter both times */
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

/* The same bits, read as a number that can be negative.
 * The cast keeps the lowest 8 or 16 bits, and the way back to int64_t copies their sign: 0xff becomes -1. */
int64_t rt_builtin_signed_8(int64_t value)  { return (int8_t)value; }
int64_t rt_builtin_signed_16(int64_t value) { return (int16_t)value; }
