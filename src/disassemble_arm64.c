/* 64-bit ARM code (AArch64): phones, the Raspberry Pi 3, 4 and 5 with a 64-bit system, and edit_lang itself there. ARMv8-A with
 * the atomics of 8.1, decimals, and the vector instructions that C compilers use most. Not SVE. Every instruction is 4 bytes.
 *
 * This file, disassemble_arm64.c, is used by disassemble.c and own_code.c. What they use is declared in disassemble.h. */
#include "disassemble.h"

#include <stdio.h>
#include <string.h>

#define say(...) instruction_say(out, __VA_ARGS__)
#define BITS(high, low) (w >> (low) & ((2u << ((high) - (low))) - 1))
#define BIT(n) (w >> (n) & 1)
/* BITS is explained in disassemble_arm.c. SIGNED gives a number that can be negative: it's pushed up until its sign is at the top of 64
 * bits, and comes down again. Up as a uint64_t, because C doesn't define << into the sign. Down as an int64_t, because then >> copies the
 * sign. */
#define SIGNED(high, low) ((int64_t)((uint64_t)BITS(high, low) << (63 - (high) + (low))) >> (63 - (high) + (low)))

static const char *const CONDITIONS[16] = { "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv" };
static const char *const SHIFTS[4] = { "lsl", "lsr", "asr", "ror" };
static const char *const EXTENDS[8] = { "uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx" };

/* Register 31 is either the stack pointer or a zero: the instruction decides.
 * An array in a struct, because a C function can't give back an array, but it can give back a struct. So every call makes a text of its
 * own, and one say() can have three of them. It lasts until the end of that line, so nobody may keep its address. The longest is "wzr" or
 * "x30". */
typedef struct { char text[8]; } Name;
/* The name of a register: x is all 64 bits of it, w the lower 32. Number 31 is sp or the zero register; the instruction decides. */
static Name name_of(bool wide, unsigned number, bool stack) {
    Name name;
    if (number == 31) snprintf(name.text, sizeof(name.text), "%s", stack ? (wide ? "sp" : "wsp") : wide ? "xzr" : "wzr");
    else snprintf(name.text, sizeof(name.text), "%c%u", wide ? 'x' : 'w', number & 31);
    return name;
}
#define R(wide, number) name_of(wide, number, false).text
#define SP(wide, number) name_of(wide, number, true).text

/* A number as ARM writes it, with a #. Big ones in hex. */
static void say_number(Instruction *out, uint64_t number) { if (number < 1000) say("#%u", (unsigned)number); else say("#0x%llx", (unsigned long long)number); }
static void say_signed(Instruction *out, int64_t number) {
    if (number > -1000 && number < 1000) say("#%d", (int)number);
    else say("#%s0x%llx", number < 0 ? "-" : "", number < 0 ? 0ULL - (unsigned long long)number : (unsigned long long)number);
}

/* Writes where a jump goes, and notes it. */
static void say_target(Instruction *out, int64_t distance, Flow flow) {
    out->target = (int64_t)(out->address + (uint64_t)distance);
    out->flow = flow;
    say("0x%llx", (unsigned long long)out->target);
}

/* The numbers that and, orr and eor can have: a run of ones, turned and repeated. False: not one of them. */
static bool logic_number(bool wide, unsigned n, unsigned turn, unsigned ones, uint64_t *number) {
    unsigned size = n ? 64 : 0;
    for (unsigned s = 32; !size && s >= 2; s /= 2) if (!(ones & s)) size = s;
    if (!size || (size == 64 && !wide)) return false;
    turn &= size - 1;
    ones &= size - 1;
    if (ones == size - 1) return false;
    uint64_t all = size == 64 ? ~0ULL : (1ULL << size) - 1, part = (1ULL << (ones + 1)) - 1;
    if (turn) part = (part >> turn | part << (size - turn)) & all;
    for (unsigned s = size; s < 64; s *= 2) part |= part << s;
    *number = wide ? part : part & 0xffffffff;
    return true;
}
/* Can movz or movn make this number? Then an orr isn't called mov. */
static bool move_makes(bool wide, uint64_t number) {
    for (int turned = 0; turned < 2; turned++, number = ~number & (wide ? ~0ULL : 0xffffffffULL))
        for (int shift = 0; shift < (wide ? 64 : 32); shift += 16) if ((number & ~(0xffffULL << shift)) == 0) return true;
    return false;
}

