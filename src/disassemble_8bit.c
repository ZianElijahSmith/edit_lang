/* The 8-bit processors: the 6502 (C64, Apple II, NES), the Z80 (ZX Spectrum, CP/M, arcade machines), the one of the
 * Game Boy, and AVR (Arduino Uno). Numbers are written 0x10 here, as everywhere in edit, and not $10 or 10h.
 *
 * This file, disassemble_8bit.c, is used by disassemble.c. What they use is declared in disassemble.h. */
#include "disassemble.h"

#include <stdio.h>
#include <string.h>

#define say(...) instruction_say(out, __VA_ARGS__)

/* ---------- 6502 ---------- */

/* How an instruction finds what it works on: # number, z x y zero page, a X Y absolute, i (n,x), j (n),y, J (n) of jmp,
 * r relative, A the accumulator, - nothing
 *
 * 256 entries, one for each value of a byte, so a uint8_t can never point past the end. Those that aren't named here are NULL. The two
 * consts: neither the texts nor the addresses in the table change. */
static const char *const MOS[256] = {
    [0x00] = "brk -", [0x01] = "ora i", [0x05] = "ora z", [0x06] = "asl z", [0x08] = "php -", [0x09] = "ora #", [0x0a] = "asl A", [0x0d] = "ora a", [0x0e] = "asl a",
    [0x10] = "bpl r", [0x11] = "ora j", [0x15] = "ora x", [0x16] = "asl x", [0x18] = "clc -", [0x19] = "ora Y", [0x1d] = "ora X", [0x1e] = "asl X",
    [0x20] = "jsr a", [0x21] = "and i", [0x24] = "bit z", [0x25] = "and z", [0x26] = "rol z", [0x28] = "plp -", [0x29] = "and #", [0x2a] = "rol A", [0x2c] = "bit a", [0x2d] = "and a", [0x2e] = "rol a",
    [0x30] = "bmi r", [0x31] = "and j", [0x35] = "and x", [0x36] = "rol x", [0x38] = "sec -", [0x39] = "and Y", [0x3d] = "and X", [0x3e] = "rol X",
    [0x40] = "rti -", [0x41] = "eor i", [0x45] = "eor z", [0x46] = "lsr z", [0x48] = "pha -", [0x49] = "eor #", [0x4a] = "lsr A", [0x4c] = "jmp a", [0x4d] = "eor a", [0x4e] = "lsr a",
    [0x50] = "bvc r", [0x51] = "eor j", [0x55] = "eor x", [0x56] = "lsr x", [0x58] = "cli -", [0x59] = "eor Y", [0x5d] = "eor X", [0x5e] = "lsr X",
    [0x60] = "rts -", [0x61] = "adc i", [0x65] = "adc z", [0x66] = "ror z", [0x68] = "pla -", [0x69] = "adc #", [0x6a] = "ror A", [0x6c] = "jmp J", [0x6d] = "adc a", [0x6e] = "ror a",
    [0x70] = "bvs r", [0x71] = "adc j", [0x75] = "adc x", [0x76] = "ror x", [0x78] = "sei -", [0x79] = "adc Y", [0x7d] = "adc X", [0x7e] = "ror X",
    [0x81] = "sta i", [0x84] = "sty z", [0x85] = "sta z", [0x86] = "stx z", [0x88] = "dey -", [0x8a] = "txa -", [0x8c] = "sty a", [0x8d] = "sta a", [0x8e] = "stx a",
    [0x90] = "bcc r", [0x91] = "sta j", [0x94] = "sty x", [0x95] = "sta x", [0x96] = "stx y", [0x98] = "tya -", [0x99] = "sta Y", [0x9a] = "txs -", [0x9d] = "sta X",
    [0xa0] = "ldy #", [0xa1] = "lda i", [0xa2] = "ldx #", [0xa4] = "ldy z", [0xa5] = "lda z", [0xa6] = "ldx z", [0xa8] = "tay -", [0xa9] = "lda #", [0xaa] = "tax -", [0xac] = "ldy a", [0xad] = "lda a", [0xae] = "ldx a",
    [0xb0] = "bcs r", [0xb1] = "lda j", [0xb4] = "ldy x", [0xb5] = "lda x", [0xb6] = "ldx y", [0xb8] = "clv -", [0xb9] = "lda Y", [0xba] = "tsx -", [0xbc] = "ldy X", [0xbd] = "lda X", [0xbe] = "ldx Y",
    [0xc0] = "cpy #", [0xc1] = "cmp i", [0xc4] = "cpy z", [0xc5] = "cmp z", [0xc6] = "dec z", [0xc8] = "iny -", [0xc9] = "cmp #", [0xca] = "dex -", [0xcc] = "cpy a", [0xcd] = "cmp a", [0xce] = "dec a",
    [0xd0] = "bne r", [0xd1] = "cmp j", [0xd5] = "cmp x", [0xd6] = "dec x", [0xd8] = "cld -", [0xd9] = "cmp Y", [0xdd] = "cmp X", [0xde] = "dec X",
    [0xe0] = "cpx #", [0xe1] = "sbc i", [0xe4] = "cpx z", [0xe5] = "sbc z", [0xe6] = "inc z", [0xe8] = "inx -", [0xe9] = "sbc #", [0xea] = "nop -", [0xec] = "cpx a", [0xed] = "sbc a", [0xee] = "inc a",
    [0xf0] = "beq r", [0xf1] = "sbc j", [0xf5] = "sbc x", [0xf6] = "inc x", [0xf8] = "sed -", [0xf9] = "sbc Y", [0xfd] = "sbc X", [0xfe] = "inc X",
};

