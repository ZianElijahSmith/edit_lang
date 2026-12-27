/* Reading the machine code of other processors: disassemble.c has the 8-bit ones and the functions of the language,
 * disassemble_x86.c the 8086, 80386 and x86-64, disassemble_arm.c 32-bit ARM and Thumb,
 * disassemble_arm64.c 64-bit ARM.
 *
 * This file, disassemble.h, is used by disassemble.c, disassemble_8bit.c, disassemble_arm.c, disassemble_arm64.c,
 * disassemble_x86.c, elf.c and own_code.c. */
#ifndef EDIT_DISASSEMBLE_H
#define EDIT_DISASSEMBLE_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What an instruction does to the order in which code runs */
typedef enum {
    FLOW_NEXT,      /* nothing: the next one is next */
    FLOW_JUMP,      /* goes somewhere else, always */
    FLOW_BRANCH,    /* goes somewhere else, or to the next one */
    FLOW_CALL,      /* somewhere else, and comes back */
    FLOW_RETURN,    /* back to who called */
    FLOW_DATA,      /* goes on, and reads or writes at an address that's known: "target" */
    FLOW_STOP,      /* the processor waits or gives up here */
    FLOW_UNKNOWN    /* these bytes aren't an instruction */
} Flow;

#define NO_TARGET (-1)   /* it goes nowhere else, or only the running machine knows where */

/* An address in here is a number and not a pointer: it's one in the machine that the code was made for, and in our memory something else is
 * there, or nothing. target has a sign, unlike address, only for NO_TARGET. All the other negative numbers are addresses too: the upper half of
 * the 64 bits, where the code of a Linux kernel is. So the test is "!= NO_TARGET", and not ">= 0". No instruction can be at -1 itself.
 *
 * if_then has 8 bits, as in the processor: the upper 4 are the condition of the next instruction, and the lower ones say how many more
 * follow, and which of them have the opposite one. 0: there's no "it". */
typedef struct {
    const uint8_t *bytes;   /* in: the instruction, how many bytes there are from here on, and the address it has in its own machine */
    size_t         left;
    uint64_t       address;
    char           text[192];   /* the longest is a vldm of 32 registers */
    size_t         text_length;
    Flow           flow;
    int64_t        target;  /* where it goes, or the address it reads; or NO_TARGET */
    uint64_t       pc;      /* ARM: what the register pc is while this instruction runs */
    uint8_t        if_then; /* Thumb, in and out: what an "it" before this instruction says about it and the next ones */
    int            data_size;   /* FLOW_DATA from the code itself (a constant after a function): its bytes, or 0 */
} Instruction;

void instruction_say(Instruction *out, const char *format, ...) __attribute__((format(printf, 2, 3)));

/* Each fills in text, flow and target, and gives the length in bytes; 0 if this isn't an instruction.
 * All of them have the same type, so that disassemble.c can put their addresses in one table. */
size_t decode_6502(Instruction *out);
size_t decode_z80(Instruction *out);
size_t decode_gameboy(Instruction *out);
size_t decode_avr(Instruction *out);
size_t decode_x86_16(Instruction *out);
size_t decode_x86_32(Instruction *out);
size_t decode_x86_64(Instruction *out);
size_t decode_arm(Instruction *out);
size_t decode_thumb(Instruction *out);
size_t decode_arm64(Instruction *out);
/* pages: an array of 32 that the caller keeps from one instruction to the next */
uint64_t arm64_second_step(uint64_t *pages, const Instruction *now);

/* For :elf: shows this code, and what "note" says about the address an instruction goes to or uses (nothing if it leaves
 * the note empty). False: edit doesn't know the processor.
 *
 * NoteMaker is the type of an address of a function: whoever calls brings its own. context goes through to it untouched. It's a void *,
 * because only the two ends know what it is. note and size are room for the text, as with an error. */
typedef void (*NoteMaker)(void *context, const Instruction *now, uint64_t address, char *note, size_t size);
bool disassemble_with_notes(const char *processor, const uint8_t *bytes, size_t length, uint64_t address, NoteMaker make_note, void *context);

#endif
