/* 16-bit code of the 8086, 32-bit code of the 80386, 80486 and Pentium with its decimals (x87), and 64-bit code with SSE2,
 * which is what C compilers make for any x86-64 processor. All as NASM writes it. One set of instructions: only the size of a
 * word that isn't said to be another one differs, and 64-bit code has a prefix (rex) for more registers and wider numbers.
 *
 * This file, disassemble_x86.c, is used by disassemble.c and own_code.c. What they use is declared in disassemble.h. */
#include "disassemble.h"

#include <stdio.h>
#include <string.h>

#define say(...) instruction_say(out, __VA_ARGS__)

static const char *const BYTES[8] = { "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh" };
static const char *const WORDS[8] = { "ax", "cx", "dx", "bx", "sp", "bp", "si", "di" };
static const char *const DOUBLES[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
static const char *const QUADS[8] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi" };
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

/* SSE and SSE2, after 0f. Which of the four an instruction is depends on the prefix: none, 66, f3 or f2. V is an xmm register,
 * W one or memory of this size (x: 16 bytes), U only a register, y a register of 32 or 64 bits. "movhlps" and "movlhps" are what
 * movlps and movhps are called between two registers. */
static const char *const SSE[256][4] = {
    [0x10] = { "movups V,Wx", "movupd V,Wx", "movss V,Wd", "movsd V,Wq" }, [0x11] = { "movups Wx,V", "movupd Wx,V", "movss Wd,V", "movsd Wq,V" },
    [0x12] = { "movlps V,Mq", "movlpd V,Mq", "movsldup V,Wx", "movddup V,Wq" }, [0x13] = { "movlps Mq,V", "movlpd Mq,V" },
    [0x14] = { "unpcklps V,Wx", "unpcklpd V,Wx" }, [0x15] = { "unpckhps V,Wx", "unpckhpd V,Wx" },
    [0x16] = { "movhps V,Mq", "movhpd V,Mq", "movshdup V,Wx" }, [0x17] = { "movhps Mq,V", "movhpd Mq,V" },
    [0x28] = { "movaps V,Wx", "movapd V,Wx" }, [0x29] = { "movaps Wx,V", "movapd Wx,V" }, [0x2a] = { NULL, NULL, "cvtsi2ss V,Ey!", "cvtsi2sd V,Ey!" },
    [0x2b] = { "movntps M,V", "movntpd M,V" }, [0x2c] = { NULL, NULL, "cvttss2si Gy,Wd", "cvttsd2si Gy,Wq" }, [0x2d] = { NULL, NULL, "cvtss2si Gy,Wd", "cvtsd2si Gy,Wq" },
    [0x2e] = { "ucomiss V,Wd", "ucomisd V,Wq" }, [0x2f] = { "comiss V,Wd", "comisd V,Wq" }, [0x50] = { "movmskps Gd,U", "movmskpd Gd,U" },
    [0x51] = { "sqrtps V,Wx", "sqrtpd V,Wx", "sqrtss V,Wd", "sqrtsd V,Wq" }, [0x52] = { "rsqrtps V,Wx", NULL, "rsqrtss V,Wd" }, [0x53] = { "rcpps V,Wx", NULL, "rcpss V,Wd" },
    [0x54] = { "andps V,Wx", "andpd V,Wx" }, [0x55] = { "andnps V,Wx", "andnpd V,Wx" }, [0x56] = { "orps V,Wx", "orpd V,Wx" }, [0x57] = { "xorps V,Wx", "xorpd V,Wx" },
    [0x58] = { "addps V,Wx", "addpd V,Wx", "addss V,Wd", "addsd V,Wq" }, [0x59] = { "mulps V,Wx", "mulpd V,Wx", "mulss V,Wd", "mulsd V,Wq" },
    [0x5a] = { "cvtps2pd V,Wq", "cvtpd2ps V,Wx", "cvtss2sd V,Wd", "cvtsd2ss V,Wq" }, [0x5b] = { "cvtdq2ps V,Wx", "cvtps2dq V,Wx", "cvttps2dq V,Wx" },
    [0x5c] = { "subps V,Wx", "subpd V,Wx", "subss V,Wd", "subsd V,Wq" }, [0x5d] = { "minps V,Wx", "minpd V,Wx", "minss V,Wd", "minsd V,Wq" },
    [0x5e] = { "divps V,Wx", "divpd V,Wx", "divss V,Wd", "divsd V,Wq" }, [0x5f] = { "maxps V,Wx", "maxpd V,Wx", "maxss V,Wd", "maxsd V,Wq" },
    [0x60] = { NULL, "punpcklbw V,Wx" }, [0x61] = { NULL, "punpcklwd V,Wx" }, [0x62] = { NULL, "punpckldq V,Wx" }, [0x63] = { NULL, "packsswb V,Wx" },
    [0x64] = { NULL, "pcmpgtb V,Wx" }, [0x65] = { NULL, "pcmpgtw V,Wx" }, [0x66] = { NULL, "pcmpgtd V,Wx" }, [0x67] = { NULL, "packuswb V,Wx" },
    [0x68] = { NULL, "punpckhbw V,Wx" }, [0x69] = { NULL, "punpckhwd V,Wx" }, [0x6a] = { NULL, "punpckhdq V,Wx" }, [0x6b] = { NULL, "packssdw V,Wx" },
    [0x6c] = { NULL, "punpcklqdq V,Wx" }, [0x6d] = { NULL, "punpckhqdq V,Wx" }, [0x6e] = { NULL, "movd|movq V,Ey!" }, [0x6f] = { NULL, "movdqa V,Wx", "movdqu V,Wx" },
    [0x70] = { NULL, "pshufd V,Wx,Ib", "pshufhw V,Wx,Ib", "pshuflw V,Wx,Ib" }, [0x74] = { NULL, "pcmpeqb V,Wx" }, [0x75] = { NULL, "pcmpeqw V,Wx" }, [0x76] = { NULL, "pcmpeqd V,Wx" },
    [0x7c] = { NULL, "haddpd V,Wx", NULL, "haddps V,Wx" }, [0x7d] = { NULL, "hsubpd V,Wx", NULL, "hsubps V,Wx" },
    [0x7e] = { NULL, "movd|movq Ey!,V", "movq V,Wq" }, [0x7f] = { NULL, "movdqa Wx,V", "movdqu Wx,V" },
    [0xc2] = { "cmpps V,Wx,Ib", "cmppd V,Wx,Ib", "cmpss V,Wd,Ib", "cmpsd V,Wq,Ib" }, [0xc3] = { "movnti M,Gy" }, [0xc4] = { NULL, "pinsrw V,Ek!,Ib" }, [0xc5] = { NULL, "pextrw Gd,U,Ib" },
    [0xc6] = { "shufps V,Wx,Ib", "shufpd V,Wx,Ib" }, [0xd0] = { NULL, "addsubpd V,Wx", NULL, "addsubps V,Wx" },
    [0xd1] = { NULL, "psrlw V,Wx" }, [0xd2] = { NULL, "psrld V,Wx" }, [0xd3] = { NULL, "psrlq V,Wx" }, [0xd4] = { NULL, "paddq V,Wx" }, [0xd5] = { NULL, "pmullw V,Wx" },
    [0xd6] = { NULL, "movq Wq,V" }, [0xd7] = { NULL, "pmovmskb Gd,U" }, [0xd8] = { NULL, "psubusb V,Wx" }, [0xd9] = { NULL, "psubusw V,Wx" }, [0xda] = { NULL, "pminub V,Wx" },
    [0xdb] = { NULL, "pand V,Wx" }, [0xdc] = { NULL, "paddusb V,Wx" }, [0xdd] = { NULL, "paddusw V,Wx" }, [0xde] = { NULL, "pmaxub V,Wx" }, [0xdf] = { NULL, "pandn V,Wx" },
    [0xe0] = { NULL, "pavgb V,Wx" }, [0xe1] = { NULL, "psraw V,Wx" }, [0xe2] = { NULL, "psrad V,Wx" }, [0xe3] = { NULL, "pavgw V,Wx" }, [0xe4] = { NULL, "pmulhuw V,Wx" },
    [0xe5] = { NULL, "pmulhw V,Wx" }, [0xe6] = { NULL, "cvttpd2dq V,Wx", "cvtdq2pd V,Wq", "cvtpd2dq V,Wx" }, [0xe7] = { NULL, "movntdq M,V" },
    [0xe8] = { NULL, "psubsb V,Wx" }, [0xe9] = { NULL, "psubsw V,Wx" }, [0xea] = { NULL, "pminsw V,Wx" }, [0xeb] = { NULL, "por V,Wx" }, [0xec] = { NULL, "paddsb V,Wx" },
    [0xed] = { NULL, "paddsw V,Wx" }, [0xee] = { NULL, "pmaxsw V,Wx" }, [0xef] = { NULL, "pxor V,Wx" }, [0xf0] = { NULL, NULL, NULL, "lddqu V,M" },
    [0xf1] = { NULL, "psllw V,Wx" }, [0xf2] = { NULL, "pslld V,Wx" }, [0xf3] = { NULL, "psllq V,Wx" }, [0xf4] = { NULL, "pmuludq V,Wx" }, [0xf5] = { NULL, "pmaddwd V,Wx" },
    [0xf6] = { NULL, "psadbw V,Wx" }, [0xf7] = { NULL, "maskmovdqu V,U" }, [0xf8] = { NULL, "psubb V,Wx" }, [0xf9] = { NULL, "psubw V,Wx" }, [0xfa] = { NULL, "psubd V,Wx" },
    [0xfb] = { NULL, "psubq V,Wx" }, [0xfc] = { NULL, "paddb V,Wx" }, [0xfd] = { NULL, "paddw V,Wx" }, [0xfe] = { NULL, "paddd V,Wx" },
};

/* What's known while one instruction is read. The uint8_t are bytes as they were in the code. segment is an int, because 0 is one of them
 * (es) and "none" needs a -1. distance has 32 bits and a sign: x86 has no longer ones, also in 64-bit code. */
typedef struct {
    Instruction *out;
    size_t at;                      /* how many bytes have been read */
    bool   quad;                    /* 64-bit code */
    uint8_t rex;                    /* its prefix: 8 a 64-bit number, 4, 2 and 1 a higher register for G, an index and E; or 0 */
    uint8_t first;                  /* 0x66, 0xf3 or 0xf2, which tell the SSE instructions apart, or 0 */
    bool   wide, wide_address, too_short, wide_code;
    int    segment;                 /* the one a prefix asks for, or -1 */
    bool   has_mode;                /* the byte that says what E and G are, and what follows it */
    uint8_t mode;
    bool   is_sse;
    bool   relative;                /* 64-bit: the address is this far from the next instruction */
    int32_t distance;
    char   memory[80];
} X86;

/* Takes the next 1, 2 or 4 bytes as a number. At the end of the data it notes "too short".
 * It gives the bits without a sign. Where they have one, the caller says so: (int8_t)take(x, 1). */
static uint32_t take(X86 *x, int size) {
    uint32_t number = 0;
    if (x->at + (size_t)size > x->out->left) { x->too_short = true; return 0; }
    for (int i = 0; i < size; i++) number |= (uint32_t)x->out->bytes[x->at++] << (i * 8);
    return number;
}

/* The same with 8 bytes. */
static int64_t take_quad(X86 *x) {
    uint64_t low = take(x, 4);
    return (int64_t)(low | (uint64_t)take(x, 4) << 32);
}
/* One of the 16 registers, "size" bytes wide */
static const char *register_name(X86 *x, unsigned number, int size) {
    static const char *const LOW[8] = { "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil" };
    /* static, because the caller gets the address of the name. Four of them, used in turn: so one name doesn't overwrite another that's
     * still needed for the same instruction */
    static char names[4][8];
    static int which;
    if (number < 8) return size == 1 ? (x->rex ? LOW : BYTES)[number] : size == 2 ? WORDS[number] : size == 4 ? DOUBLES[number] : QUADS[number];
    which = (which + 1) % 4;
    snprintf(names[which], sizeof(names[which]), "r%u%s", number & 15, size == 1 ? "b" : size == 2 ? "w" : size == 4 ? "d" : "");
    return names[which];
}

/* "+0x10" or "-0x10".
 * 0u - (uint32_t)distance and not -distance: the lowest int32_t, -2147483648, has no positive one that fits. */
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
    if (x->quad) {
        int size = x->wide_address ? 8 : 4;
        if (kind == 0 && base == 5) {   /* counted from the next instruction, which finish_memory knows */
            x->relative = true;
            x->distance = (int32_t)take(x, 4);
            return;
        }
        bool no_base = false, empty = true;
        if (base == 4) {
            uint32_t parts = take(x, 1);
            unsigned scale = parts >> 6, index = (parts >> 3 & 7) | (x->rex & 2 ? 8 : 0);
            base = parts & 7;
            no_base = base == 5 && kind == 0;
            if (!no_base) { ADD("%s", register_name(x, base | (x->rex & 1 ? 8 : 0), size)); empty = false; }
            if (index != 4) { ADD("%s%s", empty ? "" : "+", register_name(x, index, size)); if (scale) ADD("*%d", 1 << scale); empty = false; }
        } else { ADD("%s", register_name(x, base | (x->rex & 1 ? 8 : 0), size)); empty = false; }
        if (no_base && empty) {
            int64_t address = (int32_t)take(x, 4);
            ADD("0x%llx", (unsigned long long)address & (size == 8 ? ~0ULL : 0xffffffffULL));
            x->out->flow = FLOW_DATA; x->out->target = size == 8 ? address : (int64_t)(uint32_t)address;
        } else if (no_base || kind) used += add_distance(x->memory + used, sizeof(x->memory) - used, kind == 1 ? (int8_t)take(x, 1) : (int32_t)take(x, 4));
    } else if (!x->wide_address) {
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

/* An address that's counted from the next instruction, once the whole length is known: "ahead" bytes are still to come */
static const char *memory_of(X86 *x, int ahead) {
    if (!x->relative) return x->memory;
    uint64_t address = x->out->address + x->at + (uint64_t)ahead + (uint64_t)(int64_t)x->distance;
    x->out->flow = FLOW_DATA; x->out->target = (int64_t)address;
    snprintf(x->memory, sizeof(x->memory), "[%s%srel 0x%llx]", x->segment >= 0 ? SEGMENTS[x->segment] : "", x->segment >= 0 ? ":" : "", (unsigned long long)address);
    return x->memory;
}

/* "byte", "word" and so on, for when no register shows how much is meant. */
static const char *size_name(X86 *x, char size) { return size == 'b' ? "byte " : size == 'w' || size == 'k' ? "word " : size == 'x' ? "oword " : size == 'y' ? (x->rex & 8 ? "qword " : "dword ") : size == 'n' ? (x->wide ? "qword " : "word ") : size == 'v' ? (x->rex & 8 ? "qword " : x->wide ? "dword " : "word ") : size == 'q' ? "qword " : size == 't' ? "tword " : size == 'd' ? "dword " : ""; }

/* Writes a register in the size that's meant: rax, eax, ax and al are parts of the same one. */
static void say_register(X86 *x, unsigned number, char size) {
    Instruction *out = x->out;
    if (size == 'b') say("%s", register_name(x, number, 1));
    else if (size == 'w') say("%s", register_name(x, number, 2));
    else if (size == 'd' || size == 'k') say("%s", register_name(x, number, 4));
    else if (size == 'n') say("%s", register_name(x, number, x->wide ? 8 : 2));   /* 64-bit code: push, pop, call and jmp */
    else say("%s", register_name(x, number, x->rex & 8 ? 8 : size == 'y' || x->wide ? 4 : 2));
}

/* What a jump goes to. In 16-bit code addresses stay below 65536.
 * For 32-bit code the sum is made with uint32_t: it goes around at 4 GB, as in the processor. */
static uint64_t jump_target(X86 *x, int32_t distance) {
    if (x->quad) return x->out->address + x->at + (uint64_t)(int64_t)distance;
    uint32_t target = (uint32_t)x->out->address + (uint32_t)x->at + (uint32_t)distance;
    return x->wide ? target : x->wide_code ? target & 0xffff : ((uint32_t)x->out->address & ~0xffffu) | (target & 0xffff);
}

/* How many bytes of the operands after this one come after the address: the number at the end */
static int bytes_ahead(X86 *x, const char *name) {
    const char *number = strstr(name, ",I");
    return !number ? 0 : number[2] == 'b' || number[2] == 's' ? 1 : number[2] == 'w' || !x->wide ? 2 : 4;
}
static void say_signed(X86 *x, int64_t number) { Instruction *out = x->out; say("%s0x%llx", number < 0 ? "-" : "", number < 0 ? 0ULL - (unsigned long long)number : (unsigned long long)number); }

/* One operand from the tables; "sized": say how big the memory is, because no register shows it. False: not possible. */
static bool say_operand(X86 *x, const char *name, uint8_t opcode, bool sized) {
    Instruction *out = x->out;
    char size = name[0] ? name[1] : 0;
    switch (name[0]) {
        case 'E': case 'M':
            read_mode(x);
            if (x->mode >> 6 == 3) {
                if (name[0] == 'M') return false;
                say_register(x, (x->mode & 7) | (x->rex & 1 ? 8 : 0), size);
            } else say("%s%s", sized || (name[1] && name[2] == '!') ? size_name(x, size) : "", memory_of(x, bytes_ahead(x, name)));
            return true;
        case 'G': read_mode(x); say_register(x, (x->mode >> 3 & 7) | (x->rex & 4 ? 8 : 0), size); return true;
        case 'V': read_mode(x); say("xmm%u", (x->mode >> 3 & 7) | (x->rex & 4 ? 8 : 0)); return true;
        case 'U': case 'W':
            read_mode(x);
            if (x->mode >> 6 == 3) say("xmm%u", (x->mode & 7) | (x->rex & 1 ? 8 : 0));
            else if (name[0] == 'U') return false;
            else say("%s%s", size == 'x' ? "" : size_name(x, size), memory_of(x, bytes_ahead(x, name)));
            return true;
        case 'S': read_mode(x); if (!SEGMENTS[x->mode >> 3 & 7]) return false; say("%s", SEGMENTS[x->mode >> 3 & 7]); return true;
        case 'Z': say_register(x, (opcode & 7u) | (x->rex & 1 ? 8 : 0), size); return true;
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
            else if (size == 'q') say("0x%llx", (unsigned long long)take_quad(x));
            else if (size == 'v' && x->rex & 8) say_signed(x, (int32_t)take(x, 4));
            else say("0x%x", take(x, size == 'b' ? 1 : size == 'w' || !x->wide ? 2 : 4));
            return true;
        case 'J': {
            int32_t distance = size == 'b' ? (int8_t)take(x, 1) : x->wide || x->quad ? (int32_t)take(x, 4) : (int16_t)take(x, 2);
            out->target = (int64_t)jump_target(x, distance);
            say("0x%llx", (unsigned long long)out->target);
            return true;
        }
        case 'O': {
            if (x->quad) {
                int64_t place = x->wide_address ? take_quad(x) : take(x, 4);
                say("[%s%s0x%llx]", x->segment >= 0 ? SEGMENTS[x->segment] : "", x->segment >= 0 ? ":" : "", (unsigned long long)place);
                out->flow = FLOW_DATA; out->target = place;
                return true;
            }
            uint32_t address = take(x, x->wide_address ? 4 : 2);
            say("[%s%s0x%x]", x->segment >= 0 ? SEGMENTS[x->segment] : "", x->segment >= 0 ? ":" : "", address);
            out->flow = FLOW_DATA; out->target = address;
            return true;
        }
        default: say("%.*s", (int)strcspn(name, ","), name); return true;
    }
}

/* Writes an instruction by a short form from the tables above, like "mov r/m". Most follow such a form, so each needs only a few letters. */
static bool say_form(X86 *x, const char *form, uint8_t opcode) {
    Instruction *out = x->out;
    size_t name = strcspn(form, " ");
    const char *slash = memchr(form, '/', name), *bar = memchr(form, '|', name);
    if (bar) { if (x->rex & 8) say("%.*s", (int)(name - (size_t)(bar + 1 - form)), bar + 1); else say("%.*s", (int)(bar - form), form); }
    else if (slash && x->quad && x->rex & 8) {   /* insd, stosd and the like: the same with a q */
        size_t length = name - (size_t)(slash + 1 - form);
        if (slash[length] != 'd') return false;
        say("%.*sq", (int)length - 1, slash + 1);
    } else if (slash) { if (x->wide) say("%.*s", (int)(name - (size_t)(slash + 1 - form)), slash + 1); else say("%.*s", (int)(slash - form), form); }
    else say("%.*s", (int)name, form);
    const char *operands = form + name;
    /* no register among them: then the memory has to say its size */
    bool shown = false;
    for (const char *c = operands; *c; c++) if (*c == 'G' || *c == 'S' || *c == 'Z' || *c == 'V' || strncmp(c, "Av", 2) == 0 || strncmp(c, " al", 3) == 0 || strncmp(c, ",al", 3) == 0) shown = true;
    for (bool first = true; *operands; first = false) {
        operands++;
        say(first ? " " : ", ");
        if (!say_operand(x, operands, opcode, !shown)) return false;
        operands += strcspn(operands, ",");
    }
    return true;
}

/* The old way of x86 to work with decimals (x87), on a stack of 8 registers. */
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
    /* With something in memory */
    if (x->mode >> 6 != 3) {
        memory_of(x, 0);
        if (group == 0 || group == 4) { say("%s %s%s", SUMS[what], group ? "qword " : "dword ", x->memory); return true; }
        return MEMORY[group][what] && say_form(x, MEMORY[group][what], opcode);
    }
    /* With two registers of that stack */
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
        if (opcode == 0xba) { if (!BITS[what]) return false; say("%s ", BITS[what]); if (!say_operand(x, "Ev,Ib", opcode, true)) return false; say(", "); return say_operand(x, "Ib", opcode, false); }
        if (opcode == 0xc7) {
            if (x->mode >> 6 == 3) { if (!x->quad || what < 6) return false; say("%s ", what == 6 ? "rdrand" : "rdseed"); return say_operand(x, "Ev", opcode, false); }
            if (what != 1) return false;
            say("cmpxchg%s %s", x->rex & 8 ? "16b" : "8b", memory_of(x, 0));
            return true;
        }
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
        if (what == 3 || what == 5) say("%s", memory_of(x, 0)); else if (!say_operand(x, x->quad ? "En" : "Ev", opcode, true)) return false;
        if (what < 6) { out->flow = what < 4 ? FLOW_CALL : FLOW_JUMP; out->target = NO_TARGET; }
        return true;
    }
    if (!name) return false;
    say("%s ", name);
    char first[12];
    snprintf(first, sizeof(first), "E%c,%s", byte ? 'b' : opcode == 0x8f && x->quad ? 'n' : 'v', rest);   /* what comes after it too: an address can depend on it */
    if (!say_operand(x, first, opcode, true)) return false;
    if (*rest) { say(", "); return say_operand(x, rest, opcode, false); }
    return true;
}