/* Calculations with a number in the instruction: add x0, x1, #5. BITS(a, b) means the bits from a down to b, counted as in ARM's manual. */
static bool with_numbers(Instruction *out, uint32_t w) {
    bool wide = BIT(31);
    unsigned d = BITS(4, 0), n = BITS(9, 5);
    if (BITS(28, 24) == 0x10) {
        int64_t distance = (int64_t)((uint64_t)SIGNED(23, 5) << 2 | BITS(30, 29));
        say("%s %s, ", wide ? "adrp" : "adr", R(true, d));
        if (wide) distance = (int64_t)((uint64_t)distance << 12) - (int64_t)(out->address & 0xfff);
        say_target(out, distance, FLOW_DATA);
        return true;
    }
    switch (BITS(28, 23)) {
        case 0x22: {
            unsigned number = BITS(21, 10);
            bool minus = BIT(30), flags = BIT(29);
            if (!minus && !flags && !number && !BIT(22) && (d == 31 || n == 31)) { say("mov %s, %s", SP(wide, d), SP(wide, n)); return true; }
            if (flags && d == 31) say("%s %s, ", minus ? "cmp" : "cmn", SP(wide, n));
            else say("%s%s %s, %s, ", minus ? "sub" : "add", flags ? "s" : "", name_of(wide, d, !flags).text, SP(wide, n));
            say_number(out, number);
            if (BIT(22)) say(", lsl #12");
            return true;
        }
        case 0x24: {
            static const char *const NAMES[4] = { "and", "orr", "eor", "ands" };
            uint64_t number;
            if (!logic_number(wide, BIT(22), BITS(21, 16), BITS(15, 10), &number)) return false;
            unsigned what = BITS(30, 29);
            if (what == 3 && d == 31) say("tst %s, ", R(wide, n));
            else if (what == 1 && n == 31 && !move_makes(wide, number)) say("mov %s, ", SP(wide, d));
            else say("%s %s, %s, ", NAMES[what], name_of(wide, d, what != 3).text, R(wide, n));
            say_number(out, number);
            return true;
        }
        case 0x25: {
            unsigned what = BITS(30, 29), shift = BITS(22, 21) * 16, part = BITS(20, 5);
            if (what == 1 || (!wide && shift > 16)) return false;
            uint64_t number = (uint64_t)part << shift;
            if (what == 3 || (part == 0 && shift) || (what == 0 && !wide && part == 0xffff)) {
                say("%s %s, ", what == 3 ? "movk" : what ? "movz" : "movn", R(wide, d));
                say_number(out, part);
                if (shift) say(", lsl #%u", shift);
            } else {
                say("mov %s, ", R(wide, d));
                if (what) say_number(out, number); else say_signed(out, wide ? (int64_t)~number : (int32_t)~(uint32_t)number);
            }
            return true;
        }
        case 0x26: {   /* some of the bits of a number */
            unsigned what = BITS(30, 29), from = BITS(21, 16), last = BITS(15, 10), size = wide ? 64 : 32;
            if (what == 3 || BIT(22) != wide || (!wide && (from > 31 || last > 31))) return false;
            const char *to = "";
            if (what == 1) {
                if (last < from && n == 31) say("bfc %s, #%u, #%u", R(wide, d), size - from, last + 1);
                else if (last < from) say("bfi %s, %s, #%u, #%u", R(wide, d), R(wide, n), size - from, last + 1);
                else say("bfxil %s, %s, #%u, #%u", R(wide, d), R(wide, n), from, last - from + 1);
                return true;
            }
            if (from == 0 && last == 7) to = what ? "uxtb" : "sxtb";
            else if (from == 0 && last == 15) to = what ? "uxth" : "sxth";
            else if (from == 0 && last == 31 && what == 0 && wide) to = "sxtw";
            if (*to && !(what && wide)) say("%s %s, %s", to, R(wide, d), R(false, n));
            else if (what && last != size - 1 && last + 1 == from) say("lsl %s, %s, #%u", R(wide, d), R(wide, n), size - from);
            else if (last == size - 1) say("%s %s, %s, #%u", what ? "lsr" : "asr", R(wide, d), R(wide, n), from);
            else if (last < from) say("%cbfiz %s, %s, #%u, #%u", what ? 'u' : 's', R(wide, d), R(wide, n), size - from, last + 1);
            else say("%cbfx %s, %s, #%u, #%u", what ? 'u' : 's', R(wide, d), R(wide, n), from, last - from + 1);
            return true;
        }
        case 0x27:
            if (BITS(30, 29) || BIT(21) || BIT(22) != wide || (!wide && BIT(15))) return false;
            if (n == BITS(20, 16)) say("ror %s, %s, #%u", R(wide, d), R(wide, n), BITS(15, 10));
            else say("extr %s, %s, %s, #%u", R(wide, d), R(wide, n), R(wide, BITS(20, 16)), BITS(15, 10));
            return true;
        default: return false;
    }
}

/* Instructions for the system: hints, barriers, registers of the processor. */
static bool of_the_system(Instruction *out, uint32_t w) {
    unsigned what = BITS(11, 5);
    if ((w & 0xfffff01f) == 0xd503201f) {
        /* the number has 7 bits in the instruction (11 to 5) */
        static const struct { uint8_t number; const char *name; } HINTS[] = {
            { 0, "nop" }, { 1, "yield" }, { 2, "wfe" }, { 3, "wfi" }, { 4, "sev" }, { 5, "sevl" }, { 7, "xpaclri" }, { 8, "pacia1716" }, { 10, "pacib1716" }, { 12, "autia1716" },
            { 14, "autib1716" }, { 16, "esb" }, { 20, "csdb" }, { 24, "paciaz" }, { 25, "paciasp" }, { 26, "pacibz" }, { 27, "pacibsp" }, { 28, "autiaz" }, { 29, "autiasp" },
            { 30, "autibz" }, { 31, "autibsp" }, { 32, "bti" }, { 34, "bti c" }, { 36, "bti j" }, { 38, "bti jc" } };
        for (size_t i = 0; i < sizeof(HINTS) / sizeof(HINTS[0]); i++) if (HINTS[i].number == what) { say("%s", HINTS[i].name); return true; }
        say("hint #%u", what);
        return true;
    }
    if ((w & 0xfffff01f) == 0xd503301f) {
        static const char *const WHICH[16] = { NULL, "oshld", "oshst", "osh", NULL, "nshld", "nshst", "nsh", NULL, "ishld", "ishst", "ish", NULL, "ld", "st", "sy" };
        unsigned kind = BITS(7, 5), option = BITS(11, 8);
        if (kind == 2) { if (option == 15) say("clrex"); else say("clrex #%u", option); return true; }
        if (kind == 6) { if (option == 15) say("isb"); else say("isb #%u", option); return true; }
        if (kind != 4 && kind != 5) return false;
        if (kind == 4 && (option == 0 || option == 4)) { say("%s", option ? "pssbb" : "ssbb"); return true; }
        if (WHICH[option]) say("%s %s", kind == 4 ? "dsb" : "dmb", WHICH[option]); else say("%s #%u", kind == 4 ? "dsb" : "dmb", option);
        return true;
    }
    unsigned key = BITS(18, 5);   /* op1, CRn, CRm, op2 */
    if (BITS(31, 19) == 0x1aa1) {
        /* four small numbers side by side, 14 bits here and 15 in the table of registers below: a uint16_t is the smallest that they
         * fit in */
        static const struct { uint16_t key; const char *name; } CACHES[] = { { 0x0388, "ic ialluis" }, { 0x03a8, "ic iallu" }, { 0x1ba9, "ic ivau, " }, { 0x03b1, "dc ivac, " },
            { 0x1ba1, "dc zva, " }, { 0x1bd1, "dc cvac, " }, { 0x1bd9, "dc cvau, " }, { 0x1be1, "dc cvap, " }, { 0x1bf1, "dc civac, " } };
        for (size_t i = 0; i < sizeof(CACHES) / sizeof(CACHES[0]); i++) if (CACHES[i].key == key) {
            bool takes = strchr(CACHES[i].name, ',') != NULL;
            if (!takes && BITS(4, 0) != 31) return false;
            say("%s%s", CACHES[i].name, takes ? R(true, BITS(4, 0)) : "");
            return true;
        }
        say("sys #%u, c%u, c%u, #%u", BITS(18, 16), BITS(15, 12), BITS(11, 8), BITS(7, 5));
        if (BITS(4, 0) != 31) say(", %s", R(true, BITS(4, 0)));
        return true;
    }
    if (BITS(31, 22) == 0x354 && BIT(20)) {
        static const struct { uint16_t key; const char *name; } REGISTERS[] = { { 0x5a10, "nzcv" }, { 0x5a20, "fpcr" }, { 0x5a21, "fpsr" }, { 0x5e82, "tpidr_el0" }, { 0x5e83, "tpidrro_el0" },
            { 0x5f00, "cntfrq_el0" }, { 0x5f01, "cntpct_el0" }, { 0x5f02, "cntvct_el0" }, { 0x5801, "ctr_el0" }, { 0x5807, "dczid_el0" }, { 0x4000, "midr_el1" }, { 0x4005, "mpidr_el1" }, { 0x4212, "currentel" } };
        char name[24];
        snprintf(name, sizeof(name), "s%u_%u_c%u_c%u_%u", 2 + BIT(19), BITS(18, 16), BITS(15, 12), BITS(11, 8), BITS(7, 5));
        for (size_t i = 0; i < sizeof(REGISTERS) / sizeof(REGISTERS[0]); i++) if (REGISTERS[i].key == BITS(19, 5)) snprintf(name, sizeof(name), "%s", REGISTERS[i].name);
        if (BIT(21)) say("mrs %s, %s", R(true, BITS(4, 0)), name); else say("msr %s, %s", name, R(true, BITS(4, 0)));
        return true;
    }
    return false;
}

