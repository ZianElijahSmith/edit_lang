/* 32-bit ARM code, up to ARMv7-A with VFPv4: the Raspberry Pi 2 (Cortex-A7), the first ones (A, B, B+, Zero: ARM1176),
 * and everything older, like the ARM7TDMI. Both sets: ARM (4 bytes each) and Thumb (2 or 4 bytes). Not NEON.
 *
 * This file, disassemble_arm.c, is used by disassemble.c. What they use is declared in disassemble.h. */
#include "disassemble.h"

#include <stdio.h>
#include <string.h>

#define say(...) instruction_say(out, __VA_ARGS__)
/* An instruction is always called w here, a uint32_t. BITS(7, 4) cuts out bits 7 to 4. 2u << (high - low) and not 1u << (high - low + 1):
 * for all 32 bits that would shift by 32, which C doesn't define. This one gives 0, and 0 - 1 without a sign is 32 ones. */
#define BITS(high, low) (w >> (low) & ((2u << ((high) - (low))) - 1))
#define BIT(n) (w >> (n) & 1)

static const char *const REGISTERS[16] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc" };
static const char *const CONDITIONS[16] = { "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "", "" };
static const char *const SHIFTS[4] = { "lsl", "lsr", "asr", "ror" };
#define R(high, low) REGISTERS[BITS(high, low)]

/* A number with a #. Big ones in hex. */
static void say_number(Instruction *out, uint32_t number) { say(number < 1000 ? "#%u" : "#0x%x", number); }

/* {r0, r1, lr}: each bit of the number is one register. */
static void say_registers(Instruction *out, uint32_t set) {
    bool first = true;
    say("{");
    for (int i = 0; i < 16; i++) if (set >> i & 1) { say("%s%s", first ? "" : ", ", REGISTERS[i]); first = false; }
    say("}");
}

/* ", lsl #2" after a register; type and amount as they are in the instruction */
static void say_shift(Instruction *out, unsigned type, unsigned amount) {
    if (type == 0 && amount == 0) return;
    if (type == 3 && amount == 0) say(", rrx");
    else say(", %s #%u", SHIFTS[type], amount ? amount : 32);
}

/* ARM puts a number of 8 bits into an instruction, and how far to turn it. This gives the number that's meant.
 * Turning means that what falls out on one side comes in on the other. It needs exactly 32 bits and no sign. 0 has to be asked for first,
 * because C doesn't define << 32. */
static uint32_t turned_number(uint32_t w) {
    uint32_t number = w & 0xff, turn = BITS(11, 8) * 2;
    return turn ? number >> turn | number << (32 - turn) : number;
}

/* The address a load or store works on, when it's pc and a fixed distance: a constant that lies after the function */
static void reads_near_pc(Instruction *out, unsigned base, int64_t distance, int size) {
    if (base != 15) return;
    out->flow = FLOW_DATA;
    out->target = (int64_t)(((out->pc & ~3ULL) + (uint64_t)distance) & 0xffffffff);
    out->data_size = size;
}

/* Decimals (VFP). */
static size_t arm_vfp(Instruction *out, uint32_t w, const char *when) {
    bool wide = BIT(8);
    const char kind = wide ? 'd' : 's', *type = wide ? "f64" : "f32";
    /* the number of a register is in two places; which part comes first depends on the size */
    unsigned d = wide ? BIT(22) << 4 | BITS(15, 12) : BITS(15, 12) << 1 | BIT(22);
    unsigned n = wide ? BIT(7) << 4 | BITS(19, 16) : BITS(19, 16) << 1 | BIT(7);
    unsigned m = wide ? BIT(5) << 4 | BITS(3, 0) : BITS(3, 0) << 1 | BIT(5);
    unsigned single_d = BITS(15, 12) << 1 | BIT(22), single_m = BITS(3, 0) << 1 | BIT(5);

    if (BITS(27, 21) == 0x62) {   /* two ordinary registers and a d, or two s */
        if (BITS(7, 6) != 0 || !BIT(4)) return 0;
        if (!wide && single_m == 31) return 0;
        char fpu[24];
        if (wide) snprintf(fpu, sizeof(fpu), "d%u", m); else snprintf(fpu, sizeof(fpu), "s%u, s%u", single_m, single_m + 1);
        if (BIT(20)) say("vmov%s %s, %s, %s", when, R(15, 12), R(19, 16), fpu);
        else say("vmov%s %s, %s, %s", when, fpu, R(15, 12), R(19, 16));
        return 4;
    }
    if (BITS(27, 25) == 6) {      /* loads and stores */
        unsigned mode = BIT(24) << 2 | BIT(23) << 1 | BIT(21), words = BITS(7, 0);
        const char *name = BIT(20) ? "ldr" : "str";
        if ((mode & 5) == 4) {
            say("v%s%s %c%u, [%s", name, when, kind, d, R(19, 16));
            if (words || !BIT(23)) say(", #%s%u", BIT(23) ? "" : "-", words * 4);
            say("]");
            reads_near_pc(out, BITS(19, 16), BIT(23) ? (int64_t)words * 4 : -(int64_t)words * 4, wide ? 8 : 4);
            return 4;
        }
        unsigned count = wide ? words / 2 : words;
        if ((mode != 2 && mode != 3 && mode != 5) || count == 0 || (wide && words % 2) || count > 16 * (wide ? 1u : 2u) || d + count > 32) return 0;
        if (mode == 3 && BITS(19, 16) == 13 && BIT(20)) say("vpop%s {", when);
        else if (mode == 5 && BITS(19, 16) == 13 && !BIT(20)) say("vpush%s {", when);
        else say("v%sm%s%s %s%s, {", BIT(20) ? "ld" : "st", mode == 5 ? "db" : "ia", when, R(19, 16), mode == 2 ? "" : "!");
        for (unsigned i = 0; i < count; i++) say("%s%c%u", i ? ", " : "", kind, d + i);
        say("}");
        return 4;
    }
    if (BIT(4)) {                 /* one register, or the flags */
        if (BITS(27, 24) != 14 || BITS(6, 5) != 0 || BITS(3, 0) != 0) return 0;
        if (!wide && BITS(23, 21) == 0) {
            if (BIT(20)) say("vmov%s %s, s%u", when, R(15, 12), n); else say("vmov%s s%u, %s", when, n, R(15, 12));
            return 4;
        }
        if (!wide && BITS(23, 21) == 7 && !BIT(7)) {
            static const char *const SYSTEM[16] = { [0] = "fpsid", [1] = "fpscr", [6] = "mvfr1", [7] = "mvfr0", [8] = "fpexc", [9] = "fpinst", [10] = "fpinst2" };
            const char *name = SYSTEM[BITS(19, 16)];
            if (!name) return 0;
            if (BIT(20)) say("vmrs%s %s, %s", when, BITS(19, 16) == 1 && BITS(15, 12) == 15 ? "APSR_nzcv" : R(15, 12), name);
            else say("vmsr%s %s, %s", when, name, R(15, 12));
            return 4;
        }
        if (wide && BITS(23, 22) == 0) {   /* half a d */
            if (BIT(20)) say("vmov%s.32 %s, d%u[%u]", when, R(15, 12), n, BIT(21));
            else say("vmov%s.32 d%u[%u], %s", when, n, BIT(21), R(15, 12));
            return 4;
        }
        return 0;
    }
    if (BITS(27, 24) != 14) return 0;
    static const char *const NAMES[16] = { "vmla", "vmls", "vnmls", "vnmla", "vmul", "vnmul", "vadd", "vsub", "vdiv", NULL, "vfnms", "vfnma", "vfma", "vfms" };
    unsigned what = BIT(23) << 3 | BIT(21) << 2 | BIT(20) << 1 | BIT(6);
    if (what < 14 && NAMES[what]) { say("%s%s.%s %c%u, %c%u, %c%u", NAMES[what], when, type, kind, d, kind, n, kind, m); return 4; }
    if (what == 14) {   /* a number that fits in 8 bits: 1.0, 0.5, -31.0 ... */
        unsigned bits = BITS(19, 16) << 4 | BITS(3, 0);
        if (BIT(7) || BIT(5)) return 0;
        double number = (16 + (bits & 15)) / 16.0;
        int power = (int)((bits >> 4 & 7) ^ 4) - 3;
        for (; power > 0; power--) number *= 2;
        for (; power < 0; power++) number /= 2;
        say("vmov%s.%s %c%u, #%.10g", when, type, kind, d, bits & 128 ? -number : number);
        return 4;
    }
    if (what != 15) return 0;
    bool other = BIT(7);
    switch (BITS(19, 16)) {
        case 0: say("%s%s.%s %c%u, %c%u", other ? "vabs" : "vmov", when, type, kind, d, kind, m); return 4;
        case 1: say("%s%s.%s %c%u, %c%u", other ? "vsqrt" : "vneg", when, type, kind, d, kind, m); return 4;
        case 4: say("%s%s.%s %c%u, %c%u", other ? "vcmpe" : "vcmp", when, type, kind, d, kind, m); return 4;
        case 2: case 3:   /* a half float, in the low or the high half of an s */
            if (wide) return 0;
            say("vcvt%c%s.%s s%u, s%u", other ? 't' : 'b', when, BIT(16) ? "f16.f32" : "f32.f16", single_d, single_m);
            return 4;
        case 10: case 11: case 14: case 15: {   /* numbers with a fixed point */
            unsigned size = BIT(7) ? 32 : 16, behind = BITS(3, 0) << 1 | BIT(5);
            if (behind > size) return 0;
            const char *whole = BIT(16) ? (BIT(7) ? "u32" : "u16") : (BIT(7) ? "s32" : "s16");
            if (BIT(18)) say("vcvt%s.%s.%s %c%u, %c%u, #%u", when, whole, type, kind, d, kind, d, size - behind);
            else say("vcvt%s.%s.%s %c%u, %c%u, #%u", when, type, whole, kind, d, kind, d, size - behind);
            return 4;
        }
        case 5: if (BITS(3, 0) || BIT(5)) return 0; say("%s%s.%s %c%u, #0", other ? "vcmpe" : "vcmp", when, type, kind, d); return 4;
        case 7:
            if (!other) return 0;
            if (wide) say("vcvt%s.f32.f64 s%u, d%u", when, single_d, m);
            else say("vcvt%s.f64.f32 d%u, s%u", when, BIT(22) << 4 | BITS(15, 12), single_m);
            return 4;
        case 8: say("vcvt%s.%s.%s %c%u, s%u", when, type, other ? "s32" : "u32", kind, d, single_m); return 4;
        case 12: case 13:
            say("vcvt%s%s.%s.%s s%u, %c%u", other ? "" : "r", when, BIT(16) ? "s32" : "u32", type, single_d, kind, m);
            return 4;
        default: return 0;
    }
}

/* Instructions for other parts of the chip. Decimals are the ones that matter. */
static size_t arm_coprocessor(Instruction *out, uint32_t w, const char *when) {
    unsigned number = BITS(11, 8);
    if (number == 10 || number == 11) return arm_vfp(out, w, when);
    if (BITS(27, 24) == 14) {
        if (BIT(4)) say("%s%s p%u, #%u, %s, c%u, c%u, #%u", BIT(20) ? "mrc" : "mcr", when, number, BITS(23, 21), BIT(20) && BITS(15, 12) == 15 ? "APSR_nzcv" : R(15, 12), BITS(19, 16), BITS(3, 0), BITS(7, 5));
        else say("cdp%s p%u, #%u, c%u, c%u, c%u, #%u", when, number, BITS(23, 20), BITS(15, 12), BITS(19, 16), BITS(3, 0), BITS(7, 5));
        return 4;
    }
    if (BITS(27, 21) == 0x62) {
        say("%s%s p%u, #%u, %s, %s, c%u", BIT(20) ? "mrrc" : "mcrr", when, number, BITS(7, 4), R(15, 12), R(19, 16), BITS(3, 0));
        return 4;
    }
    if (BITS(24, 21) == 0) return 0;
    say("%s%s%s p%u, c%u, [%s", BIT(20) ? "ldc" : "stc", BIT(22) ? "l" : "", when, number, BITS(15, 12), R(19, 16));
    unsigned distance = BITS(7, 0) * 4;
    if (!BIT(24) && !BIT(21)) say("], {%u}", BITS(7, 0));
    else if (!BIT(24)) say("], #%s%u", BIT(23) ? "" : "-", distance);
    else {
        if (distance || !BIT(23) || BIT(21)) say(", #%s%u", BIT(23) ? "" : "-", distance);
        say("]%s", BIT(21) ? "!" : "");
    }
    return 4;
}

/* cond 15: the few instructions without a condition */
static size_t arm_always(Instruction *out, uint32_t w) {
    if (BITS(27, 25) == 5) {
        /* 24 bits with a sign, times 4. w << 8 puts their sign at the top. As an int32_t, >> copies the sign, and 6 instead of 8 makes it
         * times 4 */
        int32_t distance = (int32_t)(w << 8) >> 6;
        out->flow = FLOW_CALL;
        out->target = (int64_t)((uint32_t)out->address + 8 + (uint32_t)distance + BIT(24) * 2);
        say("blx 0x%x", (unsigned)out->target);
        return 4;
    }
    if ((w & 0xfff1fe20) == 0xf1000000 && (BITS(19, 18) != 0 || BIT(17))) {
        unsigned mode = BITS(19, 18);
        if (mode == 1 || (!BIT(17) && BITS(4, 0)) || (mode == 0) != (BITS(8, 6) == 0) || (mode == 0 && !BIT(17))) return 0;
        if (mode == 0) { say("cps #%u", BITS(4, 0)); return 4; }
        say("cps%s %s%s%s", mode == 2 ? "ie" : "id", BIT(8) ? "a" : "", BIT(7) ? "i" : "", BIT(6) ? "f" : "");
        if (BIT(17)) say(", #%u", BITS(4, 0));
        return 4;
    }
    if ((w & 0xfffffdff) == 0xf1010000) { say("setend %s", BIT(9) ? "be" : "le"); return 4; }
    if (w == 0xf57ff01f) { say("clrex"); return 4; }
    static const char *const BARRIERS[3] = { "dsb", "dmb", "isb" }, *const REACH[16] = { [2] = "oshst", [3] = "osh", [6] = "nshst", [7] = "nsh", [10] = "ishst", [11] = "ish", [14] = "st", [15] = "sy" };
    if ((w & 0xffffff00) == 0xf57ff000 && BITS(7, 4) >= 4 && BITS(7, 4) <= 6) {
        const char *reach = BITS(7, 4) == 6 && BITS(3, 0) != 15 ? NULL : REACH[BITS(3, 0)];
        if (reach) say("%s %s", BARRIERS[BITS(7, 4) - 4], reach); else say("%s #%u", BARRIERS[BITS(7, 4) - 4], BITS(3, 0));
        return 4;
    }
    bool data = (w & 0xfd30f000) == 0xf510f000, code = (w & 0xfd70f000) == 0xf450f000;
    if ((data || code) && (!BIT(25) || !BIT(4))) {
        say("%s [%s", code ? "pli" : BIT(22) ? "pld" : "pldw", R(19, 16));
        if (!BIT(25)) { if (BITS(11, 0) || !BIT(23)) say(", #%s%u", BIT(23) ? "" : "-", BITS(11, 0)); }
        else { say(", %s%s", BIT(23) ? "" : "-", R(3, 0)); say_shift(out, BITS(6, 5), BITS(11, 7)); }
        say("]");
        return 4;
    }
    static const char *const MODES[4] = { "da", "", "db", "ib" };
    if ((w & 0xfe50ffff) == 0xf8100a00) { say("rfe%s %s%s", BITS(24, 23) == 1 ? "ia" : MODES[BITS(24, 23)], R(19, 16), BIT(21) ? "!" : ""); out->flow = FLOW_RETURN; return 4; }
    if ((w & 0xfe5fffe0) == 0xf84d0500) { say("srs%s sp%s, #%u", BITS(24, 23) == 1 ? "ia" : MODES[BITS(24, 23)], BIT(21) ? "!" : "", BITS(4, 0)); return 4; }
    return 0;
}

/* Multiplying, and a few that share its bits. */
static size_t arm_multiply(Instruction *out, uint32_t w, const char *when) {
    unsigned what = BITS(23, 20);
    const char *s = BIT(20) ? "s" : "";
    if (BIT(24)) {   /* swp, ldrex, strex */
        if (BITS(11, 8) == 0 && (BITS(23, 20) & 11) == 0) { say("swp%s%s %s, %s, [%s]", BIT(22) ? "b" : "", when, R(15, 12), R(3, 0), R(19, 16)); return 4; }
        static const char *const SIZES[4] = { "", "d", "b", "h" };
        if (!BIT(23) || BITS(11, 8) != 15) return 0;
        const char *size = SIZES[BITS(22, 21)];
        bool two = BITS(22, 21) == 1;
        unsigned value = BIT(20) ? BITS(15, 12) : BITS(3, 0);
        if (two && (value % 2 || value == 14)) return 0;
        if (BIT(20) && BITS(3, 0) != 15) return 0;
        if (BIT(20)) say("ldrex%s%s %s, ", size, when, REGISTERS[value]); else say("strex%s%s %s, %s, ", size, when, R(15, 12), REGISTERS[value]);
        if (two) say("%s, ", REGISTERS[value + 1]);
        say("[%s]", R(19, 16));
        return 4;
    }
    if (what < 2) { if (BITS(15, 12)) return 0; say("mul%s%s %s, %s, %s", s, when, R(19, 16), R(3, 0), R(11, 8)); return 4; }
    if (what < 4) { say("mla%s%s %s, %s, %s, %s", s, when, R(19, 16), R(3, 0), R(11, 8), R(15, 12)); return 4; }
    if (what == 4) { say("umaal%s %s, %s, %s, %s", when, R(15, 12), R(19, 16), R(3, 0), R(11, 8)); return 4; }
    if (what == 6) { say("mls%s %s, %s, %s, %s", when, R(19, 16), R(3, 0), R(11, 8), R(15, 12)); return 4; }
    if (what < 8) return 0;
    static const char *const LONG[4] = { "umull", "umlal", "smull", "smlal" };
    say("%s%s%s %s, %s, %s, %s", LONG[BITS(22, 21)], s, when, R(15, 12), R(19, 16), R(3, 0), R(11, 8));
    return 4;
}

/* Halfwords, signed bytes and doublewords */
static size_t arm_small_load(Instruction *out, uint32_t w, const char *when) {
    static const char *const LOADS[4] = { "", "ldrh", "ldrsb", "ldrsh" }, *const STORES[4] = { "", "strh", "ldrd", "strd" };
    static const int SIZES[4] = { 0, 2, 1, 2 };
    unsigned kind = BITS(6, 5), number = BITS(11, 8) << 4 | BITS(3, 0);
    bool two = !BIT(20) && kind >= 2;
    bool user = !BIT(24) && BIT(21);   /* "t": as the program of a user would */
    if ((user && two) || (!BIT(22) && BITS(11, 8)) || (two && BIT(12))) return 0;
    say("%s%s%s %s, ", (BIT(20) ? LOADS : STORES)[kind], user ? "t" : "", when, R(15, 12));
    if (two) say("%s, ", REGISTERS[(BITS(15, 12) + 1) & 15]);
    say("[%s", R(19, 16));
    if (!BIT(24)) say("]");
    if (BIT(22)) { if (number || !BIT(23) || BIT(21) || !BIT(24)) say(", #%s%u", BIT(23) ? "" : "-", number); }
    else say(", %s%s", BIT(23) ? "" : "-", R(3, 0));
    if (BIT(24)) say("]%s", BIT(21) ? "!" : "");
    if (BIT(22) && BIT(24) && !BIT(21)) reads_near_pc(out, BITS(19, 16), BIT(23) ? (int64_t)number : -(int64_t)number, two ? 8 : SIZES[kind]);
    return 4;
}

/* The status register, and which part of it. */
static void say_status(Instruction *out, uint32_t w) {
    unsigned mask = BITS(19, 16);
    if (BIT(22)) say("SPSR_%s%s%s%s", mask & 8 ? "f" : "", mask & 4 ? "s" : "", mask & 2 ? "x" : "", mask & 1 ? "c" : "");
    else if (mask == 8) say("APSR_nzcvq");
    else if (mask == 4) say("APSR_g");
    else if (mask == 12) say("APSR_nzcvqg");
    else say("CPSR_%s%s%s%s", mask & 8 ? "f" : "", mask & 4 ? "s" : "", mask & 2 ? "x" : "", mask & 1 ? "c" : "");
}

/* bx, clz, and the multiplications for sound: where a comparison without flags would be */
static size_t arm_miscellaneous(Instruction *out, uint32_t w, const char *when) {
    unsigned what = BITS(22, 21);
    if (BIT(7)) {
        char x = BIT(5) ? 't' : 'b', y = BIT(6) ? 't' : 'b';
        if (what == 0) say("smla%c%c%s %s, %s, %s, %s", x, y, when, R(19, 16), R(3, 0), R(11, 8), R(15, 12));
        else if (what == 1 && !BIT(5)) say("smlaw%c%s %s, %s, %s, %s", y, when, R(19, 16), R(3, 0), R(11, 8), R(15, 12));
        else if (what == 2) say("smlal%c%c%s %s, %s, %s, %s", x, y, when, R(15, 12), R(19, 16), R(3, 0), R(11, 8));
        else if (BITS(15, 12)) return 0;
        else if (what == 1) say("smulw%c%s %s, %s, %s", y, when, R(19, 16), R(3, 0), R(11, 8));
        else say("smul%c%c%s %s, %s, %s", x, y, when, R(19, 16), R(3, 0), R(11, 8));
        return 4;
    }
    switch (BITS(6, 4)) {
        case 0:
            if (BIT(21)) { if (BITS(15, 4) != 0xf00 || !BITS(19, 16)) return 0; say("msr%s ", when); say_status(out, w); say(", %s", R(3, 0)); }
            else { if (BITS(19, 16) != 15 || BITS(11, 0)) return 0; say("mrs%s %s, %s", when, R(15, 12), BIT(22) ? "spsr" : "apsr"); }
            return 4;
        case 1:
            if (what == 1 && BITS(19, 8) == 0xfff) {
                say("bx%s %s", when, R(3, 0));
                bool back = BITS(3, 0) == 14;
                out->flow = *when ? FLOW_BRANCH : back ? FLOW_RETURN : FLOW_JUMP;
                return 4;
            }
            if (what == 3 && BITS(19, 16) == 15 && BITS(11, 8) == 15) { say("clz%s %s, %s", when, R(15, 12), R(3, 0)); return 4; }
            return 0;
        case 2: if (what != 1 || BITS(19, 8) != 0xfff) return 0; say("bxj%s %s", when, R(3, 0)); out->flow = *when ? FLOW_BRANCH : FLOW_JUMP; return 4;
        case 3: if (what != 1 || BITS(19, 8) != 0xfff) return 0; say("blx%s %s", when, R(3, 0)); out->flow = FLOW_CALL; return 4;
        case 5: {
            static const char *const NAMES[4] = { "qadd", "qsub", "qdadd", "qdsub" };
            if (BITS(11, 8)) return 0;
            say("%s%s %s, %s, %s", NAMES[what], when, R(15, 12), R(3, 0), R(19, 16));
            return 4;
        }
        case 6: if (w != 0xe160006e) return 0; say("eret"); out->flow = FLOW_RETURN; return 4;
        case 7:
            if (what == 2 && w >> 28 == 14) { say("hvc #%u", BITS(19, 8) << 4 | BITS(3, 0)); return 4; }
            if (what == 3 && BITS(19, 8) == 0) { say("smc%s #%u", when, BITS(3, 0)); return 4; }
            if (what != 1 || w >> 28 != 14) return 0;
            say("bkpt #%u", BITS(19, 8) << 4 | BITS(3, 0)); out->flow = FLOW_STOP; return 4;
        default: return 0;
    }
}

/* add, sub, and, cmp and so on. The last value can be shifted on the way, which is special to ARM. */
static size_t arm_calculation(Instruction *out, uint32_t w, const char *when) {
    static const char *const NAMES[16] = { "and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn" };
    unsigned what = BITS(24, 21), type = BITS(6, 5), amount = BITS(11, 7);
    bool number = BIT(25), test = what >= 8 && what < 12, one = what == 13 || what == 15;
    if ((test && BITS(15, 12)) || (one && BITS(19, 16))) return 0;
    const char *s = BIT(20) && !test ? "s" : "";
    if (what == 13 && !number && (BIT(4) || type || amount)) {   /* a mov with a shift is written as that shift */
        if (BIT(4)) say("%s%s%s %s, %s, %s", SHIFTS[type], s, when, R(15, 12), R(3, 0), R(11, 8));
        else if (type == 3 && !amount) say("rrx%s%s %s, %s", s, when, R(15, 12), R(3, 0));
        else say("%s%s%s %s, %s, #%u", SHIFTS[type], s, when, R(15, 12), R(3, 0), amount ? amount : 32);
    } else {
        say("%s%s%s ", NAMES[what], s, when);
        if (!test) say("%s, ", R(15, 12));
        if (!one) say("%s, ", R(19, 16));
        if (number) say_number(out, turned_number(w));
        else {
            say("%s", R(3, 0));
            if (BIT(4)) say(", %s %s", SHIFTS[type], R(11, 8)); else say_shift(out, type, amount);
        }
    }
    if (!test && BITS(15, 12) == 15) {   /* a new pc: it goes somewhere else */
        bool back = what == 13 && !number && BITS(11, 4) == 0 && BITS(3, 0) == 14;
        out->flow = *when ? FLOW_BRANCH : back || BIT(20) ? FLOW_RETURN : FLOW_JUMP;
        if (number && BITS(19, 16) == 15 && (what == 2 || what == 4)) out->target = (int64_t)((uint32_t)out->address + 8 + (what == 4 ? turned_number(w) : 0 - turned_number(w)));
    } else if (number && BITS(19, 16) == 15 && (what == 2 || what == 4)) {   /* the address of something nearby */
        out->flow = FLOW_DATA;
        out->target = (int64_t)((uint32_t)out->address + 8 + (what == 4 ? turned_number(w) : 0 - turned_number(w)));
    }
    return 4;
}

/* The instructions ARMv6 brought: several small numbers in a register at once, and more */
static size_t arm_media(Instruction *out, uint32_t w, const char *when) {
    unsigned what = BITS(24, 20), how = BITS(7, 5);
    /* Several small additions at once, like "uadd8" */
    if (what < 8) {
        static const char *const FRONT[8] = { NULL, "s", "q", "sh", NULL, "u", "uq", "uh" }, *const BACK[8] = { "add16", "asx", "sax", "sub16", "add8", NULL, NULL, "sub8" };
        if (!FRONT[what] || !BACK[how] || BITS(11, 8) != 15) return 0;
        say("%s%s%s %s, %s, %s", FRONT[what], BACK[how], when, R(15, 12), R(19, 16), R(3, 0));
        return 4;
    }
    /* Making 8 or 16 bits into 32, packing, limiting, and turning the bytes around */
    if (what < 16) {
        static const char *const EXTENDS[8] = { "sxtab16", NULL, "sxtab", "sxtah", "uxtab16", NULL, "uxtab", "uxtah" }, *const ALONE[8] = { "sxtb16", NULL, "sxtb", "sxth", "uxtb16", NULL, "uxtb", "uxth" };
        if (how == 3) {
            if (!EXTENDS[what - 8] || BITS(9, 8)) return 0;
            if (BITS(19, 16) == 15) say("%s%s %s, %s", ALONE[what - 8], when, R(15, 12), R(3, 0));
            else say("%s%s %s, %s, %s", EXTENDS[what - 8], when, R(15, 12), R(19, 16), R(3, 0));
            if (BITS(11, 10)) say(", ror #%u", BITS(11, 10) * 8);
            return 4;
        }
        if (what == 8 && !(how & 1)) {
            unsigned amount = BITS(11, 7);
            bool top = BIT(6);
            say("%s%s %s, %s, %s", top ? "pkhtb" : "pkhbt", when, R(15, 12), R(19, 16), R(3, 0));
            if (top) say(", asr #%u", amount ? amount : 32); else if (amount) say(", lsl #%u", amount);
            return 4;
        }
        if (what == 8 && how == 5) { if (BITS(11, 8) != 15) return 0; say("sel%s %s, %s, %s", when, R(15, 12), R(19, 16), R(3, 0)); return 4; }
        if ((what & 2) && !(how & 1)) {
            say("%s%s %s, #%u, %s", BIT(22) ? "usat" : "ssat", when, R(15, 12), BITS(20, 16) + (BIT(22) ? 0 : 1), R(3, 0));
            if (BIT(6)) say(", asr #%u", BITS(11, 7) ? BITS(11, 7) : 32); else if (BITS(11, 7)) say(", lsl #%u", BITS(11, 7));
            return 4;
        }
        if ((what & 3) == 2 && how == 1) { if (BITS(11, 8) != 15) return 0; say("%s%s %s, #%u, %s", BIT(22) ? "usat16" : "ssat16", when, R(15, 12), BITS(19, 16) + (BIT(22) ? 0 : 1), R(3, 0)); return 4; }
        const char *turn = what == 11 && how == 1 ? "rev" : what == 11 && how == 5 ? "rev16" : what == 15 && how == 5 ? "revsh" : what == 15 && how == 1 ? "rbit" : NULL;
        if (!turn || BITS(19, 16) != 15 || BITS(11, 8) != 15) return 0;
        say("%s%s %s, %s", turn, when, R(15, 12), R(3, 0));
        return 4;
    }
    /* Multiplying halves, dividing, and taking some bits out of a register */
    const char *x = BIT(5) ? "x" : "";
    if (what == 16 && how < 4) {
        bool alone = BITS(15, 12) == 15;
        say("%s%s%s %s, %s, %s", BIT(6) ? (alone ? "smusd" : "smlsd") : (alone ? "smuad" : "smlad"), x, when, R(19, 16), R(3, 0), R(11, 8));
        if (!alone) say(", %s", R(15, 12));
        return 4;
    }
    if (what == 20 && how < 4) { say("%s%s%s %s, %s, %s, %s", BIT(6) ? "smlsld" : "smlald", x, when, R(15, 12), R(19, 16), R(3, 0), R(11, 8)); return 4; }
    if (what == 21 && (how < 2 || how > 5)) {
        const char *r = BIT(5) ? "r" : "";
        if (how < 2 && BITS(15, 12) == 15) say("smmul%s%s %s, %s, %s", r, when, R(19, 16), R(3, 0), R(11, 8));
        else say("%s%s%s %s, %s, %s, %s", how < 2 ? "smmla" : "smmls", r, when, R(19, 16), R(3, 0), R(11, 8), R(15, 12));
        return 4;
    }
    if ((what == 17 || what == 19) && how == 0 && BITS(15, 12) == 15) { say("%s%s %s, %s, %s", what == 17 ? "sdiv" : "udiv", when, R(19, 16), R(3, 0), R(11, 8)); return 4; }
    if ((what & 26) == 26 && (how & 3) == 2) {
        if (BITS(11, 7) + BITS(20, 16) > 31) return 0;
        say("%s%s %s, %s, #%u, #%u", BIT(22) ? "ubfx" : "sbfx", when, R(15, 12), R(3, 0), BITS(11, 7), BITS(20, 16) + 1);
        return 4;
    }
    if ((what & 30) == 28 && (how & 3) == 0) {
        if (BITS(20, 16) < BITS(11, 7)) return 0;
        if (BITS(3, 0) == 15) say("bfc%s %s, #%u, #%u", when, R(15, 12), BITS(11, 7), BITS(20, 16) - BITS(11, 7) + 1);
        else say("bfi%s %s, %s, #%u, #%u", when, R(15, 12), R(3, 0), BITS(11, 7), BITS(20, 16) - BITS(11, 7) + 1);
        return 4;
    }
    if (what == 24 && how == 0) {
        if (BITS(15, 12) == 15) say("usad8%s %s, %s, %s", when, R(19, 16), R(3, 0), R(11, 8));
        else say("usada8%s %s, %s, %s, %s", when, R(19, 16), R(3, 0), R(11, 8), R(15, 12));
        return 4;
    }
    if (what == 31 && how == 7 && w >> 28 == 14) { say("udf #%u", BITS(19, 8) << 4 | BITS(3, 0)); out->flow = FLOW_STOP; return 4; }
    return 0;
}

/* One ARM instruction. The first 4 bits are a condition: nearly every one can depend on an earlier comparison. */
size_t decode_arm(Instruction *out) {
    if (out->left < 4) return 0;
    /* without the casts the bytes would be ints, and a byte from 128 on, shifted by 24, doesn't fit in one */
    uint32_t w = (uint32_t)out->bytes[0] | (uint32_t)out->bytes[1] << 8 | (uint32_t)out->bytes[2] << 16 | (uint32_t)out->bytes[3] << 24;
    out->pc = out->address + 8;
    if (w >> 28 == 15) return arm_always(out, w);
    const char *when = CONDITIONS[w >> 28];
    switch (BITS(27, 25)) {
        case 0:
            if (BIT(4) && BIT(7)) return BITS(6, 5) == 0 ? arm_multiply(out, w, when) : arm_small_load(out, w, when);
            if (BITS(24, 23) == 2 && !BIT(20)) return arm_miscellaneous(out, w, when);
            return arm_calculation(out, w, when);
        case 1:
            if (BITS(24, 23) == 2 && !BIT(20)) {
                static const char *const HINTS[5] = { "nop", "yield", "wfe", "wfi", "sev" };
                if (!BIT(21)) { say("mov%c%s %s, #%u", BIT(22) ? 't' : 'w', when, R(15, 12), BITS(19, 16) << 12 | BITS(11, 0)); return 4; }
                if (BITS(15, 12) != 15) return 0;
                if (!BIT(22) && BITS(19, 16) == 0) {
                    if (BITS(11, 8)) return 0;
                    if (BITS(7, 4) == 15) say("dbg%s #%u", when, BITS(3, 0));
                    else if (BITS(7, 0) < 5) say("%s%s", HINTS[BITS(7, 0)], when);
                    else say("hint%s #%u", when, BITS(7, 0));
                    return 4;
                }
                if (BITS(19, 16) == 0) return 0;
                say("msr%s ", when);
                say_status(out, w);
                say(", ");
                say_number(out, turned_number(w));
                return 4;
            }
            return arm_calculation(out, w, when);
        case 3: if (BIT(4)) return arm_media(out, w, when);   /* fall through */
        case 2: {
            unsigned number = BITS(11, 0);
            const char *sign = BIT(23) ? "" : "-", *user = !BIT(24) && BIT(21) ? "t" : "";
            if (!BIT(25) && BIT(24) && BIT(21) && !BIT(23) && !BIT(20) && !BIT(22) && BITS(19, 16) == 13 && number == 4) { say("push%s {%s}", when, R(15, 12)); return 4; }
            if (!BIT(25) && !BIT(24) && !BIT(21) && BIT(23) && BIT(20) && !BIT(22) && BITS(19, 16) == 13 && number == 4) {
                say("pop%s {%s}", when, R(15, 12));
                if (BITS(15, 12) == 15) out->flow = *when ? FLOW_BRANCH : FLOW_RETURN;
                return 4;
            }
            say("%s%s%s%s %s, [%s", BIT(20) ? "ldr" : "str", BIT(22) ? "b" : "", user, when, R(15, 12), R(19, 16));
            if (!BIT(24)) say("]");
            if (!BIT(25)) { if (number || !BIT(23) || BIT(21) || !BIT(24)) say(", #%s%u", sign, number); }
            else { say(", %s%s", sign, R(3, 0)); say_shift(out, BITS(6, 5), BITS(11, 7)); }
            if (BIT(24)) say("]%s", BIT(21) ? "!" : "");
            if (!BIT(25) && BIT(24) && !BIT(21)) reads_near_pc(out, BITS(19, 16), BIT(23) ? (int64_t)number : -(int64_t)number, BIT(22) ? 1 : 4);
            if (BIT(20) && !BIT(22) && BITS(15, 12) == 15) { out->flow = *when ? FLOW_BRANCH : FLOW_JUMP; out->target = NO_TARGET; }
            return 4;
        }
        case 4: {
            static const char *const MODES[4] = { "da", "", "db", "ib" };
            bool load = BIT(20), stack = BITS(19, 16) == 13 && BIT(21) && !BIT(22);
            if (BITS(15, 0) == 0) return 0;
            if (stack && load && BITS(24, 23) == 1) say("pop%s ", when);
            else if (stack && !load && BITS(24, 23) == 2) say("push%s ", when);
            else say("%s%s%s %s%s, ", load ? "ldm" : "stm", MODES[BITS(24, 23)], when, R(19, 16), BIT(21) ? "!" : "");
            say_registers(out, BITS(15, 0));
            if (BIT(22)) say(" ^");
            if (load && BIT(15)) out->flow = *when ? FLOW_BRANCH : FLOW_RETURN;
            return 4;
        }
        case 5: {
            int32_t distance = (int32_t)(w << 8) >> 6;
            out->target = (int64_t)((uint32_t)out->address + 8 + (uint32_t)distance);
            out->flow = BIT(24) ? FLOW_CALL : *when ? FLOW_BRANCH : FLOW_JUMP;
            say("b%s%s 0x%x", BIT(24) ? "l" : "", when, (unsigned)out->target);
            return 4;
        }
        case 7: if (BIT(24)) { say("svc%s #%u", when, BITS(23, 0)); return 4; }   /* fall through */
        default: return arm_coprocessor(out, w, when);
    }
}

/* ---------- Thumb ---------- */

/* An 8-bit number of a 4-byte instruction, repeated or turned */
static uint32_t thumb_number(uint32_t w) {
    uint32_t number = BITS(7, 0), code = BIT(26) << 4 | BITS(14, 12) << 1 | BIT(7);
    switch (code >> 1) {
        case 0: return number;
        case 1: return number << 16 | number;
        case 2: return number << 24 | number << 8;
        case 3: return number * 0x01010101u;
        default: return (number | 0x80) >> code | (number | 0x80) << (32 - code);
    }
}

/* Writes a jump, and notes where it goes. */
static size_t thumb_goes(Instruction *out, const char *name, const char *when, int32_t distance, Flow flow) {
    out->target = (int64_t)(((flow == FLOW_CALL && name[2] == 'x' ? (uint32_t)out->pc & ~3u : (uint32_t)out->pc) + (uint32_t)distance));
    out->flow = flow;
    say("%s%s 0x%x", name, when, (unsigned)out->target);
    return 4;
}

/* Sums and moves: with a number (turned: any of the 8-bit ones), or with a shifted register */
static size_t thumb_calculation(Instruction *out, uint32_t w, const char *when, bool with_number) {
    static const char *const NAMES[16] = { "and", "bic", "orr", "orn", "eor", NULL, "pkh", NULL, "add", NULL, "adc", "sbc", NULL, "sub", "rsb", NULL };
    unsigned what = BITS(24, 21), to = BITS(11, 8), from = BITS(19, 16), type = BITS(5, 4), amount = BITS(14, 12) << 2 | BITS(7, 6);
    const char *name = NAMES[what], *s = BIT(20) ? "s" : "";
    if (!name || (!with_number && BIT(15))) return 0;
    if (what == 6) {
        if (with_number || BIT(20) || BIT(4)) return 0;
        say("pkh%s%s %s, %s, %s", type ? "tb" : "bt", when, REGISTERS[to], REGISTERS[from], R(3, 0));
        if (type) say(", asr #%u", amount ? amount : 32); else if (amount) say(", lsl #%u", amount);
        return 4;
    }
    const char *test = to == 15 && BIT(20) ? (what == 0 ? "tst" : what == 4 ? "teq" : what == 8 ? "cmn" : what == 13 ? "cmp" : NULL) : NULL;
    bool one = from == 15 && (what == 2 || what == 3);
    if (one) name = what == 2 ? "mov" : "mvn";
    if (to == 15 && !test) return 0;
    if (one && what == 2 && !with_number && (type || amount)) {
        if (type == 3 && !amount) say("rrx%s%s %s, %s", s, when, REGISTERS[to], R(3, 0));
        else say("%s%s%s %s, %s, #%u", SHIFTS[type], s, when, REGISTERS[to], R(3, 0), amount ? amount : 32);
        return 4;
    }
    if (test) say("%s%s ", test, when); else say("%s%s%s %s, ", name, s, when, REGISTERS[to]);
    if (!one) say("%s, ", REGISTERS[from]);
    if (with_number) say_number(out, thumb_number(w)); else { say("%s", R(3, 0)); say_shift(out, type, amount); }
    return 4;
}

/* Numbers of 12 and 16 bits, and parts of a register */
static size_t thumb_plain_number(Instruction *out, uint32_t w, const char *when) {
    unsigned number = BIT(26) << 11 | BITS(14, 12) << 8 | BITS(7, 0), low = BITS(14, 12) << 2 | BITS(7, 6);
    const char *to = R(11, 8), *from = R(19, 16);
    bool near = BITS(19, 16) == 15;
    switch (BITS(24, 20)) {
        case 0: case 10: {
            bool minus = BITS(24, 20) == 10;
            if (!near) { say("%sw%s %s, %s, #%u", minus ? "sub" : "add", when, to, from, number); return 4; }
            out->flow = FLOW_DATA;
            out->target = (int64_t)(((uint32_t)out->pc & ~3u) + (minus ? 0 - number : number));
            say("adr%s %s, #%s%u", when, to, minus ? "-" : "", number);
            return 4;
        }
        case 4: case 12: say("mov%c%s %s, #%u", BIT(23) ? 't' : 'w', when, to, BITS(19, 16) << 12 | number); return 4;
        case 16: case 18: case 24: case 26: {
            bool plain = BIT(23);   /* without a sign */
            if (BIT(26) || BIT(5)) return 0;
            if (BIT(21) && low == 0) { if (BIT(4)) return 0; say("%s16%s %s, #%u, %s", plain ? "usat" : "ssat", when, to, BITS(3, 0) + !plain, from); return 4; }
            say("%s%s %s, #%u, %s", plain ? "usat" : "ssat", when, to, BITS(4, 0) + !plain, from);
            if (BIT(21)) say(", asr #%u", low); else if (low) say(", lsl #%u", low);
            return 4;
        }
        case 20: case 28:
            if (BIT(26) || BIT(5) || low + BITS(4, 0) > 31) return 0;
            say("%s%s %s, %s, #%u, #%u", BIT(23) ? "ubfx" : "sbfx", when, to, from, low, BITS(4, 0) + 1);
            return 4;
        case 22:
            if (BIT(26) || BIT(5) || BITS(4, 0) < low) return 0;
            if (near) say("bfc%s %s, #%u, #%u", when, to, low, BITS(4, 0) - low + 1);
            else say("bfi%s %s, %s, #%u, #%u", when, to, from, low, BITS(4, 0) - low + 1);
            return 4;
        default: return 0;
    }
}

/* Long jumps. Their distance is spread over the bits in pieces, and two of them are stored mixed with the sign. */
static size_t thumb_branch(Instruction *out, uint32_t w, const char *when) {
    /* -1 is 32 ones: shifted up, they fill everything above the distance if it goes backwards */
    int32_t sign = BIT(26) ? -1 : 0;
    uint32_t far = (uint32_t)sign << 24 | (BIT(13) ^ BIT(26) ^ 1) << 23 | (BIT(11) ^ BIT(26) ^ 1) << 22 | BITS(25, 16) << 12 | BITS(10, 0) << 1;
    if (BIT(14)) {
        if (!BIT(12) && BIT(0)) return 0;
        return thumb_goes(out, BIT(12) ? "bl" : "blx", when, (int32_t)far, FLOW_CALL);
    }
    if (BIT(12)) return thumb_goes(out, "b", when, (int32_t)far, FLOW_JUMP);
    if (BITS(25, 23) != 7) {
        if (out->if_then) return 0;   /* it has a condition of its own */
        return thumb_goes(out, "b", CONDITIONS[BITS(25, 22)], (int32_t)((uint32_t)sign << 20 | BIT(11) << 19 | BIT(13) << 18 | BITS(21, 16) << 12 | BITS(10, 0) << 1), FLOW_BRANCH);
    }
    unsigned what = BITS(26, 20);
    static const char *const HINTS[5] = { "nop", "yield", "wfe", "wfi", "sev" };
    static const char *const REACH[16] = { [2] = "oshst", [3] = "osh", [6] = "nshst", [7] = "nsh", [10] = "ishst", [11] = "ish", [14] = "st", [15] = "sy" };
    switch (what) {
        case 0x38: case 0x39: {
            if (BITS(13, 12) || BITS(7, 0) || !BITS(11, 8)) return 0;
            say("msr%s ", when);
            say_status(out, BIT(20) << 22 | BITS(11, 8) << 16);
            say(", %s", R(19, 16));
            return 4;
        }
        case 0x3a:
            if (BITS(19, 16) != 15 || BIT(13) || BIT(11)) return 0;
            if (BITS(10, 8) == 0) {
                if (BITS(7, 4) == 15) say("dbg%s #%u", when, BITS(3, 0));
                else if (BITS(7, 0) < 5) say("%s%s", HINTS[BITS(7, 0)], when);
                else say("hint%s #%u", when, BITS(7, 0));
                return 4;
            }
            if (out->if_then || (!BIT(8) && BITS(4, 0)) || BITS(10, 9) == 1 || (BITS(10, 9) == 0) != (BITS(7, 5) == 0)) return 0;
            if (BITS(10, 9) == 0) { say("cps #%u", BITS(4, 0)); return 4; }
            say("cps%s %s%s%s", BITS(10, 9) == 2 ? "ie" : "id", BIT(7) ? "a" : "", BIT(6) ? "i" : "", BIT(5) ? "f" : "");
            if (BIT(8)) say(", #%u", BITS(4, 0));
            return 4;
        case 0x3b: {
            unsigned kind = BITS(7, 4);
            if (BITS(19, 16) != 15 || BITS(13, 12) || BITS(11, 8) != 15) return 0;
            if (kind == 2 && BITS(3, 0) == 15) { say("clrex%s", when); return 4; }
            if (kind < 4 || kind > 6) return 0;
            const char *name = kind == 4 ? "dsb" : kind == 5 ? "dmb" : "isb", *reach = kind == 6 && BITS(3, 0) != 15 ? NULL : REACH[BITS(3, 0)];
            if (reach) say("%s%s %s", name, when, reach); else say("%s%s #%u", name, when, BITS(3, 0));
            return 4;
        }
        case 0x3c: if (BITS(13, 0) != 0xf00) return 0; say("bxj%s %s", when, R(19, 16)); out->flow = FLOW_JUMP; return 4;
        case 0x3d:
            if (BITS(19, 16) != 14 || BITS(13, 8) != 15) return 0;
            if (BITS(7, 0)) say("subs%s pc, lr, #%u", when, BITS(7, 0)); else say("eret%s", when);
            out->flow = FLOW_RETURN;
            return 4;
        case 0x3e: case 0x3f: if (BITS(19, 16) != 15 || BITS(13, 12) || BITS(7, 0)) return 0; say("mrs%s %s, %s", when, R(11, 8), BIT(20) ? "spsr" : "apsr"); return 4;
        case 0x7e: if (BITS(13, 12)) return 0; say("hvc #%u", BITS(19, 16) << 12 | BITS(11, 0)); return 4;
        case 0x7f:
            if (BIT(13)) { say("udf #%u", BITS(19, 16) << 12 | BITS(11, 0)); out->flow = FLOW_STOP; return 4; }
            if (BITS(11, 0)) return 0;
            say("smc%s #%u", when, BITS(19, 16));
            return 4;
        default: return 0;
    }
}

/* Loading and storing with 4 bytes. */
static size_t thumb_load(Instruction *out, uint32_t w, const char *when) {
    static const char *const STORES[4] = { "strb", "strh", "str", NULL }, *const LOADS[8] = { "ldrb", "ldrh", "ldr", NULL, "ldrsb", "ldrsh", NULL, NULL };
    static const int SIZES[3] = { 1, 2, 4 };
    bool load = BIT(20);
    const char *name = load ? LOADS[BIT(24) << 2 | BITS(22, 21)] : BIT(24) ? NULL : STORES[BITS(22, 21)], *user = "";
    unsigned to = BITS(15, 12), base = BITS(19, 16);
    if (!name || (!load && base == 15)) return 0;
    bool hint = load && to == 15 && BITS(22, 21) != 2;   /* loads into the cache only */
    if (hint) name = BIT(24) ? (BITS(22, 21) == 0 ? "pli" : NULL) : BITS(22, 21) == 0 ? "pld" : "pldw";
    if (!name) return 0;
    char where[48];
    unsigned mode = BITS(11, 8);
    if (base == 15) {
        if (hint && name[3] == 'w') return 0;
        snprintf(where, sizeof(where), "[pc, #%s%u]", BIT(23) ? "" : "-", BITS(11, 0));
        if (!hint) reads_near_pc(out, 15, BIT(23) ? (int64_t)BITS(11, 0) : -(int64_t)BITS(11, 0), SIZES[BITS(22, 21)]);
    } else if (BIT(23)) {
        if (BITS(11, 0)) snprintf(where, sizeof(where), "[%s, #%u]", REGISTERS[base], BITS(11, 0)); else snprintf(where, sizeof(where), "[%s]", REGISTERS[base]);
    } else if (BITS(11, 6) == 0) {
        if (BITS(5, 4)) snprintf(where, sizeof(where), "[%s, %s, lsl #%u]", REGISTERS[base], R(3, 0), BITS(5, 4)); else snprintf(where, sizeof(where), "[%s, %s]", REGISTERS[base], R(3, 0));
    } else if (!BIT(11)) return 0;
    else if (mode == 12) {
        if (BITS(7, 0)) snprintf(where, sizeof(where), "[%s, #-%u]", REGISTERS[base], BITS(7, 0)); else snprintf(where, sizeof(where), "[%s, #-0]", REGISTERS[base]);
    } else if (hint) return 0;
    else if (mode == 14) {
        user = "t";
        if (BITS(7, 0)) snprintf(where, sizeof(where), "[%s, #%u]", REGISTERS[base], BITS(7, 0)); else snprintf(where, sizeof(where), "[%s]", REGISTERS[base]);
    } else {
        if (!BIT(8)) return 0;
        const char *sign = BIT(9) ? "" : "-";
        if (BITS(22, 21) == 2 && base == 13 && load && mode == 11 && BITS(7, 0) == 4) {
            say("pop%s {%s}", when, REGISTERS[to]);
            if (to == 15) out->flow = FLOW_RETURN;
            return 4;
        }
        if (BITS(22, 21) == 2 && base == 13 && !load && mode == 13 && BITS(7, 0) == 4) { say("push%s {%s}", when, REGISTERS[to]); return 4; }
        if (BIT(10)) snprintf(where, sizeof(where), "[%s, #%s%u]!", REGISTERS[base], sign, BITS(7, 0)); else snprintf(where, sizeof(where), "[%s], #%s%u", REGISTERS[base], sign, BITS(7, 0));
    }
    if (hint) say("%s%s %s", name, when, where); else say("%s%s%s %s, %s", name, user, when, REGISTERS[to], where);
    if (load && to == 15 && !hint) { out->flow = FLOW_JUMP; out->target = NO_TARGET; }
    return 4;
}

/* 0xfa..: shifts by a register, and small numbers side by side; 0xfb..: multiply and divide */
static size_t thumb_registers(Instruction *out, uint32_t w, const char *when) {
    const char *to = R(11, 8), *from = R(19, 16), *with = R(3, 0), *more = R(15, 12);
    unsigned what = BITS(23, 20), how = BITS(7, 4);
    /* 0xfa */
    if (!BIT(24)) {
        if (BITS(15, 12) != 15) return 0;
        if (!BIT(23)) {
            if (how == 0) { say("%s%s%s %s, %s, %s", SHIFTS[BITS(22, 21)], BIT(20) ? "s" : "", when, to, from, with); return 4; }
            static const char *const EXTENDS[6] = { "sxtah", "uxtah", "sxtab16", "uxtab16", "sxtab", "uxtab" }, *const ALONE[6] = { "sxth", "uxth", "sxtb16", "uxtb16", "sxtb", "uxtb" };
            if (!BIT(7) || BIT(6) || what > 5) return 0;
            if (BITS(19, 16) == 15) say("%s%s %s, %s", ALONE[what], when, to, with); else say("%s%s %s, %s, %s", EXTENDS[what], when, to, from, with);
            if (BITS(5, 4)) say(", ror #%u", BITS(5, 4) * 8);
            return 4;
        }
        if (how < 8) {
            static const char *const FRONT[8] = { "s", "q", "sh", NULL, "u", "uq", "uh", NULL }, *const BACK[8] = { "add8", "add16", "asx", NULL, "sub8", "sub16", "sax", NULL };
            if (!FRONT[how] || !BACK[what & 7]) return 0;
            say("%s%s%s %s, %s, %s", FRONT[how], BACK[what & 7], when, to, from, with);
            return 4;
        }
        if (how > 11) return 0;
        static const char *const SOUND[4] = { "qadd", "qdadd", "qsub", "qdsub" }, *const TURNS[4] = { "rev", "rev16", "rbit", "revsh" };
        if (what == 8) { say("%s%s %s, %s, %s", SOUND[how & 3], when, to, with, from); return 4; }
        if (what == 9) { if (BITS(19, 16) != BITS(3, 0)) return 0; say("%s%s %s, %s", TURNS[how & 3], when, to, with); return 4; }
        if (what == 10 && how == 8) { say("sel%s %s, %s, %s", when, to, from, with); return 4; }
        if (what == 11 && how == 8) { if (BITS(19, 16) != BITS(3, 0)) return 0; say("clz%s %s, %s", when, to, with); return 4; }
        return 0;
    }
    /* 0xfb. Without a fourth register, the ones that also add have a shorter name: mla is mul then. */
    bool alone = BITS(15, 12) == 15;
    const char *x = how & 1 ? "x" : "", *r = how & 1 ? "r" : "";
    char a = how & 2 ? 't' : 'b', b = how & 1 ? 't' : 'b';
#define THREE_OR_FOUR(...) do { say(__VA_ARGS__); say(" %s, %s, %s", to, from, with); if (!alone) say(", %s", more); return 4; } while (0)
    switch (what) {
        case 0:
            if (how == 0) THREE_OR_FOUR("%s%s", alone ? "mul" : "mla", when);
            if (how == 1) { say("mls%s %s, %s, %s, %s", when, to, from, with, more); return 4; }
            return 0;
        case 1: if (how > 3) return 0; THREE_OR_FOUR("%s%c%c%s", alone ? "smul" : "smla", a, b, when);
        case 2: if (how > 1) return 0; THREE_OR_FOUR("%s%s%s", alone ? "smuad" : "smlad", x, when);
        case 3: if (how > 1) return 0; THREE_OR_FOUR("%s%c%s", alone ? "smulw" : "smlaw", b, when);
        case 4: if (how > 1) return 0; THREE_OR_FOUR("%s%s%s", alone ? "smusd" : "smlsd", x, when);
        case 5: if (how > 1) return 0; THREE_OR_FOUR("%s%s%s", alone ? "smmul" : "smmla", r, when);
        case 6: if (how > 1) return 0; say("smmls%s%s %s, %s, %s, %s", r, when, to, from, with, more); return 4;
        case 7: if (how) return 0; THREE_OR_FOUR("%s%s", alone ? "usad8" : "usada8", when);
        case 9: case 11: if (how != 15 || !alone) return 0; say("%s%s %s, %s, %s", what == 9 ? "sdiv" : "udiv", when, to, from, with); return 4;
        default: break;
    }
#undef THREE_OR_FOUR
    /* The long ones, whose result takes two registers */
    if (what == 8 && how == 0) say("smull%s", when);
    else if (what == 10 && how == 0) say("umull%s", when);
    else if (what == 12 && how == 0) say("smlal%s", when);
    else if (what == 12 && how >= 8 && how < 12) say("smlal%c%c%s", a, b, when);
    else if (what == 12 && how >= 12 && how < 14) say("smlald%s%s", x, when);
    else if (what == 13 && how >= 12 && how < 14) say("smlsld%s%s", x, when);
    else if (what == 14 && how == 0) say("umlal%s", when);
    else if (what == 14 && how == 6) say("umaal%s", when);
    else return 0;
    say(" %s, %s, %s, %s", more, to, from, with);
    return 4;
}

/* Many registers at once, two at once, and the ones for locks */
static size_t thumb_multiple(Instruction *out, uint32_t w, const char *when) {
    unsigned base = BITS(19, 16);
    bool load = BIT(20), back = BIT(21);
    if (!BIT(22)) {
        unsigned set = BITS(15, 0);
        if (BIT(24) == BIT(23)) {   /* for the system */
            const char *mode = BIT(24) ? "ia" : "db";
            if (load) { if (set != 0xc000) return 0; say("rfe%s%s %s%s", mode, when, REGISTERS[base], back ? "!" : ""); out->flow = FLOW_RETURN; return 4; }
            if (base != 13 || BITS(15, 5) != 0x600) return 0;
            say("srs%s%s sp%s, #%u", mode, when, back ? "!" : "", BITS(4, 0));
            return 4;
        }
        if ((set & (set - 1)) == 0 || base == 15 || (set & 0x2000) || (!load && (set & 0x8000)) || (set & 0xc000) == 0xc000 || (back && set >> base & 1)) return 0;
        if (base == 13 && back && load && BIT(23)) say("pop%s ", when);
        else if (base == 13 && back && !load && BIT(24)) say("push%s ", when);
        else say("%s%s%s %s%s, ", load ? "ldm" : "stm", BIT(24) ? "db" : "", when, REGISTERS[base], back ? "!" : "");
        say_registers(out, set);
        if (set & 0x8000) out->flow = FLOW_RETURN;
        return 4;
    }
    unsigned distance = BITS(7, 0) * 4, kind = BITS(7, 4);
    const char *one = R(15, 12), *two = R(11, 8);
    if (BIT(24) || back) {
        const char *sign = BIT(23) ? "" : "-";
        say("%s%s %s, %s, [%s", load ? "ldrd" : "strd", when, one, two, REGISTERS[base]);
        if (!BIT(24)) say("], #%s%u", sign, distance);
        else { if (distance || !BIT(23) || back) say(", #%s%u", sign, distance); say("]%s", back ? "!" : ""); }
        if (load && BIT(24) && !back) reads_near_pc(out, base, BIT(23) ? (int64_t)distance : -(int64_t)distance, 8);
        return 4;
    }
    if (!BIT(23)) {
        if (load && BITS(11, 8) != 15) return 0;
        if (load) say("ldrex%s %s, [%s", when, one, REGISTERS[base]); else say("strex%s %s, %s, [%s", when, two, one, REGISTERS[base]);
        if (distance) say(", #%u", distance);
        say("]");
        return 4;
    }
    if (load && kind < 2 && BITS(15, 8) == 0xf0) {   /* a table of distances: a "case" of C */
        say("tb%c%s [%s, %s%s]", kind ? 'h' : 'b', when, REGISTERS[base], R(3, 0), kind ? ", lsl #1" : "");
        out->flow = FLOW_JUMP;
        return 4;
    }
    static const char *const SIZES[4] = { "b", "h", NULL, "d" };
    if (kind < 4 || kind > 7 || kind == 6 || (load && BITS(3, 0) != 15) || (kind != 7 && BITS(11, 8) != 15)) return 0;
    if (load) say("ldrex%s%s %s, ", SIZES[kind - 4], when, one); else say("strex%s%s %s, %s, ", SIZES[kind - 4], when, R(3, 0), one);
    if (kind == 7) say("%s, ", two);
    say("[%s]", REGISTERS[base]);
    return 4;
}

/* Instructions of 4 bytes. */
static size_t thumb_long(Instruction *out, uint32_t w, const char *when) {
    if (BITS(31, 27) == 0x1e) return BIT(15) ? thumb_branch(out, w, when) : BIT(25) ? thumb_plain_number(out, w, when) : thumb_calculation(out, w, when, true);
    if (BIT(26)) return BIT(28) || BITS(25, 24) == 3 ? 0 : arm_coprocessor(out, w, when);
    if (BITS(31, 27) == 0x1d) return BIT(25) ? thumb_calculation(out, w, when, false) : thumb_multiple(out, w, when);
    return BIT(25) ? thumb_registers(out, w, when) : thumb_load(out, w, when);
}

/* Instructions of 2 bytes. */
static size_t thumb_short(Instruction *out, uint32_t w, const char *when, const char *s) {
    uint32_t pc = (uint32_t)out->pc;
    const char *low = REGISTERS[w & 7], *second = REGISTERS[BITS(5, 3)], *third = REGISTERS[BITS(8, 6)], *eighth = REGISTERS[BITS(10, 8)];
    switch (w >> 12) {
        /* The first 4 bits say which family it is. Shifting, and adding small numbers: */
        case 0: case 1:
            if (BITS(12, 11) == 3) {
                if (BIT(10)) say("%s%s %s, %s, #%u", BIT(9) ? "sub" : "add", s, low, second, BITS(8, 6));
                else say("%s%s %s, %s, %s", BIT(9) ? "sub" : "add", s, low, second, third);
            } else if (BITS(12, 6) == 0) { if (out->if_then) return 0; say("movs %s, %s", low, second); }
            else say("%s%s %s, %s, #%u", SHIFTS[BITS(12, 11)], s, low, second, BITS(10, 6) ? BITS(10, 6) : 32);
            return 2;
        /* A number of 8 bits into a register, or compared, added, subtracted */
        case 2: case 3: {
            static const char *const NAMES[4] = { "mov", "cmp", "add", "sub" };
            say("%s%s %s, #%u", NAMES[BITS(12, 11)], BITS(12, 11) == 1 ? when : s, eighth, BITS(7, 0));
            return 2;
        }
        /* A value from near this code; or an operation with two registers; or a jump to an address in a register */
        case 4:
            if (BIT(11)) {
                say("ldr%s %s, [pc, #%u]", when, eighth, BITS(7, 0) * 4);
                reads_near_pc(out, 15, (int64_t)BITS(7, 0) * 4, 4);
                return 2;
            }
            if (!BIT(10)) {
                static const char *const NAMES[16] = { "and", "eor", "lsl", "lsr", "asr", "adc", "sbc", "ror", "tst", "rsb", "cmp", "cmn", "orr", "mul", "bic", "mvn" };
                unsigned what = BITS(9, 6);
                say("%s%s %s, %s", NAMES[what], what == 8 || what == 10 || what == 11 ? when : s, low, second);
                if (what == 9) say(", #0");
                if (what == 13) say(", %s", low);
                return 2;
            }
            {
                unsigned to = (w & 7) | BIT(7) << 3, from = BITS(6, 3);
                switch (BITS(9, 8)) {
                    case 0: say("add%s %s, %s", when, REGISTERS[to], REGISTERS[from]); break;
                    case 1: if (to == 15 || from == 15 || (to < 8 && from < 8)) return 0; say("cmp%s %s, %s", when, REGISTERS[to], REGISTERS[from]); return 2;
                    case 2: say("mov%s %s, %s", when, REGISTERS[to], REGISTERS[from]); break;
                    default:
                        if ((w & 7) || (BIT(7) && from == 15)) return 0;
                        say("%s%s %s", BIT(7) ? "blx" : "bx", when, REGISTERS[from]);
                        out->flow = BIT(7) ? FLOW_CALL : from == 14 ? FLOW_RETURN : FLOW_JUMP;
                        return 2;
                }
                if (to == 15) out->flow = BITS(9, 8) == 2 && from == 14 ? FLOW_RETURN : FLOW_JUMP;
                return 2;
            }
        /* Memory: the address is two registers added */
        case 5: {
            static const char *const NAMES[8] = { "str", "strh", "strb", "ldrsb", "ldr", "ldrh", "ldrb", "ldrsh" };
            say("%s%s %s, [%s, %s]", NAMES[BITS(11, 9)], when, low, second, third);
            return 2;
        }
        /* Memory: a register and a small distance, counted in units of the size */
        case 6: case 7: case 8: {
            static const char *const NAMES[6] = { "str", "ldr", "strb", "ldrb", "strh", "ldrh" };
            static const unsigned SIZES[3] = { 4, 1, 2 };
            unsigned kind = BITS(15, 12) - 6, distance = BITS(10, 6) * SIZES[kind];
            say("%s%s %s, [%s", NAMES[kind * 2 + BIT(11)], when, low, second);
            if (distance) say(", #%u", distance);
            say("]");
            return 2;
        }
        /* Memory on the stack */
        case 9:
            say("%s%s %s, [sp", BIT(11) ? "ldr" : "str", when, eighth);
            if (BITS(7, 0)) say(", #%u", BITS(7, 0) * 4);
            say("]");
            return 2;
        /* An address near this code, or on the stack */
        case 10:
            if (BIT(11)) { say("add%s %s, sp, #%u", when, eighth, BITS(7, 0) * 4); return 2; }
            say("adr%s %s, #%u", when, eighth, BITS(7, 0) * 4);
            out->flow = FLOW_DATA;
            out->target = (int64_t)((pc & ~3u) + BITS(7, 0) * 4);
            return 2;
        /* Everything else: push, pop, short jumps if a register is 0, and "it", which gives the next ones a condition */
        case 11:
            switch (BITS(11, 8)) {
                case 0: say("%s%s sp, #%u", BIT(7) ? "sub" : "add", when, BITS(6, 0) * 4); return 2;
                case 1: case 3: case 9: case 11:
                    if (out->if_then) return 0;
                    out->target = (int64_t)(pc + (BIT(9) << 6 | BITS(7, 3) << 1));
                    out->flow = FLOW_BRANCH;
                    say("cb%sz %s, 0x%x", BIT(11) ? "n" : "", low, (unsigned)out->target);
                    return 2;
                case 2: { static const char *const NAMES[4] = { "sxth", "sxtb", "uxth", "uxtb" }; say("%s%s %s, %s", NAMES[BITS(7, 6)], when, low, second); return 2; }
                case 4: case 5:
                    if (BITS(8, 0) == 0) return 0;
                    say("push%s ", when); say_registers(out, BITS(7, 0) | BIT(8) << 14); return 2;
                case 6:
                    if (out->if_then) return 0;
                    if ((w & 0xfff7) == 0xb650) { say("setend %s", BIT(3) ? "be" : "le"); return 2; }
                    if ((w & 0xffe8) == 0xb660 && BITS(2, 0)) { say("cps%s %s%s%s", BIT(4) ? "id" : "ie", BIT(2) ? "a" : "", BIT(1) ? "i" : "", BIT(0) ? "f" : ""); return 2; }
                    return 0;
                case 10: { static const char *const NAMES[4] = { "rev", "rev16", NULL, "revsh" }; if (!NAMES[BITS(7, 6)]) return 0; say("%s%s %s, %s", NAMES[BITS(7, 6)], when, low, second); return 2; }
                case 12: case 13:
                    if (BITS(8, 0) == 0) return 0;
                    say("pop%s ", when); say_registers(out, BITS(7, 0) | BIT(8) << 15);
                    if (BIT(8)) out->flow = FLOW_RETURN;
                    return 2;
                case 14: say("bkpt #%u", BITS(7, 0)); out->flow = FLOW_STOP; return 2;
                case 15: {
                    static const char *const HINTS[5] = { "nop", "yield", "wfe", "wfi", "sev" };
                    if (BITS(3, 0) == 0) { if (BITS(7, 4) < 5) say("%s%s", HINTS[BITS(7, 4)], when); else say("hint%s #%u", when, BITS(7, 4)); return 2; }
                    /* it, itt, ite ...: conditions for the next 1 to 4 instructions */
                    unsigned first = BITS(7, 4), mask = BITS(3, 0);
                    if (out->if_then || first == 15 || (first == 14 && (mask & (mask - 1)))) return 0;
                    say("it");
                    for (unsigned bit = 3; mask & ((1u << bit) - 1); bit--) say("%s", (mask >> bit & 1) == (first & 1) ? "t" : "e");
                    say(" %s", first == 14 ? "al" : CONDITIONS[first]);
                    out->if_then = (uint8_t)w;
                    return 2;
                }
                default: return 0;
            }
        case 12:
            if (BITS(7, 0) == 0) return 0;
            say("%s%s %s%s, ", BIT(11) ? "ldm" : "stm", when, eighth, BIT(11) && (w >> BITS(10, 8) & 1) ? "" : "!");
            say_registers(out, BITS(7, 0));
            return 2;
        case 13:
            if (BITS(11, 8) == 14) { say("udf #%u", BITS(7, 0)); out->flow = FLOW_STOP; return 2; }
            if (BITS(11, 8) == 15) { say("svc%s #%u", when, BITS(7, 0)); return 2; }
            if (out->if_then) return 0;
            out->target = (int64_t)(pc + (uint32_t)((int32_t)(int8_t)(w & 0xff) * 2));
            out->flow = FLOW_BRANCH;
            say("b%s 0x%x", CONDITIONS[BITS(11, 8)], (unsigned)out->target);
            return 2;
        default:
            out->target = (int64_t)(pc + (uint32_t)((int32_t)(w << 21) >> 20));
            out->flow = FLOW_JUMP;
            say("b%s 0x%x", when, (unsigned)out->target);
            return 2;
    }
}

/* One Thumb instruction. The first bits say whether it has 2 or 4 bytes. "if_then" remembers an it instruction, which makes up to four after it
 * depend on a condition. */
size_t decode_thumb(Instruction *out) {
    if (out->left < 2) return 0;
    uint32_t w = (uint32_t)out->bytes[0] | (uint32_t)out->bytes[1] << 8;
    uint8_t state = out->if_then;
    const char *when = state ? CONDITIONS[state >> 4] : "";
    size_t length;
    out->pc = out->address + 4;
    if (w >> 11 > 0x1c) {
        if (out->left < 4) return 0;
        length = thumb_long(out, w << 16 | (uint32_t)out->bytes[2] | (uint32_t)out->bytes[3] << 8, when);
    } else length = thumb_short(out, w, when, state ? when : "s");
    if (state) {   /* the next instruction is the next one of the "it" */
        out->if_then = length && (state & 7) ? (uint8_t)((state & 0xe0) | (state << 1 & 0x1f)) : 0;
        if (*when && (out->flow == FLOW_JUMP || out->flow == FLOW_RETURN)) out->flow = FLOW_BRANCH;
    }
    return length;
}