/* Which of the instructions after 0f have a byte that says their operands: here all that need it before their name is known */
static void read_mode_of_quad(X86 *x, uint8_t opcode) {
    bool sse = opcode >= 0x10 && opcode < 0x18;
    if (sse || opcode == 0x01 || opcode == 0x0d || opcode == 0x18 || opcode == 0x1e || opcode == 0x1f || opcode == 0xae || (opcode >= 0x71 && opcode <= 0x73)) read_mode(x);
}

/* Instructions that start with 0f. That's where everything went that came after the first 8086. */
static bool say_two_bytes(X86 *x) {
    Instruction *out = x->out;
    uint8_t opcode = (uint8_t)take(x, 1);
    if (x->quad) {
        read_mode_of_quad(x, opcode);
        int which = x->first == 0x66 ? 1 : x->first == 0xf3 ? 2 : x->first == 0xf2 ? 3 : 0;
        const char *sse = SSE[opcode][which];
        bool registers = x->has_mode && x->mode >> 6 == 3;
        x->is_sse = true;
        if (sse && which == 0 && registers && (opcode == 0x12 || opcode == 0x16)) sse = opcode == 0x12 ? "movhlps V,U" : "movlhps V,U";
        if (sse) return say_form(x, sse, opcode);
        if (opcode >= 0x71 && opcode <= 0x73 && which == 1 && registers) {   /* by a fixed number of bits */
            static const char *const SHIFTS[3][8] = { { NULL, NULL, "psrlw", NULL, "psraw", NULL, "psllw", NULL }, { NULL, NULL, "psrld", NULL, "psrad", NULL, "pslld", NULL }, { NULL, NULL, "psrlq", "psrldq", NULL, NULL, "psllq", "pslldq" } };
            const char *name = SHIFTS[opcode - 0x71][x->mode >> 3 & 7];
            if (!name) return false;
            say("%s ", name);
            if (!say_operand(x, "U", opcode, false)) return false;
            say(", ");
            return say_operand(x, "Ib", opcode, false);
        }
        if (which == 2 && opcode == 0x1e && x->has_mode && (x->mode == 0xfa || x->mode == 0xfb)) { say("endbr%s", x->mode == 0xfa ? "64" : "32"); return true; }
        if (which == 2 && (opcode == 0xb8 || opcode == 0xbc || opcode == 0xbd)) return say_form(x, opcode == 0xb8 ? "popcnt Gv,Ev" : opcode == 0xbc ? "tzcnt Gv,Ev" : "lzcnt Gv,Ev", opcode);
        x->is_sse = false;
        if (opcode == 0x05) { say("syscall"); return true; }
        if (opcode == 0x07) { say("sysret"); out->flow = FLOW_RETURN; return true; }
        if (opcode == 0x1f) return say_form(x, "nop Ev", opcode);
        if (opcode == 0x18 && !registers) {
            static const char *const HINTS[4] = { "prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2" };
            unsigned what = x->mode >> 3 & 7;
            if (what > 3) return say_form(x, "nop Ev", opcode);
            say("%s %s", HINTS[what], memory_of(x, 0));
            return true;
        }
        if (opcode == 0x0d && !registers) { say("%s %s", (x->mode >> 3 & 7) == 1 ? "prefetchw" : "prefetch", memory_of(x, 0)); return true; }
        if (opcode == 0x01 && registers) {
            const char *name = x->mode == 0xd0 ? "xgetbv" : x->mode == 0xf9 ? "rdtscp" : x->mode == 0xf8 ? "swapgs" : NULL;
            if (name) { say("%s", name); return true; }
        }
        if (opcode == 0xae) {
            static const char *const STATES[8] = { "fxsave", "fxrstor", "ldmxcsr", "stmxcsr", "xsave", "xrstor", "xsaveopt", "clflush" };
            unsigned what = x->mode >> 3 & 7;
            if (!registers) { say("%s%s %s", STATES[what], x->rex & 8 && what != 2 && what != 3 && what != 7 ? "64" : "", memory_of(x, 0)); return true; }
            if (which == 0 && what >= 5) { say("%s", what == 5 ? "lfence" : what == 6 ? "mfence" : "sfence"); return true; }
            return false;
        }
        if (opcode == 0xa0 || opcode == 0xa1 || opcode == 0xa8 || opcode == 0xa9) { say("%s %s", opcode & 1 ? "pop" : "push", opcode < 0xa8 ? "fs" : "gs"); return true; }
        if (opcode == 0xb2 || opcode == 0xb4 || opcode == 0xb5) return say_form(x, opcode == 0xb2 ? "lss Gv,M" : opcode == 0xb4 ? "lfs Gv,M" : "lgs Gv,M", opcode);
    }
    if (opcode <= 1 || opcode == 0xba || opcode == 0xc7) return say_group(x, opcode, true);
    if (opcode >= 0x20 && opcode <= 0x23) {
        read_mode(x);
        x->memory[0] = '\0';
        char other[8];
        snprintf(other, sizeof(other), "%s%u", opcode & 1 ? "dr" : "cr", (x->mode >> 3 & 7u) | (x->rex & 4 ? 8 : 0));
        const char *one = register_name(x, (x->mode & 7u) | (x->rex & 1 ? 8 : 0), x->quad ? 8 : 4);
        if (x->mode >> 6 != 3) return false;
        if (opcode & 2) say("mov %s, %s", other, one); else say("mov %s, %s", one, other);
        return true;
    }
    char form[24];
    const char *condition = CONDITIONS[opcode & 15];
    if (opcode >> 4 == 4) snprintf(form, sizeof(form), "cmov%s Gv,Ev", condition);
    else if (opcode >> 4 == 8) { snprintf(form, sizeof(form), "j%s Jv", condition); out->flow = FLOW_BRANCH; }
    else if (opcode >> 4 == 9) snprintf(form, sizeof(form), "set%s Eb", condition);
    else if (opcode >= 0xc8 && opcode <= 0xcf) { say("bswap "); say_register(x, (opcode & 7u) | (x->rex & 1 ? 8 : 0), 'y'); return x->wide || x->rex & 8; }
    else if (TWO_BYTES[opcode]) snprintf(form, sizeof(form), "%s", TWO_BYTES[opcode]);
    else return false;
    if (opcode == 0x0b) out->flow = FLOW_STOP;
    return say_form(x, form, opcode);
}

