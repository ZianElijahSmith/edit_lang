/* ARM64 (AArch64) instruction encoders for edit's ARM64 backend (arm64.c).
 * Every ARM64 instruction is one 32-bit word, stored little-endian.
 * Registers are numbers 0..30; 31 means the stack pointer (sp) or the zero register
 * (xzr), depending on the instruction.
 *
 * This file, arm64.h, is used by arm64.c and image.c. */
#ifndef EDIT_ARM64_H
#define EDIT_ARM64_H

#include "edit.h"

#include <stdint.h>

enum {
    ARM64_X0 = 0, ARM64_X1 = 1, ARM64_X2 = 2, ARM64_X3 = 3, ARM64_X4 = 4, ARM64_X5 = 5,
    ARM64_X8 = 8,     /* Linux system call number */
    ARM64_X9 = 9,     /* scratch */
    ARM64_X16 = 16,   /* call target (IP0) */
    ARM64_X17 = 17,   /* address scratch (IP1) */
    ARM64_FP = 29,    /* frame pointer (x29) */
    ARM64_LR = 30,    /* link register (x30): the return address */
    ARM64_SP = 31,    /* stack pointer, in add/sub immediate and load/store addresses */
    ARM64_ZERO = 31   /* the zero register (xzr), in data instructions */
};

/* Condition codes, for b.cond and cset. */
enum {
    ARM64_EQ = 0, ARM64_NE = 1, ARM64_MI = 4, ARM64_LS = 9, ARM64_GE = 10, ARM64_LT = 11, ARM64_GT = 12, ARM64_LE = 13
};

/* A register number, moved to its place in the instruction. 5 bits are enough for 0 to 31, and & 31u keeps only those. It's an int until
 * here, and becomes a uint32_t before the shift, like everything that's put together to an instruction: in a number with a sign the
 * highest bit is the sign, and C doesn't say what happens when something is shifted into it. */
#define ARM64_RD(r)  ((uint32_t)(r) & 31u)
#define ARM64_RN(r)  (((uint32_t)(r) & 31u) << 5)
#define ARM64_RM(r)  (((uint32_t)(r) & 31u) << 16)

/* The types of all the functions below:
 *
 *   uint32_t (the answer)   one finished instruction. It isn't written anywhere yet: put_u32 in arm64.c does that
 *   int d, n, m, t          numbers of registers. int, because they come from the enum above, and C gives those names the type int
 *   uint32_t value          a number inside the instruction. It has no room for a sign: that's why there's an add and a sub
 *   int32_t offset          how many bytes to jump, or where to load from. With a sign, because loops jump back
 *
 * (uint32_t)(offset / 4) & 0x7ffffu: the order matters. The division needs the sign, so that -8 becomes -2. After that only the lowest
 * 19 bits of it go into the instruction, and the processor makes a negative number of them again. 19 bits, counted in instructions of
 * 4 bytes, reach 1 MB forward and back. The 0x3ffffffu of a plain b has 26 bits, for 128 MB.
 *
 * static inline: they're so small that they stand here in full, and each .c file that includes this gets its own copy. With only
 * "static" the compiler would complain about every one that a file doesn't use. */
/* ldr xT, <literal at this instruction + offset> (offset: a multiple of 4, within 1 MB) */
static inline uint32_t arm64_ldr_literal(int t, int32_t offset) { return 0x58000000u | (((uint32_t)(offset / 4) & 0x7ffffu) << 5) | ARM64_RD(t); }

/* Loads and stores at [xN] with no offset; size in bytes: 1, 2, 4 or 8.
 * The 1-, 2- and 4-byte loads fill the rest of the register with zeros. */
static inline uint32_t arm64_load(int size, int t, int n) {
    uint32_t base = size == 1 ? 0x39400000u : size == 2 ? 0x79400000u : size == 4 ? 0xb9400000u : 0xf9400000u;
    return base | ARM64_RN(n) | ARM64_RD(t);
}
static inline uint32_t arm64_store(int size, int t, int n) {
    uint32_t base = size == 1 ? 0x39000000u : size == 2 ? 0x79000000u : size == 4 ? 0xb9000000u : 0xf9000000u;
    return base | ARM64_RN(n) | ARM64_RD(t);
}
/* ldur / stur xT, [xN, #offset], offset -256..255 */
static inline uint32_t arm64_ldur(int t, int n, int offset) { return 0xf8400000u | (((uint32_t)offset & 0x1ffu) << 12) | ARM64_RN(n) | ARM64_RD(t); }
static inline uint32_t arm64_stur(int t, int n, int offset) { return 0xf8000000u | (((uint32_t)offset & 0x1ffu) << 12) | ARM64_RN(n) | ARM64_RD(t); }