/* Jumps, calls and returns. */
static bool jumps(Instruction *out, uint32_t w) {
    if (BITS(30, 26) == 5) {
        say("%s ", BIT(31) ? "bl" : "b");
        say_target(out, SIGNED(25, 0) * 4, BIT(31) ? FLOW_CALL : FLOW_JUMP);
        return true;
    }
    if (BITS(30, 25) == 0x1a) {
        say("%s %s, ", BIT(24) ? "cbnz" : "cbz", R(BIT(31), BITS(4, 0)));
        say_target(out, SIGNED(23, 5) * 4, FLOW_BRANCH);
        return true;
    }
    if (BITS(30, 25) == 0x1b) {
        say("%s %s, #%u, ", BIT(24) ? "tbnz" : "tbz", R(BIT(31), BITS(4, 0)), BIT(31) << 5 | BITS(23, 19));
        say_target(out, SIGNED(18, 5) * 4, FLOW_BRANCH);
        return true;
    }
    if (BITS(31, 24) == 0x54 && !BIT(4)) {
        say("b.%s ", CONDITIONS[BITS(3, 0)]);
        say_target(out, SIGNED(23, 5) * 4, FLOW_BRANCH);
        return true;
    }
    if (BITS(31, 24) == 0xd4) {
        unsigned kind = BITS(23, 21) << 5 | BITS(4, 0);
        const char *name = kind == 1 ? "svc" : kind == 2 ? "hvc" : kind == 3 ? "smc" : kind == 0x20 ? "brk" : kind == 0x40 ? "hlt" : NULL;
        if (!name) return false;
        say("%s ", name);
        say_number(out, BITS(20, 5));
        if (kind >= 0x20) out->flow = FLOW_STOP;
        return true;
    }
    if (BITS(31, 22) == 0x354) return of_the_system(out, w);
    unsigned n = BITS(9, 5);
    switch (w & 0xfffffc1f) {
        case 0xd61f0000: say("br %s", R(true, n)); out->flow = FLOW_JUMP; return true;
        case 0xd63f0000: say("blr %s", R(true, n)); out->flow = FLOW_CALL; return true;
        case 0xd65f0000: if (n == 30) say("ret"); else say("ret %s", R(true, n)); out->flow = FLOW_RETURN; return true;
        default: break;
    }
    if (w == 0xd69f03e0 || w == 0xd65f0bff || w == 0xd65f0fff) { say("%s", w == 0xd69f03e0 ? "eret" : w == 0xd65f0bff ? "retaa" : "retab"); out->flow = FLOW_RETURN; return true; }
    return false;
}

/* What a load or store is about: "b3", "q0" or an ordinary register */
static Name value_name(bool vector, unsigned size, bool wide, unsigned number) {
    if (!vector) return name_of(wide, number, false);
    Name name;
    snprintf(name.text, sizeof(name.text), "%c%u", "bhsdq"[size], number & 31);
    return name;
}

/* Loading and storing several vectors at once. */
static bool vectors_in_memory(Instruction *out, uint32_t w) {
    static const char *const SIZES[8] = { "8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d" };
    static const struct { uint8_t opcode, registers, step; } FORMS[] = { { 0, 4, 4 }, { 2, 4, 1 }, { 4, 3, 3 }, { 6, 3, 1 }, { 7, 1, 1 }, { 8, 2, 2 }, { 10, 2, 1 } };
    const char *size = SIZES[BITS(11, 10) << 1 | BIT(30)];
    unsigned m = BITS(20, 16), first = BITS(4, 0), count = 0, step = 0, bytes = BIT(30) ? 16 : 8;
    if (BIT(31) || BIT(29)) return false;
    if (BITS(28, 24) == 0x0c && !BIT(21)) {
        for (size_t i = 0; i < sizeof(FORMS) / sizeof(FORMS[0]); i++) if (FORMS[i].opcode == BITS(15, 12)) { count = FORMS[i].registers; step = FORMS[i].step; }
        if (!count || (step > 1 && BITS(11, 10) == 3 && !BIT(30))) return false;
        say("%s%u {", BIT(22) ? "ld" : "st", step);
    } else if (BITS(28, 24) == 0x0d && BIT(22) && BITS(15, 14) == 3 && !BIT(12)) {
        step = (BIT(13) << 1 | BIT(21)) + 1;
        count = step;
        bytes = 1u << BITS(11, 10);
        say("ld%ur {", step);
    } else return false;
    if (!BIT(23) && m) return false;
    for (unsigned i = 0; i < count; i++) say("%s v%u.%s", i ? "," : "", (first + i) & 31, size);
    say(" }, [%s]", SP(true, BITS(9, 5)));
    if (BIT(23)) { if (m == 31) say(", #%u", count * bytes); else say(", %s", R(true, m)); }
    return true;
}

/* What a prfm asks the processor to fetch early */
static void say_hint(Instruction *out, unsigned what) {
    static const char *const FOR[3] = { "pld", "pli", "pst" };
    if (what >> 3 < 3 && (what >> 1 & 3) < 3) say("%sl%u%s, ", FOR[what >> 3], (what >> 1 & 3) + 1, what & 1 ? "strm" : "keep"); else say("#%u, ", what);
}