/* One 6502 instruction. The table MOS says for each first byte what it's called and how its value is written; that also says how long it is. */
size_t decode_6502(Instruction *out) {
    uint8_t code = out->bytes[0];
    if (!MOS[code]) return 0;
    char how = MOS[code][4];
    size_t length = how == '-' || how == 'A' ? 1 : strchr("aXYJ", how) ? 3 : 2;
    if (length > out->left) return 0;
    /* unsigned, here and below, for bits that are cut out of an instruction: at most 32 of them, and >> has to shift in zeros */
    unsigned number = length == 1 ? 0 : length == 2 ? out->bytes[1] : out->bytes[1] | (unsigned)out->bytes[2] << 8;
    say("%.3s", MOS[code]);
    switch (how) {
        case '-': break;
        case 'A': say(" a"); break;
        case '#': say(" #0x%02x", number); break;
        case 'z': say(" 0x%02x", number); break;
        case 'x': say(" 0x%02x,x", number); break;
        case 'y': say(" 0x%02x,y", number); break;
        case 'a': say(" 0x%04x", number); break;
        case 'X': say(" 0x%04x,x", number); break;
        case 'Y': say(" 0x%04x,y", number); break;
        case 'i': say(" (0x%02x,x)", number); break;
        case 'j': say(" (0x%02x),y", number); break;
        case 'J': say(" (0x%04x)", number); break;
        default:
            out->flow = FLOW_BRANCH;
            /* the distance is one byte with a sign (int8_t). It becomes 64 bits wide with that sign, and then a uint64_t: that sum may go
             * around */
            out->target = (int64_t)((out->address + 2 + (uint64_t)(int64_t)(int8_t)number) & 0xffff);
            say(" 0x%04x", (unsigned)out->target);
            return 2;
    }
    switch (code) {
        case 0x20: out->flow = FLOW_CALL; out->target = number; break;
        case 0x4c: out->flow = FLOW_JUMP; out->target = number; break;
        case 0x6c: out->flow = FLOW_JUMP; break;
        case 0x40: case 0x60: out->flow = FLOW_RETURN; break;
        case 0x00: out->flow = FLOW_STOP; break;
        default: if (how == 'z' || how == 'a') { out->flow = FLOW_DATA; out->target = number; }
    }
    return length;
}

/* ---------- Z80 and Game Boy ---------- */

static const char *const EIGHT[8] = { "b", "c", "d", "e", "h", "l", "(hl)", "a" };
static const char *const PAIRS[4] = { "bc", "de", "hl", "sp" };
static const char *const TESTS[8] = { "nz", "z", "nc", "c", "po", "pe", "p", "m" };
static const char *const SUMS[8] = { "add a,", "adc a,", "sub ", "sbc a,", "and ", "xor ", "or ", "cp " };
static const char *const TURNS[8] = { "rlc", "rrc", "rl", "rr", "sla", "sra", "sll", "srl" };

/* What's known while one instruction is read. distance is an int8_t: the processor takes it as -128 to 127. memory is the room for a text
 * like "(ix+0x05)". small() gives its address back, so that text is only good as long as this struct is there. */