/* add / sub xD, xN, #value (value 0..4095), optionally shifted left by 12 */
static inline uint32_t arm64_add_immediate(int d, int n, uint32_t value, bool shift12) { return 0x91000000u | ((uint32_t)shift12 << 22) | ((value & 0xfffu) << 10) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_sub_immediate(int d, int n, uint32_t value, bool shift12) { return 0xd1000000u | ((uint32_t)shift12 << 22) | ((value & 0xfffu) << 10) | ARM64_RN(n) | ARM64_RD(d); }

/* Three-register data instructions: xD = xN op xM */
static inline uint32_t arm64_add(int d, int n, int m)  { return 0x8b000000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_sub(int d, int n, int m)  { return 0xcb000000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_mul(int d, int n, int m)  { return 0x9b007c00u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_sdiv(int d, int n, int m) { return 0x9ac00c00u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
/* msub xD, xN, xM, xA: xD = xA - xN * xM */
static inline uint32_t arm64_msub(int d, int n, int m, int a) { return 0x9b008000u | ARM64_RM(m) | ((uint32_t)(a & 31) << 10) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_and(int d, int n, int m)  { return 0x8a000000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_orr(int d, int n, int m)  { return 0xaa000000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_eor(int d, int n, int m)  { return 0xca000000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_lsl(int d, int n, int m)  { return 0x9ac02000u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_lsr(int d, int n, int m)  { return 0x9ac02400u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_asr(int d, int n, int m)  { return 0x9ac02800u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_neg(int d, int m)         { return 0xcb0003e0u | ARM64_RM(m) | ARM64_RD(d); }
/* mov xD, xM (orr xD, xzr, xM); mov xD, sp / mov sp, xN use add #0 instead */
static inline uint32_t arm64_mov(int d, int m)         { return 0xaa0003e0u | ARM64_RM(m) | ARM64_RD(d); }
/* movz xD, #value (value 0..65535) */
static inline uint32_t arm64_movz(int d, uint32_t value) { return 0xd2800000u | ((value & 0xffffu) << 5) | ARM64_RD(d); }

/* cmp xN, xM; cmp xN, #value; cmn xN, #value (compares with -value) */
static inline uint32_t arm64_cmp(int n, int m)               { return 0xeb00001fu | ARM64_RM(m) | ARM64_RN(n); }
static inline uint32_t arm64_cmp_immediate(int n, uint32_t value) { return 0xf100001fu | ((value & 0xfffu) << 10) | ARM64_RN(n); }
static inline uint32_t arm64_cmn_immediate(int n, uint32_t value) { return 0xb100001fu | ((value & 0xfffu) << 10) | ARM64_RN(n); }
/* cset xD, condition (csinc xD, xzr, xzr, the opposite condition) */
static inline uint32_t arm64_cset(int d, int condition)      { return 0x9a9f07e0u | ((uint32_t)(condition ^ 1) << 12) | ARM64_RD(d); }

/* Decimals. fmov dD, xN and fmov xD, dN copy the 64 bits between the two kinds of registers. */
static inline uint32_t arm64_fmov_from_x(int d, int n)   { return 0x9e670000u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fmov_to_x(int d, int n)     { return 0x9e660000u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fadd(int d, int n, int m)   { return 0x1e602800u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fsub(int d, int n, int m)   { return 0x1e603800u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fmul(int d, int n, int m)   { return 0x1e600800u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fdiv(int d, int n, int m)   { return 0x1e601800u | ARM64_RM(m) | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_fcmp(int n, int m)          { return 0x1e602000u | ARM64_RM(m) | ARM64_RN(n); }
static inline uint32_t arm64_fcvt_to_32(int d, int n)    { return 0x1e624000u | ARM64_RN(n) | ARM64_RD(d); }   /* fcvt sD, dN */
static inline uint32_t arm64_fcvt_to_64(int d, int n)    { return 0x1e22c000u | ARM64_RN(n) | ARM64_RD(d); }   /* fcvt dD, sN */
/* eor xD, xN, #0x8000000000000000: the highest bit, a decimal's sign */
static inline uint32_t arm64_flip_sign(int d, int n)     { return 0xd2410000u | ARM64_RN(n) | ARM64_RD(d); }
/* A small number in the low bits of a register, made into a whole word */
static inline uint32_t arm64_sxtb(int d, int n)          { return 0x93401c00u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_sxth(int d, int n)          { return 0x93403c00u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_sxtw(int d, int n)          { return 0x93407c00u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_uxtb(int d, int n)          { return 0x53001c00u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_uxtw(int d, int n)          { return 0x2a0003e0u | ARM64_RM(n) | ARM64_RD(d); }   /* mov wD, wN */

/* Byte order: rev xD, xN (all 8 bytes); rev wD, wN (low 4, clears the top half);
 * rev16 wD, wN then uxth wD, wD (low 2 bytes only) */
static inline uint32_t arm64_rev(int d, int n)    { return 0xdac00c00u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_rev32(int d, int n)  { return 0x5ac00800u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_rev16(int d, int n)  { return 0x5ac00400u | ARM64_RN(n) | ARM64_RD(d); }
static inline uint32_t arm64_uxth(int d, int n)   { return 0x53003c00u | ARM64_RN(n) | ARM64_RD(d); }

/* Branches. Offsets are in bytes from the branch itself, multiples of 4. */
static inline uint32_t arm64_b(int32_t offset)              { return 0x14000000u | ((uint32_t)(offset / 4) & 0x3ffffffu); }
static inline uint32_t arm64_cbz(int t, int32_t offset)     { return 0xb4000000u | (((uint32_t)(offset / 4) & 0x7ffffu) << 5) | ARM64_RD(t); }
static inline uint32_t arm64_cbnz(int t, int32_t offset)    { return 0xb5000000u | (((uint32_t)(offset / 4) & 0x7ffffu) << 5) | ARM64_RD(t); }
static inline uint32_t arm64_b_condition(int condition, int32_t offset) { return 0x54000000u | (((uint32_t)(offset / 4) & 0x7ffffu) << 5) | (uint32_t)condition; }
static inline uint32_t arm64_blr(int n) { return 0xd63f0000u | ARM64_RN(n); }
static inline uint32_t arm64_br(int n)  { return 0xd61f0000u | ARM64_RN(n); }

#define ARM64_RET          0xd65f03c0u   /* ret */
#define ARM64_NOP          0xd503201fu   /* nop */
#define ARM64_SVC          0xd4000001u   /* svc #0: a system call */
#define ARM64_PUSH_FRAME   0xa9bf7bfdu   /* stp x29, x30, [sp, #-16]! */
#define ARM64_POP_FRAME    0xa8c17bfdu   /* ldp x29, x30, [sp], #16 */
#define ARM64_SET_FRAME    0x910003fdu   /* mov x29, sp */
#define ARM64_DROP_FRAME   0x910003bfu   /* mov sp, x29 */
#define ARM64_BLR_X16      0xd63f0200u   /* blr x16: how edit calls (crash reports look for it) */
static inline uint32_t arm64_brk(uint32_t value) { return 0xd4200000u | ((value & 0xffffu) << 5); }

/* Linux system call numbers on ARM64 (they differ from x86-64's). */
enum { ARM64_SYSTEM_CALL_TGKILL = 131, ARM64_SYSTEM_CALL_GETPID = 172, ARM64_SYSTEM_CALL_GETTID = 178 };

/* Two C functions that only ARM64 machine code calls. They're not static because image.c has to know them by name.
 *
 *   int64_t value             the new value of the @name. It's the first parameter because it's in x0 already, and it's also the answer,
 *                             so that it's still in x0 afterwards: "@name = 5" has a value, like everything in edit
 *   int64_t **table_address   where the address of the table is (the field "table" of an AttrEntry), and not the table itself. The table
 *                             moves when it grows, but the machine code keeps the address that was once written into it
 *   uint8_t *executable       the instruction to replace, at the address where it runs. Nothing can be written there: the function looks
 *                             up where the same byte can be written
 *   uint32_t word             the new instruction */
int64_t arm64_set_attribute(int64_t value, int64_t **table_address, Runtime *rt);
void    arm64_patch_word(Runtime *rt, uint8_t *executable, uint32_t word);

#endif