/* Loading and storing: one register or two, and all the ways to write an address. */
static bool memory(Instruction *out, uint32_t w) {
    unsigned size = BITS(31, 30), t = BITS(4, 0), n = BITS(9, 5), t2 = BITS(14, 10), s = BITS(20, 16);
    bool vector = BIT(26);
    if (BITS(29, 24) == 8) {
        const char *part = size == 0 ? "b" : size == 1 ? "h" : "";
        bool wide = size == 3, load = BIT(22), order = BIT(15);
        switch (BIT(23) << 1 | BIT(21)) {
            case 0:
                if (t2 != 31 || (load && s != 31)) return false;
                if (load) say("ld%sxr%s %s, [%s]", order ? "a" : "", part, R(wide, t), SP(true, n));
                else say("st%sxr%s %s, %s, [%s]", order ? "l" : "", part, R(false, s), R(wide, t), SP(true, n));
                return true;
            case 1:
                if (size < 2) {
                    if (t2 != 31 || s & 1 || t & 1) return false;
                    say("casp%s%s %s, ", load ? "a" : "", order ? "l" : "", R(size, s));
                    say("%s, %s, %s, [%s]", R(size, s + 1), R(size, t), R(size, t + 1), SP(true, n));
                    return true;
                }
                if (load) { if (s != 31) return false; say("ld%sxp %s, %s, [%s]", order ? "a" : "", R(wide, t), R(wide, t2), SP(true, n)); }
                else say("st%sxp %s, %s, %s, [%s]", order ? "l" : "", R(false, s), R(wide, t), R(wide, t2), SP(true, n));
                return true;
            case 2:
                if (t2 != 31 || s != 31) return false;
                say("%s%s %s, [%s]", load ? (order ? "ldar" : "ldlar") : order ? "stlr" : "stllr", part, R(wide, t), SP(true, n));
                return true;
            default:
                if (t2 != 31) return false;
                say("cas%s%s%s %s, %s, [%s]", load ? "a" : "", order ? "l" : "", part, R(wide, s), R(wide, t), SP(true, n));
                return true;
        }
    }
    if (BITS(29, 27) == 3 && BITS(25, 24) == 0) {   /* a constant near the code */
        if (vector ? size == 3 : false) return false;
        if (size == 3) { say("prfm "); say_hint(out, t); say_target(out, SIGNED(23, 5) * 4, FLOW_DATA); return true; }
        say("%s %s, ", size == 2 && !vector ? "ldrsw" : "ldr", value_name(vector, size + 2, size > 0, t).text);
        say_target(out, SIGNED(23, 5) * 4, FLOW_DATA);
        out->data_size = vector ? 4 << size : size == 1 ? 8 : 4;
        return true;
    }
    if (BITS(29, 27) == 5 && !BIT(25)) {
        unsigned mode = BITS(24, 23), shift = vector ? size + 2 : size == 2 ? 3 : 2;
        bool load = BIT(22), sign = !vector && size == 1;
        if (size == 3 || (sign && (!load || mode == 0))) return false;
        int64_t distance = SIGNED(21, 15) * (1 << shift);
        say("%s%s%s ", load ? "ld" : "st", mode == 0 ? "np" : "p", sign ? "sw" : "");
        say("%s, %s, [%s", value_name(vector, size + 2, size > 0, t).text, value_name(vector, size + 2, size > 0, t2).text, SP(true, n));
        if (mode == 1) { say("], "); say_signed(out, distance); return true; }
        if (distance || mode == 3) { say(", "); say_signed(out, distance); }
        say(mode == 3 ? "]!" : "]");
        return true;
    }
    if (BITS(29, 27) != 7 || BIT(25)) return BITS(29, 27) == 1 && vector ? vectors_in_memory(out, w) : false;
    unsigned what = BITS(23, 22), mode = BITS(11, 10);
    if (!BIT(24) && BIT(21) && mode == 0) {   /* the atomics */
        static const char *const NAMES[8] = { "add", "clr", "eor", "set", "smax", "smin", "umax", "umin" };
        const char *part = size == 0 ? "b" : size == 1 ? "h" : "", *order = what == 0 ? "" : what == 1 ? "l" : what == 2 ? "a" : "al";
        if (vector) return false;
        if (BIT(15)) {
            if (BITS(14, 12) == 0) say("swp%s%s %s, %s, [%s]", order, part, R(size == 3, s), R(size == 3, t), SP(true, n));
            else if (BITS(14, 12) == 4 && what == 2 && s == 31) say("ldapr%s %s, [%s]", part, R(size == 3, t), SP(true, n));
            else return false;
        } else if (t == 31 && what < 2) say("st%s%s%s %s, [%s]", NAMES[BITS(14, 12)], order, part, R(size == 3, s), SP(true, n));
        else say("ld%s%s%s %s, %s, [%s]", NAMES[BITS(14, 12)], order, part, R(size == 3, s), R(size == 3, t), SP(true, n));
        return true;
    }
    if (!BIT(24) && BIT(21) && mode != 2) return false;
    bool near = !BIT(24) && !BIT(21) && mode == 0, user = !BIT(24) && !BIT(21) && mode == 2;
    unsigned shift = size;
    const char *kind = near ? "ur" : user ? "tr" : "r";
    if (vector) {
        if (user || (what > 1 && size)) return false;
        if (what > 1) shift = 4;
        say("%s%s %s, ", what & 1 ? "ld" : "st", kind, value_name(true, shift, false, t).text);
    } else if (what < 2) say("%s%s%s %s, ", what ? "ld" : "st", kind, size == 0 ? "b" : size == 1 ? "h" : "", R(size == 3, t));
    else if (size == 3) {
        if (what == 3 || user || (!BIT(24) && !BIT(21) && mode != 0)) return false;
        say("%s ", near ? "prfum" : "prfm");
        say_hint(out, t);
    } else {
        if (size == 2 && what == 3) return false;
        say("ld%ss%c %s, ", kind, "bhw"[size], R(what == 2, t));
    }
    say("[%s", SP(true, n));
    if (BIT(24)) { unsigned distance = BITS(21, 10) << shift; if (distance) { say(", "); say_number(out, distance); } say("]"); }
    else if (BIT(21)) {
        unsigned extend = BITS(15, 13);
        if (!(extend & 2)) return false;
        say(", %s", R(extend & 1, s));
        if (extend != 3) say(", %s", EXTENDS[extend]);
        if (BIT(12)) say("%s #%u", extend == 3 ? ", lsl" : "", shift);
        say("]");
    } else {
        int64_t distance = SIGNED(20, 12);
        if (mode == 1) { say("], "); say_signed(out, distance); }
        else { if (distance || mode == 3) { say(", "); say_signed(out, distance); } say(mode == 3 ? "]!" : "]"); }
    }
    return true;
}