typedef struct { Instruction *out; size_t at; bool too_short, gameboy; const char *index; int8_t distance; bool has_distance; char memory[16]; } Zilog;

/* The next byte of the instruction. At the end of the data it notes "too short" and gives 0. */
static unsigned next_byte(Zilog *z) {
    if (z->at >= z->out->left) { z->too_short = true; return 0; }
    return z->out->bytes[z->at++];
}

/* Two bytes as one number, the lower first. */
static unsigned next_two(Zilog *z) { unsigned low = next_byte(z); return low | next_byte(z) << 8; }

/* One of the 8 small registers. After a dd or fd byte h, l and (hl) are parts of ix or iy; "whole": h and l stay h and l. */
static const char *small(Zilog *z, unsigned number, bool whole) {
    if (!z->index) return EIGHT[number];
    if (number == 6) {
        if (!z->has_distance) { z->distance = (int8_t)next_byte(z); z->has_distance = true; }
        int distance = z->distance;
        snprintf(z->memory, sizeof(z->memory), "(%s%s0x%02x)", z->index, distance < 0 ? "-" : "+", distance < 0 ? -distance : distance);
        return z->memory;
    }
    if (whole) return EIGHT[number];
    bool x = z->index[1] == 'x';
    return number == 4 ? (x ? "ixh" : "iyh") : number == 5 ? (x ? "ixl" : "iyl") : EIGHT[number];
}

/* The name of a pair of registers. After the bytes dd or fd, hl means ix or iy. */
static const char *pair(Zilog *z, unsigned number) { return number == 2 && z->index ? z->index : PAIRS[number]; }

/* Notes where the instruction can go. */
static void goes(Zilog *z, Flow flow, unsigned target) { z->out->flow = flow; z->out->target = target; }

/* The goal of a short jump: a distance from the next instruction. */
static unsigned relative(Zilog *z) { int8_t distance = (int8_t)next_byte(z); return (unsigned)(z->out->address + z->at + (uint64_t)(int64_t)distance) & 0xffff; }

/* Instructions after the byte cb: about single bits. */
static bool decode_cb(Zilog *z) {
    Instruction *out = z->out;
    const char *what = NULL;
    if (z->index) what = small(z, 6, false);   /* dd cb distance code */
    unsigned code = next_byte(z), number = code >> 3 & 7, which = code & 7;
    if (!z->index) what = EIGHT[which];
    if (code < 0x40) {
        if (number == 6 && !z->gameboy) { if (z->index) return false; say("sll %s", what); return true; }   /* works, but Zilog never said so */
        say("%s %s", number == 6 ? "swap" : TURNS[number], what);
    } else say("%s %u,%s", code < 0x80 ? "bit" : code < 0xc0 ? "res" : "set", number, what);
    if (z->index && which != 6) { if (code >= 0x40 && code < 0x80) return false; say(",%s", EIGHT[which]); }
    return true;
}

/* Instructions after the byte ed: the ones that the Z80 added. */
static bool decode_ed(Zilog *z) {
    Instruction *out = z->out;
    unsigned code = next_byte(z), row = code >> 3 & 7;
    if (code >= 0xa0 && code < 0xc0 && (code & 7) < 4 && row >= 4) {
        static const char *const STEPS[4][4] = { { "ldi", "cpi", "ini", "outi" }, { "ldd", "cpd", "ind", "outd" }, { "ldir", "cpir", "inir", "otir" }, { "lddr", "cpdr", "indr", "otdr" } };
        say("%s", STEPS[row - 4][code & 3]);
        return true;
    }
    if (code < 0x40 || code >= 0x80) return false;
    switch (code & 7) {
        case 0: say("in %s,(c)", row == 6 ? "f" : EIGHT[row]); return true;   /* these two with row 6 work, but Zilog never said so */
        case 1: say("out (c),%s", row == 6 ? "0" : EIGHT[row]); return true;
        case 2: say("%s hl,%s", row & 1 ? "adc" : "sbc", PAIRS[row >> 1]); return true;
        case 3: {
            unsigned address = next_two(z);
            if (row & 1) say("ld %s,(0x%04x)", PAIRS[row >> 1], address); else say("ld (0x%04x),%s", address, PAIRS[row >> 1]);
            goes(z, FLOW_DATA, address);
            return true;
        }
        case 4: if (row) return false; say("neg"); return true;
        case 5: if (row > 1) return false; say(row ? "reti" : "retn"); out->flow = FLOW_RETURN; return true;
        case 6: { static const char *const MODES[8] = { "im 0", NULL, "im 1", "im 2" }; if (!MODES[row]) return false; say("%s", MODES[row]); return true; }
        default: {
            static const char *const LAST[8] = { "ld i,a", "ld r,a", "ld a,i", "ld a,r", "rrd", "rld", NULL, NULL };
            if (!LAST[row]) return false;
            say("%s", LAST[row]);
            return true;
        }
    }
}

