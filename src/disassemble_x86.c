/* 16-bit code of the 8086 up to 32-bit code of the 80386, 80486 and Pentium, with its decimals (x87), as NASM writes it.
 * One set of instructions: only the size of a word that isn't said to be another one differs. */
#include "disassemble.h"

#include <stdio.h>
#include <string.h>

#define say(...) instruction_say(out, __VA_ARGS__)

static const char *const BYTES[8] = { "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh" };
static const char *const WORDS[8] = { "ax", "cx", "dx", "bx", "sp", "bp", "si", "di" };
static const char *const DOUBLES[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
static const char *const SEGMENTS[8] = { "es", "cs", "ss", "ds", "fs", "gs", NULL, NULL };
static const char *const CONDITIONS[16] = { "o", "no", "c", "nc", "z", "nz", "na", "a", "s", "ns", "pe", "po", "l", "nl", "ng", "g" };

/* The operands: E is a register or memory (from the byte after the opcode), G a register, I a number, J a jump, O a fixed
 * address, S a segment, M only memory, Z the register in the opcode itself. Then its size: b 8 bits, w 16, v 16 or 32.
 * "s" after I: one byte with its sign. Without a capital letter it's what it says. A name that ends in "/" has two forms. */
static const char *const ONE_BYTE[256] = {
    [0x06] = "push es", [0x07] = "pop es", [0x0e] = "push cs", [0x16] = "push ss", [0x17] = "pop ss", [0x1e] = "push ds", [0x1f] = "pop ds",
    [0x27] = "daa", [0x2f] = "das", [0x37] = "aaa", [0x3f] = "aas",
    [0x60] = "pusha/pushad", [0x61] = "popa/popad", [0x62] = "bound Gv,Mv", [0x63] = "arpl Ew,Gw",
    [0x68] = "push Iv", [0x69] = "imul Gv,Ev,Iv", [0x6a] = "push Is", [0x6b] = "imul Gv,Ev,Is",
    [0x6c] = "insb", [0x6d] = "insw/insd", [0x6e] = "outsb", [0x6f] = "outsw/outsd",
    [0x84] = "test Eb,Gb", [0x85] = "test Ev,Gv", [0x86] = "xchg Eb,Gb", [0x87] = "xchg Ev,Gv",
    [0x88] = "mov Eb,Gb", [0x89] = "mov Ev,Gv", [0x8a] = "mov Gb,Eb", [0x8b] = "mov Gv,Ev", [0x8c] = "mov Ev,Sw", [0x8d] = "lea Gv,M", [0x8e] = "mov Sw,Ev",
    [0x90] = "nop", [0x98] = "cbw/cwde", [0x99] = "cwd/cdq", [0x9a] = "call A", [0x9b] = "wait", [0x9c] = "pushf/pushfd", [0x9d] = "popf/popfd", [0x9e] = "sahf", [0x9f] = "lahf",
    [0xa0] = "mov al,Ob", [0xa1] = "mov Av,Ov", [0xa2] = "mov Ob,al", [0xa3] = "mov Ov,Av", [0xa4] = "movsb", [0xa5] = "movsw/movsd", [0xa6] = "cmpsb", [0xa7] = "cmpsw/cmpsd",
    [0xa8] = "test al,Ib", [0xa9] = "test Av,Iv", [0xaa] = "stosb", [0xab] = "stosw/stosd", [0xac] = "lodsb", [0xad] = "lodsw/lodsd", [0xae] = "scasb", [0xaf] = "scasw/scasd",
    [0xc2] = "ret Iw", [0xc3] = "ret", [0xc4] = "les Gv,M", [0xc5] = "lds Gv,M", [0xc8] = "enter Iw,Ib", [0xc9] = "leave",
    [0xca] = "retf Iw", [0xcb] = "retf", [0xcc] = "int3", [0xcd] = "int Ib", [0xce] = "into", [0xcf] = "iret/iretd",
    [0xd4] = "aam Ib", [0xd5] = "aad Ib", [0xd6] = "salc", [0xd7] = "xlatb",
    [0xe0] = "loopne Jb", [0xe1] = "loope Jb", [0xe2] = "loop Jb", [0xe3] = "jcxz Jb", [0xe4] = "in al,Ib", [0xe5] = "in Av,Ib", [0xe6] = "out Ib,al", [0xe7] = "out Ib,Av",
    [0xe8] = "call Jv", [0xe9] = "jmp Jv", [0xea] = "jmp A", [0xeb] = "jmp Jb", [0xec] = "in al,dx", [0xed] = "in Av,dx", [0xee] = "out dx,al", [0xef] = "out dx,Av",
    [0xf1] = "int1", [0xf4] = "hlt", [0xf5] = "cmc", [0xf8] = "clc", [0xf9] = "stc", [0xfa] = "cli", [0xfb] = "sti", [0xfc] = "cld", [0xfd] = "std",
};
static const char *const TWO_BYTES[256] = {
    [0x02] = "lar Gv,Ev", [0x03] = "lsl Gv,Ev", [0x06] = "clts", [0x08] = "invd", [0x09] = "wbinvd", [0x0b] = "ud2",
    [0x30] = "wrmsr", [0x31] = "rdtsc", [0x32] = "rdmsr", [0x33] = "rdpmc", [0x34] = "sysenter", [0x35] = "sysexit",
    [0xa0] = "push fs", [0xa1] = "pop fs", [0xa2] = "cpuid", [0xa3] = "bt Ev,Gv", [0xa4] = "shld Ev,Gv,Ib", [0xa5] = "shld Ev,Gv,cl",
    [0xa8] = "push gs", [0xa9] = "pop gs", [0xaa] = "rsm", [0xab] = "bts Ev,Gv", [0xac] = "shrd Ev,Gv,Ib", [0xad] = "shrd Ev,Gv,cl", [0xaf] = "imul Gv,Ev",
    [0xb0] = "cmpxchg Eb,Gb", [0xb1] = "cmpxchg Ev,Gv", [0xb2] = "lss Gv,M", [0xb3] = "btr Ev,Gv", [0xb4] = "lfs Gv,M", [0xb5] = "lgs Gv,M",
    [0xb6] = "movzx Gv,Eb!", [0xb7] = "movzx Gv,Ew!", [0xbb] = "btc Ev,Gv", [0xbc] = "bsf Gv,Ev", [0xbd] = "bsr Gv,Ev", [0xbe] = "movsx Gv,Eb!", [0xbf] = "movsx Gv,Ew!",
    [0xc0] = "xadd Eb,Gb", [0xc1] = "xadd Ev,Gv",
};

typedef struct {
    Instruction *out;
    size_t at;                      /* how many bytes have been read */
    bool   wide, wide_address, too_short, wide_code;
    int    segment;                 /* the one a prefix asks for, or -1 */
    bool   has_mode;                /* the byte that says what E and G are, and what follows it */
    uint8_t mode;
    char   memory[64];
} X86;

static uint32_t take(X86 *x, int size) {
    uint32_t number = 0;
    if (x->at + (size_t)size > x->out->left) { x->too_short = true; return 0; }
    for (int i = 0; i < size; i++) number |= (uint32_t)x->out->bytes[x->at++] << (i * 8);
    return number;
}

static size_t add_distance(char *text, size_t size, int32_t distance) {
    return (size_t)snprintf(text, size, "%s0x%x", distance < 0 ? "-" : "+", distance < 0 ? 0u - (uint32_t)distance : (uint32_t)distance);
}

/* Reads the byte after the opcode, and the address when it says memory */
static void read_mode(X86 *x) {
    if (x->has_mode) return;
    x->has_mode = true;
    x->mode = (uint8_t)take(x, 1);
    unsigned kind = x->mode >> 6, base = x->mode & 7;
    if (kind == 3) return;
    size_t used = 0;
#define ADD(...) used += (size_t)snprintf(x->memory + used, sizeof(x->memory) - used, __VA_ARGS__)
    ADD("[");
    if (x->segment >= 0) ADD("%s:", SEGMENTS[x->segment]);
    if (!x->wide_address) {
        static const char *const PAIRS[8] = { "bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "bp", "bx" };
        if (kind == 0 && base == 6) {
            uint32_t address = take(x, 2);
            ADD("0x%x", address);
            x->out->flow = FLOW_DATA; x->out->target = address;
        } else {
            ADD("%s", PAIRS[base]);
            if (kind) used += add_distance(x->memory + used, sizeof(x->memory) - used, kind == 1 ? (int8_t)take(x, 1) : (int16_t)take(x, 2));
        }
    } else {
        bool plain = false, empty = true;
        if (base == 4) {
            uint32_t parts = take(x, 1);
            unsigned scale = parts >> 6, index = parts >> 3 & 7;
            base = parts & 7;
            plain = base == 5 && kind == 0;
            if (!plain) { ADD("%s", DOUBLES[base]); empty = false; }
            if (index != 4) { ADD("%s%s", empty ? "" : "+", DOUBLES[index]); if (scale) ADD("*%d", 1 << scale); empty = false; }
        } else {
            plain = base == 5 && kind == 0;
            if (!plain) { ADD("%s", DOUBLES[base]); empty = false; }
        }
        if (plain && empty) {
            uint32_t address = take(x, 4);
            ADD("0x%x", address);
            x->out->flow = FLOW_DATA; x->out->target = address;
        } else if (plain || kind) used += add_distance(x->memory + used, sizeof(x->memory) - used, kind == 1 ? (int8_t)take(x, 1) : (int32_t)take(x, 4));
    }
    ADD("]");
#undef ADD
}

static const char *size_name(X86 *x, char size) { return size == 'b' ? "byte " : size == 'w' ? "word " : size == 'v' ? (x->wide ? "dword " : "word ") : size == 'q' ? "qword " : size == 't' ? "tword " : size == 'd' ? "dword " : ""; }

static void say_register(X86 *x, unsigned number, char size) {
    Instruction *out = x->out;
    say("%s", size == 'b' ? BYTES[number] : size == 'w' || !x->wide ? WORDS[number] : DOUBLES[number]);
}

/* What a jump goes to. In 16-bit code addresses stay below 65536. */
static uint32_t jump_target(X86 *x, int32_t distance) {
    uint32_t target = (uint32_t)x->out->address + (uint32_t)x->at + (uint32_t)distance;
    return x->wide ? target : x->wide_code ? target & 0xffff : ((uint32_t)x->out->address & ~0xffffu) | (target & 0xffff);
}

/* One operand from the tables; "sized": say how big the memory is, because no register shows it. False: not possible. */
static bool say_operand(X86 *x, const char *name, uint8_t opcode, bool sized) {
    Instruction *out = x->out;
    char size = name[0] ? name[1] : 0;
    switch (name[0]) {
        case 'E': case 'M':
            read_mode(x);
            if (x->mode >> 6 == 3) {
                if (name[0] == 'M') return false;
                say_register(x, x->mode & 7, size);
            } else say("%s%s", sized || strchr(name, '!') ? size_name(x, size) : "", x->memory);
            return true;
        case 'G': read_mode(x); say_register(x, x->mode >> 3 & 7, size); return true;
        case 'S': read_mode(x); if (!SEGMENTS[x->mode >> 3 & 7]) return false; say("%s", SEGMENTS[x->mode >> 3 & 7]); return true;
        case 'Z': say_register(x, opcode & 7, size); return true;
        case 'A':
            if (size == 'v') { say_register(x, 0, 'v'); return true; }
            {
                uint32_t place = take(x, x->wide ? 4 : 2), segment = take(x, 2);
                say("0x%x:0x%x", segment, place);
                out->target = x->wide_code ? (int64_t)place : (int64_t)segment * 16 + place;   /* 16-bit: the real address */
            }
            return true;
        case 'I':
            if (size == 's') { int32_t number = (int8_t)take(x, 1); say("%s0x%x", number < 0 ? "-" : "", number < 0 ? 0u - (uint32_t)number : (uint32_t)number); }
            else say("0x%x", take(x, size == 'b' ? 1 : size == 'w' || !x->wide ? 2 : 4));
            return true;
        case 'J': {
            int32_t distance = size == 'b' ? (int8_t)take(x, 1) : x->wide ? (int32_t)take(x, 4) : (int16_t)take(x, 2);
            out->target = jump_target(x, distance);
            say("0x%x", (unsigned)out->target);
            return true;
        }
        case 'O': {
            uint32_t address = take(x, x->wide_address ? 4 : 2);
            say("[%s%s0x%x]", x->segment >= 0 ? SEGMENTS[x->segment] : "", x->segment >= 0 ? ":" : "", address);
            out->flow = FLOW_DATA; out->target = address;
            return true;
        }
        default: say("%.*s", (int)strcspn(name, ","), name); return true;
    }
}

static bool say_form(X86 *x, const char *form, uint8_t opcode) {
    Instruction *out = x->out;
    size_t name = strcspn(form, " ");
    const char *slash = memchr(form, '/', name);
    if (slash) { if (x->wide) say("%.*s", (int)(name - (size_t)(slash + 1 - form)), slash + 1); else say("%.*s", (int)(slash - form), form); }
    else say("%.*s", (int)name, form);
    const char *operands = form + name;
    /* no register among them: then the memory has to say its size */
    bool shown = false;
    for (const char *c = operands; *c; c++) if (*c == 'G' || *c == 'S' || *c == 'Z' || strncmp(c, "Av", 2) == 0 || strncmp(c, " al", 3) == 0 || strncmp(c, ",al", 3) == 0) shown = true;
    for (bool first = true; *operands; first = false) {
        operands++;
        say(first ? " " : ", ");
        if (!say_operand(x, operands, opcode, !shown)) return false;
        operands += strcspn(operands, ",");
    }
    return true;
}

static bool say_float(X86 *x, uint8_t opcode) {
    static const char *const SUMS[8] = { "fadd", "fmul", "fcom", "fcomp", "fsub", "fsubr", "fdiv", "fdivr" };
    static const char *const MEMORY[8][8] = {
        { 0 },
        { "fld Md", NULL, "fst Md", "fstp Md", "fldenv M", "fldcw M", "fnstenv M", "fnstcw M" },
        { "fiadd Md", "fimul Md", "ficom Md", "ficomp Md", "fisub Md", "fisubr Md", "fidiv Md", "fidivr Md" },
        { "fild Md", "fisttp Md", "fist Md", "fistp Md", NULL, "fld Mt", NULL, "fstp Mt" },
        { 0 },
        { "fld Mq", "fisttp Mq", "fst Mq", "fstp Mq", "frstor M", NULL, "fnsave M", "fnstsw M" },
        { "fiadd Mw", "fimul Mw", "ficom Mw", "ficomp Mw", "fisub Mw", "fisubr Mw", "fidiv Mw", "fidivr Mw" },
        { "fild Mw", "fisttp Mw", "fist Mw", "fistp Mw", "fbld Mt", "fild Mq", "fbstp Mt", "fistp Mq" },
    };
    static const char *const ALONE[32] = { "fchs", "fabs", NULL, NULL, "ftst", "fxam", NULL, NULL, "fld1", "fldl2t", "fldl2e", "fldpi", "fldlg2", "fldln2", "fldz", NULL,
        "f2xm1", "fyl2x", "fptan", "fpatan", "fxtract", "fprem1", "fdecstp", "fincstp", "fprem", "fyl2xp1", "fsqrt", "fsincos", "frndint", "fscale", "fsin", "fcos" };
    Instruction *out = x->out;
    read_mode(x);
    unsigned group = opcode - 0xd8u, what = x->mode >> 3 & 7, st = x->mode & 7;
    if (x->mode >> 6 != 3) {
        if (group == 0 || group == 4) { say("%s %s%s", SUMS[what], group ? "qword " : "dword ", x->memory); return true; }
        return MEMORY[group][what] && say_form(x, MEMORY[group][what], opcode);
    }
    switch (group) {
        case 0: say("%s st%u", SUMS[what], st); return true;
        case 1:
            if (what == 0) say("fld st%u", st);
            else if (what == 1) say("fxch st%u", st);
            else if (x->mode == 0xd0) say("fnop");
            else if (what >= 4 && ALONE[x->mode - 0xe0]) say("%s", ALONE[x->mode - 0xe0]);
            else return false;
            return true;
        case 2: case 3: {
            static const char *const MOVES[2][4] = { { "fcmovb", "fcmove", "fcmovbe", "fcmovu" }, { "fcmovnb", "fcmovne", "fcmovnbe", "fcmovnu" } };
            if (what < 4) say("%s st%u", MOVES[group - 2][what], st);
            else if (x->mode == 0xe9 && group == 2) say("fucompp");
            else if (group == 3 && x->mode == 0xe2) say("fnclex");
            else if (group == 3 && x->mode == 0xe3) say("fninit");
            else if (group == 3 && what == 5) say("fucomi st%u", st);
            else if (group == 3 && what == 6) say("fcomi st%u", st);
            else return false;
            return true;
        }
        case 4: case 6: {
            static const char *const BACKWARDS[8] = { "fadd", "fmul", NULL, NULL, "fsubr", "fsub", "fdivr", "fdiv" };
            if (group == 6 && x->mode == 0xd9) { say("fcompp"); return true; }
            if (!BACKWARDS[what]) return false;
            if (group == 6) say("%sp st%u", BACKWARDS[what], st); else say("%s to st%u", BACKWARDS[what], st);
            return true;
        }
        case 5: {
            static const char *const NAMES[8] = { "ffree", NULL, "fst", "fstp", "fucom", "fucomp", NULL, NULL };
            if (!NAMES[what]) return false;
            say("%s st%u", NAMES[what], st);
            return true;
        }
        default:
            if (x->mode == 0xe0) say("fnstsw ax");
            else if (what == 5) say("fucomip st%u", st);
            else if (what == 6) say("fcomip st%u", st);
            else return false;
            return true;
    }
}

/* Where the middle of the byte after the opcode says which instruction it is */
static bool say_group(X86 *x, uint8_t opcode, bool two_bytes) {
    static const char *const SUMS[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" }, *const TURNS[8] = { "rol", "ror", "rcl", "rcr", "shl", "shr", NULL, "sar" };
    static const char *const ALONE[8] = { "test", NULL, "not", "neg", "mul", "imul", "div", "idiv" }, *const BITS[8] = { NULL, NULL, NULL, NULL, "bt", "bts", "btr", "btc" };
    Instruction *out = x->out;
    read_mode(x);
    unsigned what = x->mode >> 3 & 7;
    bool byte = !(opcode & 1);
    const char *name = NULL, *rest = "";
    if (two_bytes) {
        static const char *const TABLES[2][8] = { { "sldt Ew", "str Ew", "lldt Ew", "ltr Ew", "verr Ew", "verw Ew", NULL, NULL }, { "sgdt M", "sidt M", "lgdt M", "lidt M", "smsw Ew", NULL, "lmsw Ew", "invlpg M" } };
        if (opcode == 0xba) { if (!BITS[what]) return false; say("%s ", BITS[what]); if (!say_operand(x, "Ev", opcode, true)) return false; say(", "); return say_operand(x, "Ib", opcode, false); }
        if (opcode == 0xc7) { if (what != 1 || x->mode >> 6 == 3) return false; say("cmpxchg8b %s", x->memory); return true; }
        return TABLES[opcode][what] && say_form(x, TABLES[opcode][what], opcode);
    }
    if (opcode >= 0x80 && opcode <= 0x83) { name = SUMS[what]; byte = opcode != 0x81 && opcode != 0x83; rest = opcode == 0x83 ? "Is" : byte ? "Ib" : "Iv"; }
    else if (opcode == 0xc0 || opcode == 0xc1) { name = TURNS[what]; rest = "Ib"; }
    else if (opcode >= 0xd0 && opcode <= 0xd3) { name = TURNS[what]; rest = opcode >= 0xd2 ? "cl" : "1"; }
    else if (opcode == 0xf6 || opcode == 0xf7) { name = ALONE[what]; rest = what == 0 ? (byte ? "Ib" : "Iv") : ""; }
    else if (opcode == 0xc6 || opcode == 0xc7) { name = what == 0 ? "mov" : NULL; rest = byte ? "Ib" : "Iv"; }
    else if (opcode == 0x8f) { name = what == 0 ? "pop" : NULL; }
    else if (opcode == 0xfe || what < 2) { name = what == 0 ? "inc" : what == 1 ? "dec" : NULL; }
    else {   /* ff */
        static const char *const JUMPS[8] = { NULL, NULL, "call", "call far", "jmp", "jmp far", "push", NULL };
        name = JUMPS[what];
        if (!name) return false;
        if ((what == 3 || what == 5) && x->mode >> 6 == 3) return false;
        say("%s ", name);
        if (what == 3 || what == 5) say("%s", x->memory); else if (!say_operand(x, "Ev", opcode, true)) return false;
        if (what < 6) { out->flow = what < 4 ? FLOW_CALL : FLOW_JUMP; out->target = -1; }
        return true;
    }
    if (!name) return false;
    say("%s ", name);
    if (!say_operand(x, byte ? "Eb" : "Ev", opcode, true)) return false;
    if (*rest) { say(", "); return say_operand(x, rest, opcode, false); }
    return true;
}

static bool say_two_bytes(X86 *x) {
    Instruction *out = x->out;
    uint8_t opcode = (uint8_t)take(x, 1);
    if (opcode <= 1 || opcode == 0xba || opcode == 0xc7) return say_group(x, opcode, true);
    if (opcode >= 0x20 && opcode <= 0x23) {
        read_mode(x);
        x->memory[0] = '\0';
        char other[8];
        snprintf(other, sizeof(other), "%s%u", opcode & 1 ? "dr" : "cr", x->mode >> 3 & 7);
        if (x->mode >> 6 != 3) return false;
        if (opcode & 2) say("mov %s, %s", other, DOUBLES[x->mode & 7]); else say("mov %s, %s", DOUBLES[x->mode & 7], other);
        return true;
    }
    char form[24];
    const char *condition = CONDITIONS[opcode & 15];
    if (opcode >> 4 == 4) snprintf(form, sizeof(form), "cmov%s Gv,Ev", condition);
    else if (opcode >> 4 == 8) { snprintf(form, sizeof(form), "j%s Jv", condition); out->flow = FLOW_BRANCH; }
    else if (opcode >> 4 == 9) snprintf(form, sizeof(form), "set%s Eb", condition);
    else if (opcode >= 0xc8 && opcode <= 0xcf) { say("bswap %s", DOUBLES[opcode & 7]); return x->wide; }
    else if (TWO_BYTES[opcode]) snprintf(form, sizeof(form), "%s", TWO_BYTES[opcode]);
    else return false;
    if (opcode == 0x0b) out->flow = FLOW_STOP;
    return say_form(x, form, opcode);
}

static size_t decode_x86(Instruction *out, bool wide) {
    X86 x = { .out = out, .wide = wide, .wide_address = wide, .wide_code = wide, .segment = -1 };
    static const char *const SUMS[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    const char *repeat = "";
    bool lock = false;
    uint8_t opcode;
    for (;;) {   /* the prefixes */
        opcode = (uint8_t)take(&x, 1);
        if (x.too_short || x.at > 14) return 0;
        if (opcode == 0x66) x.wide = !wide;
        else if (opcode == 0x67) x.wide_address = !wide;
        else if (opcode == 0xf0) lock = true;
        else if (opcode == 0xf2) repeat = "repne ";
        else if (opcode == 0xf3) repeat = "rep ";
        else if ((opcode & 0xe7) == 0x26) x.segment = opcode >> 3 & 3;
        else if (opcode == 0x64 || opcode == 0x65) x.segment = opcode - 0x60;
        else break;
    }
    bool text_step = (opcode >= 0x6c && opcode <= 0x6f) || (opcode >= 0xa4 && opcode <= 0xa7) || (opcode >= 0xaa && opcode <= 0xaf) || opcode == 0xd7;
    if (lock) say("lock ");
    if (*repeat) say("%s", *repeat == 'r' && repeat[3] == ' ' && ((opcode & 0xfe) == 0xa6 || (opcode & 0xfe) == 0xae) ? "repe " : repeat);
    if (text_step && x.segment >= 0) say("%s ", SEGMENTS[x.segment]);
    size_t start = out->text_length;
    bool ok;
    char form[24];
    if (opcode < 0x40 && (opcode & 7) < 6) {
        static const char *const SHAPES[6] = { "Eb,Gb", "Ev,Gv", "Gb,Eb", "Gv,Ev", "al,Ib", "Av,Iv" };
        snprintf(form, sizeof(form), "%s %s", SUMS[opcode >> 3], SHAPES[opcode & 7]);
        ok = say_form(&x, form, opcode);
    } else if (opcode == 0x0f) ok = say_two_bytes(&x);
    else if (opcode >= 0x40 && opcode < 0x60) {
        static const char *const NAMES[4] = { "inc", "dec", "push", "pop" };
        snprintf(form, sizeof(form), "%s Zv", NAMES[(opcode - 0x40) >> 3]);
        ok = say_form(&x, form, opcode);
    } else if (opcode >> 4 == 7) { snprintf(form, sizeof(form), "j%s Jb", CONDITIONS[opcode & 15]); ok = say_form(&x, form, opcode); out->flow = FLOW_BRANCH; }
    else if (opcode > 0x90 && opcode < 0x98) ok = say_form(&x, "xchg Av,Zv", opcode);
    else if (opcode >> 4 == 0xb) ok = say_form(&x, opcode & 8 ? "mov Zv,Iv" : "mov Zb,Ib", opcode);
    else if (opcode >= 0xd8 && opcode <= 0xdf) ok = say_float(&x, opcode);
    else if (opcode == 0xe3) ok = say_form(&x, x.wide_address ? "jecxz Jb" : "jcxz Jb", opcode);
    else if (ONE_BYTE[opcode]) ok = say_form(&x, ONE_BYTE[opcode], opcode);
    else ok = say_group(&x, opcode, false);
    if (!ok || x.too_short) return 0;
    if (x.segment >= 0 && !text_step && (opcode == 0x9a || opcode == 0xea || !strchr(out->text, ':'))) {   /* a segment for nothing: say so, or a byte would seem to be missing */
        char rest[sizeof(out->text)];
        snprintf(rest, sizeof(rest), "%s", out->text + start);
        out->text_length = start;
        say("%s %s", SEGMENTS[x.segment], rest);
    }
    switch (opcode) {
        case 0xc2: case 0xc3: case 0xca: case 0xcb: case 0xcf: out->flow = FLOW_RETURN; break;
        case 0xe8: case 0x9a: out->flow = FLOW_CALL; break;
        case 0xe9: case 0xea: case 0xeb: out->flow = FLOW_JUMP; break;
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: out->flow = FLOW_BRANCH; break;
        case 0xf4: out->flow = FLOW_STOP; break;
        default: break;
    }
    return x.at;
}

size_t decode_x86_16(Instruction *out) { return decode_x86(out, false); }
size_t decode_x86_32(Instruction *out) { return decode_x86(out, true); }