/* Calculations with registers only. */
static bool with_registers(Instruction *out, uint32_t w) {
    bool wide = BIT(31);
    unsigned d = BITS(4, 0), n = BITS(9, 5), m = BITS(20, 16), what = BITS(30, 29), amount = BITS(15, 10);
    unsigned condition = BITS(15, 12);
    if (BITS(28, 24) == 0x0a) {
        static const char *const NAMES[8] = { "and", "bic", "orr", "orn", "eor", "eon", "ands", "bics" };
        unsigned kind = what << 1 | BIT(21);
        if (!wide && amount > 31) return false;
        if (kind == 2 && n == 31 && !amount && !BITS(23, 22)) { say("mov %s, %s", R(wide, d), R(wide, m)); return true; }
        if (kind == 3 && n == 31) say("mvn %s, %s", R(wide, d), R(wide, m));
        else if (kind == 6 && d == 31) say("tst %s, %s", R(wide, n), R(wide, m));
        else say("%s %s, %s, %s", NAMES[kind], R(wide, d), R(wide, n), R(wide, m));
        if (amount || BITS(23, 22)) say(", %s #%u", SHIFTS[BITS(23, 22)], amount);
        return true;
    }
    if (BITS(28, 24) == 0x0b) {
        bool minus = what >> 1, flags = what & 1;
        if (!BIT(21)) {
            if (BITS(23, 22) == 3 || (!wide && amount > 31)) return false;
            if (flags && d == 31) say("%s %s, %s", minus ? "cmp" : "cmn", R(wide, n), R(wide, m));
            else if (minus && n == 31) say("neg%s %s, %s", flags ? "s" : "", R(wide, d), R(wide, m));
            else say("%s%s %s, %s, %s", minus ? "sub" : "add", flags ? "s" : "", R(wide, d), R(wide, n), R(wide, m));
            if (amount || BITS(23, 22)) say(", %s #%u", SHIFTS[BITS(23, 22)], amount);
            return true;
        }
        unsigned extend = BITS(15, 13), shift = BITS(12, 10);
        if (BITS(23, 22) || shift > 4) return false;
        bool wide_m = wide && (extend & 3) == 3;
        if (flags && d == 31) say("%s %s, %s", minus ? "cmp" : "cmn", SP(wide, n), R(wide_m, m));
        else say("%s%s %s, %s, %s", minus ? "sub" : "add", flags ? "s" : "", name_of(wide, d, !flags).text, SP(wide, n), R(wide_m, m));
        if (extend == (wide ? 3u : 2u) && (n == 31 || (d == 31 && !flags))) { if (shift) say(", lsl #%u", shift); return true; }
        say(", %s", EXTENDS[extend]);
        if (shift) say(" #%u", shift);
        return true;
    }
    if (BITS(28, 24) == 0x1b) {
        unsigned kind = BITS(23, 21), a = BITS(14, 10);
        bool minus = BIT(15);
        if (what) return false;
        if (kind == 0) {
            if (a == 31) say("%s %s, %s, %s", minus ? "mneg" : "mul", R(wide, d), R(wide, n), R(wide, m));
            else { say("%s %s, %s, ", minus ? "msub" : "madd", R(wide, d), R(wide, n)); say("%s, %s", R(wide, m), R(wide, a)); }
            return true;
        }
        if (!wide) return false;
        char sign = kind & 4 ? 'u' : 's';
        if ((kind & 3) == 1) {
            if (a == 31) say("%cm%sl %s, %s, %s", sign, minus ? "neg" : "ul", R(true, d), R(false, n), R(false, m));
            else { say("%cm%sl %s, %s, ", sign, minus ? "sub" : "add", R(true, d), R(false, n)); say("%s, %s", R(false, m), R(true, a)); }
            return true;
        }
        if ((kind & 3) != 2 || minus) return false;
        say("%cmulh %s, %s, %s", sign, R(true, d), R(true, n), R(true, m));   /* the 4th register doesn't count */
        return true;
    }
    if (BITS(28, 24) != 0x1a) return false;
    switch (BITS(23, 21)) {
        case 0:
            if (amount) return false;
            if (n == 31 && what >> 1) say("ngc%s %s, %s", what & 1 ? "s" : "", R(wide, d), R(wide, m));
            else say("%s%s %s, %s, %s", what >> 1 ? "sbc" : "adc", what & 1 ? "s" : "", R(wide, d), R(wide, n), R(wide, m));
            return true;
        case 2:
            if (!(what & 1) || BIT(10) || BIT(4)) return false;
            say("%s %s, ", what >> 1 ? "ccmp" : "ccmn", R(wide, n));
            if (BIT(11)) say("#%u", m); else say("%s", R(wide, m));
            say(", #%u, %s", BITS(3, 0), CONDITIONS[condition]);
            return true;
        case 4: {
            static const char *const NAMES[4] = { "csel", "csinc", "csinv", "csneg" }, *const SHORT[4] = { "", "cinc", "cinv", "cneg" };
            unsigned kind = (what & 2) | BIT(10);
            if (what & 1 || BIT(11)) return false;
            if (kind && n == m && condition < 14) {
                const char *other = CONDITIONS[condition ^ 1];
                if (n == 31 && kind < 3) say("%s %s, %s", kind == 1 ? "cset" : "csetm", R(wide, d), other);
                else say("%s %s, %s, %s", SHORT[kind], R(wide, d), R(wide, n), other);
            } else say("%s %s, %s, %s, %s", NAMES[kind], R(wide, d), R(wide, n), R(wide, m), CONDITIONS[condition]);
            return true;
        }
        case 6: {
            if (what & 1) return false;
            if (what == 0) {
                static const char *const NAMES[12] = { NULL, NULL, "udiv", "sdiv", NULL, NULL, NULL, NULL, "lsl", "lsr", "asr", "ror" };
                if (amount >= 16 && amount < 24) {
                    if (wide != ((amount & 3) == 3)) return false;
                    say("crc32%s%c %s, %s, %s", amount & 4 ? "c" : "", "bhwx"[amount & 3], R(false, d), R(false, n), R(wide, m));
                    return true;
                }
                if (amount > 11 || !NAMES[amount]) return false;
                say("%s %s, %s, %s", NAMES[amount], R(wide, d), R(wide, n), R(wide, m));
                return true;
            }
            const char *const NAMES[6] = { "rbit", "rev16", wide ? "rev32" : "rev", wide ? "rev" : NULL, "clz", "cls" };
            if (m || amount > 5 || !NAMES[amount]) return false;
            say("%s %s, %s", NAMES[amount], R(wide, d), R(wide, n));
            return true;
        }
        default: return false;
    }
}

/* The decimals that fit in 8 bits of an instruction */
static double short_decimal(unsigned bits) {
    double number = (16 + (bits & 15)) / 16.0;
    int power = (int)((bits >> 4 & 7) ^ 4) - 3;
    for (; power > 0; power--) number *= 2;
    for (; power < 0; power++) number /= 2;
    return bits & 0x80 ? -number : number;
}