/* What the Game Boy has where the Z80 has something else. False: it's the same there. */
static bool decode_only_gameboy(Zilog *z, unsigned code, bool *ok) {
    Instruction *out = z->out;
    static const char *const PLAIN[4] = { "ld (hl+),a", "ld a,(hl+)", "ld (hl-),a", "ld a,(hl-)" };
    *ok = true;
    switch (code) {
        case 0x08: { unsigned address = next_two(z); say("ld (0x%04x),sp", address); goes(z, FLOW_DATA, address); return true; }
        case 0x10: if (z->at < out->left && out->bytes[z->at] == 0) z->at++; say("stop"); out->flow = FLOW_STOP; return true;
        case 0x22: case 0x2a: case 0x32: case 0x3a: say("%s", PLAIN[(code - 0x22) >> 3]); return true;
        case 0xe0: case 0xf0: {
            unsigned address = 0xff00 + next_byte(z);
            if (code == 0xe0) say("ldh (0x%04x),a", address); else say("ldh a,(0x%04x)", address);
            goes(z, FLOW_DATA, address);
            return true;
        }
        case 0xe2: say("ldh (c),a"); return true;
        case 0xf2: say("ldh a,(c)"); return true;
        case 0xe8: case 0xf8: {
            int distance = (int8_t)next_byte(z);
            if (code == 0xe8) say("add sp,%s0x%02x", distance < 0 ? "-" : "", distance < 0 ? -distance : distance);
            else say("ld hl,sp%s0x%02x", distance < 0 ? "-" : "+", distance < 0 ? -distance : distance);
            return true;
        }
        case 0xea: case 0xfa: {
            unsigned address = next_two(z);
            if (code == 0xea) say("ld (0x%04x),a", address); else say("ld a,(0x%04x)", address);
            goes(z, FLOW_DATA, address);
            return true;
        }
        case 0xd9: say("reti"); out->flow = FLOW_RETURN; return true;
        case 0xd3: case 0xdb: case 0xdd: case 0xe3: case 0xe4: case 0xeb: case 0xec: case 0xed: case 0xf4: case 0xfc: case 0xfd: *ok = false; return true;
        default: return false;
    }
}

/* All the others. Their bits come in groups: the upper two, then three, then three. That's why "row" and "column" are written in octal in old
 * manuals. */