/* What 64-bit code does another way than 32-bit code. NULL: it's the same; "": there's no such instruction. */
static const char *quad_form(const X86 *x, uint8_t opcode) {
    switch (opcode) {
        case 0x06: case 0x07: case 0x0e: case 0x16: case 0x17: case 0x1e: case 0x1f: case 0x27: case 0x2f: case 0x37: case 0x3f: case 0x60: case 0x61: case 0x62:
        case 0x82: case 0x9a: case 0xc4: case 0xc5: case 0xce: case 0xd4: case 0xd5: case 0xd6: case 0xea: return "";
        case 0x63: return x->rex & 8 ? "movsxd Gv,Ed!" : "movsxd Gv,Ed";
        case 0x68: return "push Iv";
        case 0x90: return x->rex & 1 ? "xchg Av,Zv" : NULL;
        case 0x98: return x->rex & 8 ? "cdqe" : NULL;
        case 0x99: return x->rex & 8 ? "cqo" : NULL;
        case 0x9c: return x->wide ? "pushfq" : "pushf";
        case 0x9d: return x->wide ? "popfq" : "popf";
        case 0xc9: return "leave";
        case 0xe3: return x->wide_address ? "jrcxz Jb" : "jecxz Jb";
        default: break;
    }
    if (opcode >= 0x50 && opcode < 0x60) return opcode < 0x58 ? "push Zn" : "pop Zn";
    if (opcode >= 0xb8 && opcode <= 0xbf && x->rex & 8) return "mov Zv,Iq";
    return NULL;
}