/* Calculations with decimals. */
static bool decimals(Instruction *out, uint32_t w) {
    unsigned type = BITS(23, 22), d = BITS(4, 0), n = BITS(9, 5), m = BITS(20, 16);
    const char size = "sd?h"[type];
    if (BIT(30) || BIT(29)) return false;
    if (BIT(24)) {
        static const char *const NAMES[4] = { "fmadd", "fmsub", "fnmadd", "fnmsub" };
        if (BIT(31) || type == 2) return false;
        say("%s %c%u, %c%u, %c%u, %c%u", NAMES[BIT(21) << 1 | BIT(15)], size, d, size, n, size, m, size, BITS(14, 10));
        return true;
    }
    static const char *const TO[4] = { "fcvtn", "fcvtp", "fcvtm", "fcvtz" };
    bool wide = BIT(31);
    unsigned round = BITS(20, 19), what = BITS(18, 16);
    if (!BIT(21)) {   /* with some of the bits after the point */
        unsigned bits = 64 - BITS(15, 10);
        if (type == 2 || (!wide && bits > 32)) return false;
        if (round == 0 && (what == 2 || what == 3)) say("%ccvtf %c%u, %s, #%u", what == 2 ? 's' : 'u', size, d, R(wide, n), bits);
        else if (round == 3 && what < 2) say("fcvtz%c %s, %c%u, #%u", what ? 'u' : 's', R(wide, d), size, n, bits);
        else return false;
        return true;
    }
    if (BITS(15, 10) == 0) {
        if (type == 2) {
            if (!wide || round != 1 || what < 6) return false;
            if (what == 6) say("fmov %s, v%u.d[1]", R(true, d), n); else say("fmov v%u.d[1], %s", d, R(true, n));
            return true;
        }
        if (what < 2) say("%s%c %s, %c%u", TO[round], what ? 'u' : 's', R(wide, d), size, n);
        else if (round) return false;
        else if (what < 4) say("%ccvtf %c%u, %s", what == 2 ? 's' : 'u', size, d, R(wide, n));
        else if (what < 6) say("fcvta%c %s, %c%u", what == 4 ? 's' : 'u', R(wide, d), size, n);
        else if (type != 3 && wide != (type == 1)) return false;
        else if (what == 6) say("fmov %s, %c%u", R(wide, d), size, n);
        else say("fmov %c%u, %s", size, d, R(wide, n));
        return true;
    }
    if (wide || type == 2) return false;
    if (BITS(14, 10) == 0x10) {
        static const char *const NAMES[16] = { "fmov", "fabs", "fneg", "fsqrt", NULL, NULL, NULL, NULL, "frintn", "frintp", "frintm", "frintz", "frinta", NULL, "frintx", "frinti" };
        unsigned opcode = BITS(20, 15);
        if (opcode >= 4 && opcode < 8) {
            if (opcode == 6 || (opcode & 3) == type) return false;
            say("fcvt %c%u, %c%u", "sd?h"[opcode & 3], d, size, n);
            return true;
        }
        if (opcode > 15 || !NAMES[opcode]) return false;
        say("%s %c%u, %c%u", NAMES[opcode], size, d, size, n);
        return true;
    }
    if (BITS(15, 10) == 8) {
        if (d & 7) return false;
        say("fcmp%s %c%u, ", d & 16 ? "e" : "", size, n);
        if (d & 8) { if (m) return false; say("#0.0"); } else say("%c%u", size, m);
        return true;
    }
    if (BITS(12, 10) == 4) { if (n) return false; say("fmov %c%u, #%.8f", size, d, short_decimal(BITS(20, 13))); return true; }
    switch (BITS(11, 10)) {
        case 1: say("fccmp%s %c%u, %c%u, #%u, %s", BIT(4) ? "e" : "", size, n, size, m, BITS(3, 0), CONDITIONS[BITS(15, 12)]); return true;
        case 2: {
            static const char *const NAMES[9] = { "fmul", "fdiv", "fadd", "fsub", "fmax", "fmin", "fmaxnm", "fminnm", "fnmul" };
            if (BITS(15, 12) > 8) return false;
            say("%s %c%u, %c%u, %c%u", NAMES[BITS(15, 12)], size, d, size, n, size, m);
            return true;
        }
        case 3: say("fcsel %c%u, %c%u, %c%u, %s", size, d, size, n, size, m, CONDITIONS[BITS(15, 12)]); return true;
        default: return false;
    }
}