static bool decode_plain(Zilog *z, unsigned code) {
    Instruction *out = z->out;
    unsigned row = code >> 3 & 7, column = code & 7;
    bool ok;
    if (z->gameboy && decode_only_gameboy(z, code, &ok)) return ok;
    if (code >= 0x40 && code < 0x80) {
        if (code == 0x76) { if (z->index) return false; say("halt"); out->flow = FLOW_STOP; return true; }
        bool memory = row == 6 || column == 6;
        const char *to = small(z, row, memory), *from = small(z, column, memory);
        if (z->index && !memory && to == EIGHT[row] && from == EIGHT[column]) return false;
        say("ld %s,%s", to, from);
        return true;
    }
    if (code >= 0x80 && code < 0xc0) {
        const char *from = small(z, column, false);
        if (z->index && from == EIGHT[column]) return false;
        say("%s%s", SUMS[row], from);
        return true;
    }
    /* an index byte before an instruction without hl does nothing: that's hardly code */
    if (z->index && (code == 0 || !strchr("\x09\x19\x21\x22\x23\x24\x25\x26\x29\x2a\x2b\x2c\x2d\x2e\x34\x35\x36\x39\xe1\xe3\xe5\xe9\xf9", (int)code))) return false;
    if (code < 0x40) switch (column) {
        case 0:
            if (row == 0) say("nop");
            else if (row == 1) say("ex af,af'");
            else {
                unsigned target = relative(z);
                if (row == 2) say("djnz 0x%04x", target);
                else if (row == 3) say("jr 0x%04x", target);
                else say("jr %s,0x%04x", TESTS[row - 4], target);
                goes(z, row == 3 ? FLOW_JUMP : FLOW_BRANCH, target);
            }
            return true;
        case 1: if (row & 1) say("add %s,%s", pair(z, 2), pair(z, row >> 1)); else { const char *to = pair(z, row >> 1); say("ld %s,0x%04x", to, next_two(z)); } return true;
        case 2: {
            if (row < 4) { const char *to = PAIRS[row >> 1]; if (row & 1) say("ld a,(%s)", to); else say("ld (%s),a", to); return true; }
            unsigned address = next_two(z);
            const char *what = row < 6 ? pair(z, 2) : "a";
            if (row & 1) say("ld %s,(0x%04x)", what, address); else say("ld (0x%04x),%s", address, what);
            goes(z, FLOW_DATA, address);
            return true;
        }
        case 3: say("%s %s", row & 1 ? "dec" : "inc", pair(z, row >> 1)); return true;
        case 4: say("inc %s", small(z, row, false)); return true;
        case 5: say("dec %s", small(z, row, false)); return true;
        case 6: { const char *to = small(z, row, false); say("ld %s,0x%02x", to, next_byte(z)); return true; }
        default: { static const char *const LAST[8] = { "rlca", "rrca", "rla", "rra", "daa", "cpl", "scf", "ccf" }; say("%s", LAST[row]); return true; }
    }
    switch (column) {
        case 0: say("ret %s", TESTS[row]); out->flow = FLOW_BRANCH; return true;
        case 1:
            if (!(row & 1)) say("pop %s", row == 6 ? "af" : pair(z, row >> 1));
            else if (row == 1) { say("ret"); out->flow = FLOW_RETURN; }
            else if (row == 3) say("exx");
            else if (row == 5) { say("jp (%s)", pair(z, 2)); out->flow = FLOW_JUMP; }
            else say("ld sp,%s", pair(z, 2));
            return true;
        case 2: { unsigned target = next_two(z); say("jp %s,0x%04x", TESTS[row], target); goes(z, FLOW_BRANCH, target); return true; }
        case 3:
            if (row == 0) { unsigned target = next_two(z); say("jp 0x%04x", target); goes(z, FLOW_JUMP, target); }
            else if (row == 1) return decode_cb(z);
            else if (row == 2) say("out (0x%02x),a", next_byte(z));
            else if (row == 3) say("in a,(0x%02x)", next_byte(z));
            else if (row == 4) say("ex (sp),%s", pair(z, 2));
            else say("%s", row == 5 ? "ex de,hl" : row == 6 ? "di" : "ei");
            return true;
        case 4: { unsigned target = next_two(z); say("call %s,0x%04x", TESTS[row], target); goes(z, FLOW_CALL, target); return true; }
        case 5:
            if (!(row & 1)) say("push %s", row == 6 ? "af" : pair(z, row >> 1));
            else if (row == 1) { unsigned target = next_two(z); say("call 0x%04x", target); goes(z, FLOW_CALL, target); }
            else return false;
            return true;
        case 6: say("%s0x%02x", SUMS[row], next_byte(z)); return true;
        default: say("rst 0x%02x", row * 8); goes(z, FLOW_CALL, row * 8); return true;
    }
}

/* One instruction of a Z80 or Game Boy. They share most, and the Game Boy uses some bytes for things of its own. */
static size_t decode_zilog(Instruction *out, bool gameboy) {
    Zilog z = { .out = out, .gameboy = gameboy };
    unsigned code = next_byte(&z);
    bool ok;
    if (!gameboy && (code == 0xdd || code == 0xfd)) {
        z.index = code == 0xdd ? "ix" : "iy";
        code = next_byte(&z);
        ok = !z.too_short && (code == 0xcb ? decode_cb(&z) : code != 0xdd && code != 0xfd && code != 0xed && decode_plain(&z, code));
    } else ok = !gameboy && code == 0xed ? decode_ed(&z) : decode_plain(&z, code);
    return ok && !z.too_short ? z.at : 0;
}

size_t decode_z80(Instruction *out)     { return decode_zilog(out, false); }
size_t decode_gameboy(Instruction *out) { return decode_zilog(out, true); }

/* ---------- AVR ---------- */