/* One instruction. It can have some prefix bytes, then one to three that say what it does, then what it works with, then numbers. "wide" and
 * "quad" say which of the three kinds of code it is. */
static size_t decode_x86(Instruction *out, bool wide, bool quad) {
    X86 x = { .out = out, .quad = quad, .wide = wide, .wide_address = wide, .wide_code = wide, .segment = -1 };
    static const char *const SUMS[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    const char *repeat = "";
    bool lock = false;
    uint8_t opcode;
    const char *other;
    for (;;) {   /* the prefixes */
        opcode = (uint8_t)take(&x, 1);
        if (x.too_short || x.at > 14) return 0;
        if (opcode == 0x66 || opcode == 0xf2 || opcode == 0xf3) if (x.first == 0 || opcode != 0x66) x.first = opcode;
        if (opcode == 0x66) x.wide = !wide;
        else if (opcode == 0x67) x.wide_address = !wide;
        else if (opcode == 0xf0) lock = true;
        else if (opcode == 0xf2) repeat = "repne ";
        else if (opcode == 0xf3) repeat = "rep ";
        else if ((opcode & 0xe7) == 0x26) x.segment = opcode >> 3 & 3;
        else if (opcode == 0x64 || opcode == 0x65) x.segment = opcode - 0x60;
        else break;
    }
    if (quad && opcode >> 4 == 4) {
        x.rex = opcode;
        opcode = (uint8_t)take(&x, 1);
        if (opcode >> 4 == 4 || x.too_short) return 0;   /* two of them: only the last would count, and no program has that */
    }
    bool text_step = (opcode >= 0x6c && opcode <= 0x6f) || (opcode >= 0xa4 && opcode <= 0xa7) || (opcode >= 0xaa && opcode <= 0xaf) || opcode == 0xd7;
    if (lock) say("lock ");
    if (*repeat) say("%s", *repeat == 'r' && repeat[3] == ' ' && ((opcode & 0xfe) == 0xa6 || (opcode & 0xfe) == 0xae) ? "repe " : repeat);
    if (text_step && x.segment >= 0) say("%s ", SEGMENTS[x.segment]);
    if (quad && opcode == 0x90 && x.first == 0xf3 && !(x.rex & 1)) { out->text_length = 0; say("pause"); return x.at; }
    size_t start = out->text_length;
    bool ok;
    char form[24];
    if (quad && (other = quad_form(&x, opcode))) ok = *other && say_form(&x, other, opcode);
    else if (opcode < 0x40 && (opcode & 7) < 6) {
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
    if (x.is_sse && *repeat && !lock) {   /* the prefix was a part of its name */
        size_t length = strlen(repeat);
        memmove(out->text, out->text + length, out->text_length - length + 1);
        out->text_length -= length;
    }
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

size_t decode_x86_16(Instruction *out) { return decode_x86(out, false, false); }
size_t decode_x86_32(Instruction *out) { return decode_x86(out, true, false); }
size_t decode_x86_64(Instruction *out) { return decode_x86(out, true, true); }