/* Many numbers at once, in a register of 16 bytes */
static bool vectors(Instruction *out, uint32_t w) {
    static const char *const ALL[8] = { "8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d" };
    /* a bool counts as 0 or 1, so these two also choose from the tables below: ALL[... | full], NAMES[u] */
    bool full = BIT(30), u = BIT(29);
    unsigned d = BITS(4, 0), n = BITS(9, 5), m = BITS(20, 16), size = BITS(23, 22);
    const char *arrange = ALL[size << 1 | full], *next = size < 3 ? ALL[(size + 1) << 1 | 1] : "";
    if (BIT(31)) return false;
    if (BIT(28)) {   /* one number, in a vector register */
        if (!full) return false;
        if (BITS(28, 24) == 0x1e && BITS(21, 17) == 0x10 && BITS(11, 10) == 2) {
            unsigned what = BITS(16, 12);
            char one = size & 1 ? 'd' : 's';
            if (what == 0x1d && size < 2) say("%ccvtf %c%u, %c%u", u ? 'u' : 's', one, d, one, n);
            else if (what == 0x1b && size > 1) say("fcvtz%c %c%u, %c%u", u ? 'u' : 's', one, d, one, n);
            else return false;
            return true;
        }
        if (BITS(28, 24) == 0x1e && BITS(23, 21) == 0 && BITS(15, 10) == 1 && !u && m & 15) {
            int part = __builtin_ctz(m);
            say("mov %c%u, v%u.%c[%u]", "bhsd"[part], d, n, "bhsd"[part], m >> (part + 1));
            return true;
        }
        if (BITS(28, 22) == 0x7d && BIT(10) && (BITS(15, 11) == 0 || (BITS(15, 11) == 10 && !u))) {
            unsigned both = BITS(22, 16);
            say("%s d%u, d%u, #%u", BIT(14) ? "shl" : u ? "ushr" : "sshr", d, n, BIT(14) ? both - 64 : 128 - both);
            return true;
        }
        if (!u && BITS(28, 10) == 0x7bc6e) { say("addp d%u, v%u.2d", d, n); return true; }
        return false;
    }
    if (BIT(24)) {
        if (BIT(23) || !BIT(10)) return false;
        unsigned high = BITS(22, 19), what = BITS(15, 11);
        if (high == 0) {   /* the same number everywhere */
            unsigned mode = BITS(15, 12), number = BITS(18, 16) << 5 | BITS(9, 5);
            if (BIT(11)) return false;
            if (mode == 15) { if (u && !full) return false; say("fmov v%u.%s, #%.8f", d, u ? "2d" : full ? "4s" : "2s", short_decimal(number)); return true; }
            if (mode == 14) {
                if (!u) { say("movi v%u.%s, #%u", d, full ? "16b" : "8b", number); return true; }
                uint64_t all = 0;
                for (int i = 0; i < 8; i++) if (number >> i & 1) all |= 0xffULL << (i * 8);
                if (full) say("movi v%u.2d, ", d); else say("movi d%u, ", d);
                say("#0x%016llx", (unsigned long long)all);
                return true;
            }
            const char *name = mode < 12 && mode & 1 ? (u ? "bic" : "orr") : u ? "mvni" : "movi";
            bool half = mode >= 8 && mode < 12;
            say("%s v%u.%s, #%u", name, d, half ? (full ? "8h" : "4h") : full ? "4s" : "2s", number);
            if (mode >= 12) say(", msl #%u", mode & 1 ? 16 : 8);
            else if (mode >> 1 & (half ? 1 : 3)) say(", lsl #%u", (mode >> 1 & (half ? 1 : 3)) * 8);
            return true;
        }
        unsigned part = 31 - (unsigned)__builtin_clz(high), both = BITS(22, 16), bits = 8u << part;
        const char *shape = ALL[part << 1 | full], *wider = part < 3 ? ALL[(part + 1) << 1 | 1] : NULL;
        unsigned right = 2 * bits - both, left = both - bits;
        static const char *const RIGHT[2][7] = { { "sshr", "ssra", "srshr", "srsra", NULL, NULL, NULL }, { "ushr", "usra", "urshr", "ursra", "sri", NULL, NULL } };
        if (part == 3 && !full && what < 0x10) return false;
        if (!(what & 1) && what < 10 && RIGHT[u][what / 2]) { say("%s v%u.%s, v%u.%s, #%u", RIGHT[u][what / 2], d, shape, n, shape, right); return true; }
        if (what == 10) { say("%s v%u.%s, v%u.%s, #%u", u ? "sli" : "shl", d, shape, n, shape, left); return true; }
        if (!wider) return false;
        if (what == 0x10 && !u) { say("shrn%s v%u.%s, v%u.%s, #%u", full ? "2" : "", d, shape, n, wider, right); return true; }
        if (what == 0x14) {
            say("%cs%sll%s v%u.%s, v%u.%s", u ? 'u' : 's', "h", full ? "2" : "", d, wider, n, shape);
            say(", #%u", left);
            return true;
        }
        return false;
    }
    if (!BIT(21)) {
        if (BIT(15)) return false;
        if (BIT(10) && size == 0) {   /* one of the numbers to all, or to and from an ordinary register */
            if (!(m & 15)) return false;
            unsigned part = (unsigned)__builtin_ctz(m), which = m >> (part + 1), what = BITS(14, 11);
            const char letter = "bhsd"[part];
            if (u) { if (!full) return false; say("mov v%u.%c[%u], v%u.%c[%u]", d, letter, which, n, letter, what >> part); return true; }
            if (what == 0) { if (part == 3 && !full) return false; say("dup v%u.%s, v%u.%c[%u]", d, ALL[part << 1 | full], n, letter, which); return true; }
            if (what == 1) { if (part == 3 && !full) return false; say("dup v%u.%s, %s", d, ALL[part << 1 | full], R(part == 3, n)); return true; }
            if (what == 3) { if (!full) return false; say("mov v%u.%c[%u], %s", d, letter, which, R(part == 3, n)); return true; }
            if (what == 5) { if (part > (full ? 2u : 1u)) return false; say("smov %s, v%u.%c[%u]", R(full, d), n, letter, which); return true; }
            if (what == 7) { if (full != (part == 3)) return false; say("%s %s, v%u.%c[%u]", part >= 2 ? "mov" : "umov", R(full, d), n, letter, which); return true; }
            return false;
        }
        if (!u && BITS(11, 10) == 2) {
            static const char *const NAMES[8] = { NULL, "uzp1", "trn1", "zip1", NULL, "uzp2", "trn2", "zip2" };
            if (!NAMES[BITS(14, 12)] || (size == 3 && !full)) return false;
            say("%s v%u.%s, v%u.%s, v%u.%s", NAMES[BITS(14, 12)], d, arrange, n, arrange, m, arrange);
            return true;
        }
        if (size == 0 && u && !BIT(10)) { if (!full && BIT(14)) return false; say("ext v%u.%s, v%u.%s, v%u.%s, #%u", d, arrange, n, arrange, m, arrange, BITS(14, 11)); return true; }
        if (size == 0 && !u && BITS(11, 10) == 0) {
            say("%s v%u.%s, {", BIT(12) ? "tbx" : "tbl", d, arrange);
            for (unsigned i = 0; i <= BITS(14, 13); i++) say("%s v%u.16b", i ? "," : "", (n + i) & 31);
            say(" }, v%u.%s", m, arrange);
            return true;
        }
        return false;
    }
    unsigned what = BITS(16, 12);
    if (BITS(11, 10) == 2 && BITS(21, 17) == 0x10) {
        static const char *const NAMES[2][12] = { { "rev64", "rev16", "saddlp", NULL, "cls", "cnt", "sadalp", NULL, "cmgt", "cmeq", "cmlt", "abs" }, { "rev32", NULL, "uaddlp", NULL, "clz", "mvn", "uadalp", NULL, "cmge", "cmle", NULL, "neg" } };
        static const char *const FLOATS[2][2][8] = { { { "frintn", "frintm", "fcvtns", "fcvtms", "fcvtas", "scvtf", NULL, NULL }, { "frintp", "frintz", "fcvtps", "fcvtzs", NULL, NULL, NULL, NULL } },
            { { "frinta", "frintx", "fcvtnu", "fcvtmu", "fcvtau", "ucvtf", NULL, NULL }, { NULL, "frinti", "fcvtpu", "fcvtzu", NULL, NULL, NULL, "fsqrt" } } };
        if (what < 12) {
            const char *name = NAMES[u][what];
            if (!name) return false;
            if (what == 5) { if (u && size == 1) name = "rbit"; else if (size) return false; arrange = ALL[full]; }
            else if (what == 0 ? size >= (u ? 2u : 3u) : what == 1 ? size > 0 : what < 8 ? size == 3 : size == 3 && !full) return false;
            if (what == 2 || what == 6) say("%s v%u.%s, v%u.%s", name, d, ALL[(size + 1) << 1 | full], n, arrange);
            else say("%s v%u.%s, v%u.%s%s", name, d, arrange, n, arrange, what >= 8 && what < 11 ? ", #0" : "");
            return true;
        }
        if (what == 0x12 && size < 3 && !u) { say("xtn%s v%u.%s, v%u.%s", full ? "2" : "", d, arrange, n, next); return true; }
        if (what == 0x0f && size > 1) { if (size == 3 && !full) return false; say("%s v%u.%s, v%u.%s", u ? "fneg" : "fabs", d, arrange, n, arrange); return true; }
        if (what >= 0x18) {
            const char *name = FLOATS[u][size >> 1][what - 0x18], *shape = ALL[(2 + (size & 1)) << 1 | full];
            if (!name || (size & 1 && !full)) return false;
            say("%s v%u.%s, v%u.%s", name, d, shape, n, shape);
            return true;
        }
        if (!u && (what == 0x16 || what == 0x17) && size < 2) {
            const char *small = ALL[(1 + size) << 1 | full], *big = ALL[(2 + size) << 1 | 1];
            say("%s%s v%u.%s, v%u.%s", what == 0x16 ? "fcvtn" : "fcvtl", full ? "2" : "", d, what == 0x16 ? small : big, n, what == 0x16 ? big : small);
            return true;
        }
        return false;
    }
    if (BITS(11, 10) == 2 && BITS(21, 17) == 0x18) {   /* all the numbers of one register together */
        const char *name = what == 3 ? (u ? "uaddlv" : "saddlv") : what == 0x0a ? (u ? "umaxv" : "smaxv") : what == 0x1a ? (u ? "uminv" : "sminv") : what == 0x1b && !u ? "addv" : NULL;
        if (!name || size == 3 || (size == 2 && !full)) return false;
        say("%s %c%u, v%u.%s", name, "bhsd"[size + (what == 3)], d, n, arrange);
        return true;
    }
    what = BITS(15, 11);
    if (BIT(10)) {
        static const char *const SAME[2][24] = {
            { "shadd", "sqadd", "srhadd", "", "shsub", "sqsub", "cmgt", "cmge", "sshl", "sqshl", "srshl", "sqrshl", "smax", "smin", "sabd", "saba", "add", "cmtst", "mla", "mul", "smaxp", "sminp", "sqdmulh", "addp" },
            { "uhadd", "uqadd", "urhadd", "", "uhsub", "uqsub", "cmhi", "cmhs", "ushl", "uqshl", "urshl", "uqrshl", "umax", "umin", "uabd", "uaba", "sub", "cmeq", "mls", "pmul", "umaxp", "uminp", "sqrdmulh", NULL } };
        static const char *const LOGIC[8] = { "and", "bic", "orr", "orn", "eor", "bsl", "bit", "bif" };
        static const char *const FLOATS[2][2][8] = { { { "fmaxnm", "fmla", "fadd", "fmulx", "fcmeq", NULL, "fmax", "frecps" }, { "fminnm", "fmls", "fsub", NULL, NULL, NULL, "fmin", "frsqrts" } },
            { { "fmaxnmp", NULL, "faddp", "fmul", "fcmge", "facge", "fmaxp", "fdiv" }, { "fminnmp", NULL, "fabd", NULL, "fcmgt", "facgt", "fminp", NULL } } };
        const char *name;
        if (what == 3) {
            name = LOGIC[u << 2 | size];
            arrange = ALL[full];
            if (!u && size == 2 && n == m) { say("mov v%u.%s, v%u.%s", d, arrange, n, arrange); return true; }
        } else if (what < 0x18) {
            name = SAME[u][what];
            if (!name) return false;
            bool eight = what == 1 || what == 5 || (what >= 6 && what <= 11) || what == 0x10 || what == 0x11 || (what == 0x17 && !u);
            if (size == 3 && (!eight || !full)) return false;
            if (what == 0x13 && u && size) return false;
            if (what == 0x16 && size == 0) return false;
        } else {
            name = FLOATS[u][size >> 1][what - 0x18];
            if (!name || (size & 1 && !full)) return false;
            arrange = ALL[(2 + (size & 1)) << 1 | full];
        }
        say("%s v%u.%s, v%u.%s, v%u.%s", name, d, arrange, n, arrange, m, arrange);
        return true;
    }
    if (BITS(11, 10) == 0 && size < 3) {   /* two sizes in one instruction */
        static const char *const NAMES[2][16] = {
            { "saddl", "saddw", "ssubl", "ssubw", "addhn", "sabal", "subhn", "sabdl", "smlal", NULL, "smlsl", NULL, "smull", NULL, "pmull", NULL },
            { "uaddl", "uaddw", "usubl", "usubw", "raddhn", "uabal", "rsubhn", "uabdl", "umlal", NULL, "umlsl", NULL, "umull", NULL, NULL, NULL } };
        what = BITS(15, 12);
        const char *name = NAMES[u][what];
        if (!name || (what == 14 && size)) return false;
        bool narrow = what == 4 || what == 6, first = narrow || what == 1 || what == 3;
        say("%s%s v%u.%s, v%u.%s, v%u.%s", name, full ? "2" : "", d, narrow ? arrange : next, n, first ? next : arrange, m, narrow ? next : arrange);
        return true;
    }
    return false;
}

