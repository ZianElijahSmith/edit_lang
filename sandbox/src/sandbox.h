/* edit_sandbox: load edit code (or raw x86-64 or ARM64 machine code) and find out what it does
 * before you trust it. A separate program that ships with edit_lang, the way pip
 * ships with Python.
 *
 *   check  reads the code without running it (edit's own parser) and lists every call
 *          that reaches outside: files, devices, system calls, network, raw memory
 *          stores, code patching.
 *   run    runs it in a child process the kernel locks down (namespaces, Landlock for files
 *          and the network, seccomp for system calls, resource limits, a time limit), and
 *          reports what it tried to do; --ask asks you before anything reaches outside.
 *   bytes  the same for raw machine code: bytes cut from a firmware image or a binary.
 *
 * This file, sandbox.h, is used by check.c, main.c, run.c and system_call_names.c. */
#ifndef EDIT_SANDBOX_H
#define EDIT_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The name this program was started by: "melbox" (edit_lang's other name for the sandbox, after
 * Mel Kaye) or "edit_sandbox". Every message uses it. */
/* const is about the text. The pointer itself changes once, when main finds out the name. */
extern const char *program_name;
/* Like perror, with the program's name in front. */
void system_error(const char *what);

#define SANDBOX_MAX_PATHS 32

/* The machine it runs on: bytes mode runs machine code for this one. */
#if defined(__x86_64__)
#define SANDBOX_MACHINE         "x86-64"
#define SANDBOX_RESULT_REGISTER "rax"
#elif defined(__aarch64__)
#define SANDBOX_MACHINE         "ARM64"
#define SANDBOX_RESULT_REGISTER "x0"
#else
#error "edit_sandbox runs on x86-64 and ARM64 Linux"
#endif

/* What you allowed. The paths are fixed arrays with a count, so there's nothing to free: the texts are the arguments of the command line,
 * or belong to main.c, and stay until the end. The limits are int, because main.c only lets small numbers through (at most a day in
 * seconds, and 1 TB in MB). */
typedef struct {
    const char *read_paths[SANDBOX_MAX_PATHS];   /* --read PATH: may read (and run) */
    size_t      read_count;
    const char *write_paths[SANDBOX_MAX_PATHS];  /* --write PATH: may read, write, create */
    size_t      write_count;
    bool        network;        /* --network: TCP and other sockets allowed */
    bool        trace_all;      /* --trace-all: report every system call */
    bool        keep_scratch;   /* --keep: don't delete the scratch folder */
    bool        ask;            /* --ask: ask before anything that reaches outside its scratch folder */
    int         time_limit;     /* --time SECONDS (wall clock; CPU time is limited too) */
    int         memory_limit;   /* --memory MEGABYTES (address space) */
    int         disk_limit;     /* --disk MEGABYTES (what its scratch folder may use) */
} SandboxPolicy;

/* system_call_names.c */
/* long, because that's the type of a system call's number in C: syscall() takes one. It has a sign, so -1 can say that there's no such
 * call. */
const char *system_call_name(long number);
long        system_call_number(const char *name);
long        system_call_count(void);   /* numbers at or past this are newer than the table: refused (ENOSYS) */

/* check.c: 0 = nothing reaches outside, 1 = something does, 2 = can't read or parse */
int check_file(const char *path);

/* run.c: 0 = stayed inside and finished, 1 = tried to reach outside,
 * 2 = crashed / failed / ran out of time, 3 = couldn't set up the sandbox */
/* char **arguments isn't const, because execve wants its list that way. They're only passed on: a part of main's argv, with the count
 * because these functions put their own two in front.
 *
 * long offset, length: places in a file are off_t in Linux, which is a long on the two machines that this runs on. A length of 0 means up
 * to the end of the file. */
int run_edit_file(const SandboxPolicy *policy, const char *edit_lang_path, const char *code_path, char **arguments, int argument_count);
int run_machine_code(const SandboxPolicy *policy, const char *code_path, long offset, long length);

#endif