/* Addresses count bytes, as in the files from avr-gcc; the data sheets count words of 2 bytes. */
size_t decode_avr(Instruction *out) {
    if (out->left < 2) return 0;
    unsigned w = out->bytes[0] | (unsigned)out->bytes[1] << 8;
    unsigned d = w >> 4 & 31, r = (w & 15) | (w >> 5 & 16), number = (w >> 4 & 0xf0) | (w & 15), high = 16 + (w >> 4 & 15);
    static const char *const TWO[16] = { NULL, "cpc", "sbc", "add", "cpse", "cp", "sub", "adc", "and", "eor", "or", "mov" };
    static const char *const NUMBERS[16] = { [3] = "cpi", [4] = "sbci", [5] = "subi", [6] = "ori", [7] = "andi", [14] = "ldi" };
    unsigned group = w >> 12;
    if (w == 0) { say("nop"); return 2; }
    if (w >> 8 == 1) { say("movw r%u, r%u", (w >> 4 & 15) * 2, (w & 15) * 2); return 2; }
    if (w >> 8 == 2) { say("muls r%u, r%u", high, 16 + (w & 15)); return 2; }
    if (w >> 8 == 3) {
        static const char *const NAMES[4] = { "mulsu", "fmul", "fmuls", "fmulsu" };
        say("%s r%u, r%u", NAMES[(w >> 6 & 2) | (w >> 3 & 1)], 16 + (w >> 4 & 7), 16 + (w & 7));
        return 2;
    }
    if (group < 3) {
        if (!TWO[w >> 10]) return 0;
        const char *alone = d == r ? (w >> 10 == 3 ? "lsl" : w >> 10 == 7 ? "rol" : w >> 10 == 8 ? "tst" : w >> 10 == 9 ? "clr" : NULL) : NULL;
        if (alone) say("%s r%u", alone, d); else say("%s r%u, r%u", TWO[w >> 10], d, r);
        if (w >> 10 == 4) out->flow = FLOW_BRANCH;
        return 2;
    }
    if (NUMBERS[group]) { say("%s r%u, 0x%02x", NUMBERS[group], high, number); return 2; }
    if ((w & 0xd000) == 0x8000) {   /* ldd, std: y or z and a distance */
        unsigned distance = (w >> 8 & 0x20) | (w >> 7 & 0x18) | (w & 7);
        char place[8] = { w & 8 ? 'y' : 'z', 0 };
        if (distance) snprintf(place + 1, sizeof(place) - 1, "+%u", distance);
        if (w & 0x200) say("%s %s, r%u", distance ? "std" : "st", place, d); else say("%s r%u, %s", distance ? "ldd" : "ld", d, place);
        return 2;
    }
    switch (group) {
        case 9: break;
        case 11: {
            unsigned port = (w >> 5 & 0x30) | (w & 15);
            if (w & 0x800) say("out 0x%02x, r%u", port, d); else say("in r%u, 0x%02x", d, port);
            return 2;
        }
        case 12: case 13: {
            int distance = ((int)((w & 0xfff) ^ 0x800) - 0x800) * 2;
            out->target = (int64_t)out->address + 2 + distance;
            if (out->target < 0) out->target = NO_TARGET;
            out->flow = group == 12 ? FLOW_JUMP : FLOW_CALL;
            if (out->target < 0) say("%s .%d", group == 12 ? "rjmp" : "rcall", distance); else say("%s 0x%x", group == 12 ? "rjmp" : "rcall", (unsigned)out->target);
            return 2;
        }
        default: {   /* 15 */
            static const char *const SET[8] = { "brcs", "breq", "brmi", "brvs", "brlt", "brhs", "brts", "brie" }, *const CLEAR[8] = { "brcc", "brne", "brpl", "brvc", "brge", "brhc", "brtc", "brid" };
            if (w & 0x800) {
                static const char *const BITS[4] = { "bld", "bst", "sbrc", "sbrs" };
                if (w & 8) return 0;
                say("%s r%u, %u", BITS[w >> 9 & 3], d, w & 7);
                if (w & 0x400) out->flow = FLOW_BRANCH;
                return 2;
            }
            int distance = ((int)((w >> 3 & 0x7f) ^ 0x40) - 0x40) * 2;
            out->target = (int64_t)out->address + 2 + distance;
            out->flow = FLOW_BRANCH;
            say("%s ", (w & 0x400 ? CLEAR : SET)[w & 7]);
            if (out->target < 0) { say(".%d", distance); out->target = NO_TARGET; } else say("0x%x", (unsigned)out->target);
            return 2;
        }
    }
    unsigned kind = w >> 8 & 15, low = w & 15;
    if (kind >= 12) { say("mul r%u, r%u", d, r); return 2; }
    if (kind >= 8) {
        static const char *const BITS[4] = { "cbi", "sbic", "sbi", "sbis" };
        say("%s 0x%02x, %u", BITS[kind - 8], w >> 3 & 31, w & 7);
        if (kind & 1) out->flow = FLOW_BRANCH;
        return 2;
    }
    if (kind >= 6) {
        static const char *const LEFT[4] = { "r24", "r26", "r28", "r30" };
        say("%s %s, 0x%02x", kind == 6 ? "adiw" : "sbiw", LEFT[w >> 4 & 3], (w >> 2 & 0x30) | low);
        return 2;
    }
    if (kind < 4) {
        static const char *const LOADS[16] = { NULL, "ld r%u, z+", "ld r%u, -z", NULL, "lpm r%u, z", "lpm r%u, z+", "elpm r%u, z", "elpm r%u, z+", NULL, "ld r%u, y+", "ld r%u, -y", NULL, "ld r%u, x", "ld r%u, x+", "ld r%u, -x", "pop r%u" };
        static const char *const STORES[16] = { NULL, "st z+, r%u", "st -z, r%u", NULL, "xch z, r%u", "las z, r%u", "lac z, r%u", "lat z, r%u", NULL, "st y+, r%u", "st -y, r%u", NULL, "st x, r%u", "st x+, r%u", "st -x, r%u", "push r%u" };
        if (low == 0) {
            if (out->left < 4) return 0;
            unsigned address = out->bytes[2] | (unsigned)out->bytes[3] << 8;
            if (kind < 2) say("lds r%u, 0x%04x", d, address); else say("sts 0x%04x, r%u", address, d);
            out->flow = FLOW_DATA;
            out->target = address;
            return 4;
        }
        const char *form = (kind < 2 ? LOADS : STORES)[low], *place = form ? strstr(form, "%u") : NULL;
        if (!place) return 0;
        say("%.*s%u%s", (int)(place - form), form, d, place + 2);
        return 2;
    }
    /* 0x94.., 0x95..: one register, the flags, and jumps */
    static const char *const ONE[16] = { "com", "neg", "swap", "inc", NULL, "asr", "lsr", "ror", NULL, NULL, "dec" };
    if (ONE[low]) { say("%s r%u", ONE[low], d); return 2; }
    if (low >= 12) {
        if (out->left < 4) return 0;
        unsigned target = (((w >> 3 & 0x3e) | (w & 1)) << 16 | out->bytes[2] | (unsigned)out->bytes[3] << 8) * 2;
        say("%s 0x%x", low < 14 ? "jmp" : "call", target);
        out->flow = low < 14 ? FLOW_JUMP : FLOW_CALL;
        out->target = target;
        return 4;
    }
    if (low == 11 && kind == 4) { say("des %u", w >> 4 & 15); return 2; }
    if (low == 8 && kind == 4) {
        static const char *const FLAGS[16] = { "sec", "sez", "sen", "sev", "ses", "seh", "set", "sei", "clc", "clz", "cln", "clv", "cls", "clh", "clt", "cli" };
        say("%s", FLAGS[w >> 4 & 15]);
        return 2;
    }
    switch (w) {
        case 0x9409: say("ijmp");   out->flow = FLOW_JUMP;   return 2;
        case 0x9419: say("eijmp");  out->flow = FLOW_JUMP;   return 2;
        case 0x9509: say("icall");  out->flow = FLOW_CALL;   return 2;
        case 0x9519: say("eicall"); out->flow = FLOW_CALL;   return 2;
        case 0x9508: say("ret");    out->flow = FLOW_RETURN; return 2;
        case 0x9518: say("reti");   out->flow = FLOW_RETURN; return 2;
        case 0x9588: say("sleep");  return 2;
        case 0x9598: say("break");  out->flow = FLOW_STOP;   return 2;
        case 0x95a8: say("wdr");    return 2;
        case 0x95c8: say("lpm");    return 2;
        case 0x95d8: say("elpm");   return 2;
        case 0x95e8: say("spm");    return 2;
        case 0x95f8: say("spm z+"); return 2;
        default: return 0;
    }
}