/* One instruction. The bits 28 to 25 say which group it's in, and one of the functions above takes it apart. false from there means that it
 * isn't one. */
size_t decode_arm64(Instruction *out) {
    if (out->left < 4) return 0;
    uint32_t w = (uint32_t)out->bytes[0] | (uint32_t)out->bytes[1] << 8 | (uint32_t)out->bytes[2] << 16 | (uint32_t)out->bytes[3] << 24;
    bool known = false;
    switch (BITS(28, 25)) {
        case 8: case 9: known = with_numbers(out, w); break;
        case 10: case 11: known = jumps(out, w); break;
        case 4: case 6: case 12: case 14: known = memory(out, w); break;
        case 5: case 13: known = with_registers(out, w); break;
        case 7: case 15: known = !BIT(30) && BITS(29, 28) == 1 && BITS(28, 25) == 15 ? decimals(out, w) : vectors(out, w); break;
        default: if (w >> 16 == 0) { say("udf #%u", w); out->flow = FLOW_STOP; known = true; } break;
    }
    return known ? 4 : 0;
}

/* ARM64 makes an address in two steps: adrp x0, page, and then add x0, x0, #rest, or a load from [x0, #rest]. pages: what an
 * adrp put into each of the 32 registers, + 1 (0: nothing). The answer: the address that this instruction makes, or 0. */
uint64_t arm64_second_step(uint64_t *pages, const Instruction *now) {
    uint32_t w = (uint32_t)now->bytes[0] | (uint32_t)now->bytes[1] << 8 | (uint32_t)now->bytes[2] << 16 | (uint32_t)now->bytes[3] << 24;
    unsigned to = w & 31, from = w >> 5 & 31;
    uint64_t made = 0;
    if ((w & 0xffc00000) == 0x91000000 && pages[from]) made = pages[from] - 1 + (w >> 10 & 0xfff);
    else if ((w & 0x3f000000) == 0x39000000 && pages[from]) made = pages[from] - 1 + ((uint64_t)(w >> 10 & 0xfff) << (w >> 30));
    if (now->flow == FLOW_CALL) for (int i = 0; i < 19; i++) pages[i] = 0;   /* a call may change these */
    if ((w & 0x9f000000) == 0x90000000) { pages[to] = (uint64_t)now->target + 1; return 0; }
    pages[to] = 0;   /* most instructions write the register that's named first; for the others this only loses a note */
    if ((w & 0x3a000000) == 0x28000000) pages[w >> 10 & 31] = 0;
    return made;
}
