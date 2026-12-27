/* START HERE. This file declares nearly everything that the parts of edit_lang share, so it's the best map of the program.
 * Read this comment, then the structs Expr, FnDef, CodeCell and Runtime below. After that, every other file makes sense.
 *
 * What happens to a line of code, for example  print(1 + 2)
 *
 *   text  --tokenizer-->  tokens  --parser-->  tree  --code generator-->  machine code  -->  the processor runs it
 *         syntax_elixir.c         syntax_elixir.c    codegen.c or arm64.c                    runtime.c starts it
 *
 *   print is a "builtin", a C function (rt_builtin_print in runtime.c). The machine code calls it like C code would.
 *
 * The files:
 *
 *   main.c                    the command line
 *   syntax_elixir.c           reads the language, and prints it again
 *   ast.c                     the tree: copying, freeing, looking for names in it
 *   codegen.c, arm64.c        machine code for x86-64, and for ARM64
 *   backend.c                 which of those two is used: the one for this computer, or for --target the other one
 *   runtime.c                 the engine: memory, errors, functions and their versions, and the builtins that need those
 *   builtins.c                the table of all builtins: name, how many values, which C function
 *   library.c, decimals.c     builtins for lists, maps, texts, time, numbers
 *   functions.c               func values, and functions of C libraries
 *   packages.c                import: where a package is
 *   build.c, image.c,         --build, which makes a program that runs by itself: finds its files; keeps their machine code, and
 *     executable.c              puts it in memory again when the program starts; writes the file that Linux can run
 *   json.c, web.c             JSON; https
 *   forensics.c, hashes.c,    looking for traces: hashes, kinds of files, deleted files, memory of programs
 *     file_types.c
 *   elf.c, disassemble*.c     programs and machine code, also of other processors
 *   trace.c, own_code.c       watching calls; the machine code of edit's own C functions
 *   processes.c, hardware.c,  what runs on this computer, and what it's made of
 *     locations.c
 *   prompt.c, line_editor.c,  the prompt: commands, typing, Tab, earlier inputs, colors, tables
 *     complete.c, history.c,
 *     colors.c, table.c
 *   help.c, help_details.c    :help, and the hints in error messages
 *   ../sandbox/src            melbox, which checks and runs code that you don't trust
 *
 * Words you'll meet everywhere:
 *
 *   word         64 bits. Every value is one: a number, the bits of a decimal, or an address
 *   cell         a function with everything that belongs to it, also its old versions (CodeCell)
 *   trampoline   16 bytes that jump to a function's newest code. All calls go there, so changing the jump changes the function
 *   arena        memory for machine code. It only grows
 *   hand out     to give memory to the program, and remember what's in it (rt_hand_out)
 *   intern       to keep one copy of a text, so that equal texts have equal addresses (rt_intern_string)
 *   template     the new body of an "alter", waiting to be compiled when the program gets there
 *
 * Common changes:
 *
 *   A new builtin      EXTENDING.txt, section 6, step by step
 *   A new word, or a   syntax_elixir.c (tokenizer, parser and printer), ExprKind below, the switches in ast.c, codegen.c AND
 *     new kind of node   arm64.c, pass_expr in image.c, colors.c, help.c and help_details.c, LANGUAGE.txt. The tests name most
 *                        of what's missing
 *   A C function that  HELPERS in image.c, or --build stops with an error that names it. Its address goes into the code with
 *     machine code calls x64_mov_reg_address (codegen.c) and load_address (arm64.c), never as a plain number
 *   Always             a test in tests/run_tests.sh, "make test", and "make test-memory" if C code changed
 *
 * The code keeps to a few habits: words of up to 6 letters are written out (length, not len), messages say what to do instead,
 * and comments say why. */
#ifndef EDIT_H
#define EDIT_H

#define EDIT_VERSION "0.9.0"

/* edit: a self-rewriting language of raw 64-bit words (Elixir-like syntax, x86-64 JIT).
 * Every value is one machine word. There are no type tags: 10 is 0x0a in the
 * machine code, a string is the address of its bytes, and the program decides
 * what each word means. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* 
 * Why are EDIT_MAX_PARAMS & EDIT_MAX_ARGS 6?
 * Six is the number of argument registers in the x86-64 calling convention Linux uses (System V AMD64).
 * It isn't a hardware limit.
 *
 * Under this convention, the first six integer or pointer arguments go in registers, 
 * in this order: "rdi", "rsi", "rdx", "rcx", "r8", "r9". 
 * 
 * The 7th argument and beyond go on the stack. 
 * 
 * edit_lang's "ARG_REGS" table ("src/codegen.c") is exactly those six registers, and "EDIT_MAX_PARAMS" is sized to match it.
 *
 * edit_lang uses this convention for its own functions so they can work directly with C, with no conversion code in between:
 * - Compiled code calls the C builtins ("print", "allocate", "string_equal"…) like any C function.
 * - The runtime calls compiled edit functions through a plain C function pointer.
 * - A function call is just: load the registers, then "call" through the 16-byte trampoline.
 * 
 * The cap keeps the compiler simple, because every argument lives in a register at the call.
 *
 * Changing this from 6 and increasing it could be done, but would change core aspects of the language.
 */
#define EDIT_MAX_PARAMS          6
#define EDIT_MAX_ARGS            6
#define EDIT_MAX_LOCALS          128
#define EDIT_MAX_BAKES           16
#define EDIT_MAX_NAME            64
#define EDIT_MAX_NESTING         2000             /* how deep code can nest: parentheses, blocks, operators in a row */
#define EDIT_MAX_HISTORY         256              /* versions kept per function */
#define EDIT_CODE_CHUNK_SIZE     (4 * 1024 * 1024) /* code memory grows in chunks */
#define EDIT_TRAMPOLINE_CHUNK_SIZE (64 * 1024)
#define EDIT_TRAMPOLINE_SIZE     16
#define EDIT_FUNC_STUB_SIZE      32

/* The machine code edit makes on this machine (the Makefile picks the backend to match). */
#if defined(__aarch64__)
#define EDIT_MACHINE_NAME        "ARM64"
#else
#define EDIT_MACHINE_NAME        "x86-64"
#endif

/* ---------- Operators ---------- */

typedef enum {
    OP_NONE = 0,
    OP_PLUS,
    OP_MINUS,
    OP_STAR,
    OP_SLASH,
    OP_PERCENT,
    OP_CONCAT,    /* <> */
    OP_AMP,       /* & */
    OP_BAR,       /* | */
    OP_CARET,     /* ^ */
    OP_SHL,       /* << */
    OP_SHR,       /* >> (arithmetic: keeps the sign bit) */
    OP_USHR,      /* >>> (logical: shifts in zeros) */
    OP_EQ,        /* == */
    OP_NEQ,       /* != */
    OP_LT,        /* < */
    OP_LE,        /* <= */
    OP_GT,        /* > */
    OP_GE,        /* >= */
    OP_AND,       /* and / && */
    OP_OR,        /* or / || */
    OP_NOT,       /* not / ! */
    OP_FLOAT_PLUS,    /* +. and the others with a point: the same words, taken as decimals (64-bit floats) */
    OP_FLOAT_MINUS,   /* -. (also with one side: -.x) */
    OP_FLOAT_STAR,
    OP_FLOAT_SLASH,
    OP_FLOAT_EQ,
    OP_FLOAT_NEQ,
    OP_FLOAT_LT,
    OP_FLOAT_LE,
    OP_FLOAT_GT,
    OP_FLOAT_GE,
    OP_REST                    /* only in a pattern: the | of [first | rest] */
} OpKind;

/* ---------- Syntax tree ----------
 *
 * A program as a tree of nodes. "x + 1" is a node EXPR_BINARY with OP_PLUS, and its children are an EXPR_VAR and an EXPR_INT.
 * Everything in edit is an expression with a value, also if and while: that's why there's only this one kind of tree. */

typedef enum {
    EXPR_INT = 0,
    EXPR_FLOAT,          /* 3.5: int_value holds the 64 bits of the decimal */
    EXPR_ATOM,
    EXPR_STRING,
    EXPR_VAR,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_CALL,
    EXPR_CALL_ADDRESS,   /* address.(arguments): calls the machine code at an address */
    EXPR_BYTES,          /* <<1, x::16, "text">>: new memory with these bytes in it */
    EXPR_LIST,           /* [1, 2, 3] */
    EXPR_MAP,            /* %{"a" => 1}: its items are key, value, key, value, ... */
    EXPR_TRY,            /* try do ... rescue problem ... end */
    EXPR_RETURN,         /* return, return value: leaves the function */
    EXPR_BREAK,          /* leaves the innermost while or for */
    EXPR_CONTINUE,       /* goes on with its next round */
    EXPR_JOIN,           /* "a #{x} b": new text made of these parts */
    EXPR_MATCH,          /* <<a::16, rest::binary>> = x: takes a binary apart */
    EXPR_FUNC,           /* func x -> x * 2 end, or lambda x -> x * 2 end: a function without a name */
    EXPR_IF,
    EXPR_COND,
    EXPR_CASE,
    EXPR_WHILE,
    EXPR_FOR,            /* for x in list do ... end */
    EXPR_ONCE,           /* once do ... end: runs one time, then patches itself away */
    EXPR_ATTR,           /* @name (value lives inside a mov rax, imm64) */
    EXPR_ATTR_SET,       /* @name = expr (patches every site in the machine code) */
    EXPR_ASSIGN,
    EXPR_BLOCK,
    EXPR_ALTER,          /* alter f(x) do ... end: replace a function while it runs */
    EXPR_CLAUSE_PREPEND, /* prepend a clause (kept for the engine; no Elixir syntax yet) */
    EXPR_BAKE            /* bake(expr) inside alter */
} ExprKind;

typedef struct Expr Expr;

/* How an item of <<...>> is written down */
#define BYTES_BITS   0x00ff   /* x::12 */
#define BYTES_LITTLE 0x0100   /* x::32-little: the lowest byte comes first */
#define BYTES_BINARY 0x0200   /* x::binary: the bytes at this address, all of them */
#define BYTES_FLOAT  0x1000   /* x::32-float: a decimal, in 32 or 64 bits */
/* ... and, only where a binary is taken apart: */
#define BYTES_SIGNED 0x0400   /* x::16-signed: the highest bit makes it negative */
#define BYTES_SIZED  0x0800   /* x::binary-size(n): the next n bytes */

/* A list that grows. "count" is how many are in it, "capacity" how many fit before it has to be made bigger. Many structs here
 * have such a pair. */
typedef struct {
    Expr **items;
    size_t count;
    size_t capacity;
} ExprList;

/* One "test -> body" of a cond, and below one "pattern when guard -> body" of a case */
typedef struct {
    Expr *test;
    Expr *body;
} CondClause;

typedef struct {
    Expr *pattern;
    Expr *guard;
    Expr *body;
} CaseClause;

/* One node. "kind" says which one it is, and that decides which part of the union "as" may be used: for EXPR_BINARY it's as.binary,
 * and reading as.call there would give nonsense. A union keeps its parts in the same place in memory, so a node stays small. */
struct Expr {
    ExprKind kind;
    int      line;
    union {
        int64_t int_value;
        char   *string_value; /* atom name, string literal, or attribute name */
        struct {
            char *name;
            bool  is_alterable;
        } var;
        struct {
            OpKind op;
            Expr  *operand;
        } unary;
        struct {
            OpKind op;
            Expr  *left;
            Expr  *right;
        } binary;
        struct {
            char    *callee;
            ExprList args;
        } call;
        struct {
            Expr    *target;
            ExprList args;
        } call_address;
        struct {
            ExprList  items;
            uint16_t *formats;  /* for each item: its bits (1 to 64), and BYTES_LITTLE; or only BYTES_BINARY */
            Expr    **sizes;    /* for each item: the n of size(n), or NULL */
        } bytes;
        struct {
            Expr *pattern;      /* an EXPR_BYTES: its items are names, numbers and texts; or an EXPR_LIST */
            Expr *value;
        } match;
        struct {
            ExprList items;     /* EXPR_LIST, EXPR_MAP and EXPR_JOIN */
        } collection;
        struct {
            Expr *body;
            char *name;         /* the variable that gets the message, or NULL */
            Expr *rescue;
        } try_expr;
        struct {
            Expr *value;        /* NULL for a plain "return", which gives 0 */
        } return_expr;
        struct {
            Expr *cond;
            Expr *then_branch;
            Expr *else_branch;
        } if_expr;
        struct {
            CondClause *clauses;
            size_t      count;
        } cond_expr;
        struct {
            Expr       *subject;
            CaseClause *clauses;
            size_t      count;
        } case_expr;
        struct {
            Expr *cond;
            Expr *body;
        } while_expr;
        struct {
            char *name;         /* gets each item; "_" keeps none */
            char *value_name;   /* for key, value in map: gets the value (and name the key), or NULL */
            Expr *list;
            Expr *body;
        } for_expr;
        struct {
            Expr *body;
        } once_expr;
        struct {
            char *name;
            Expr *value;
        } attr_set;
        struct {
            char *name;
            bool  is_alterable;
            Expr *value;
        } assign;
        struct {
            ExprList stmts;
        } block;
        struct {
            char  *target_name;
            Expr  *patterns[EDIT_MAX_PARAMS];
            int    param_count;
            Expr  *guard;
            Expr  *body; /* template containing optional EXPR_BAKE */
        } alter_expr;            /* EXPR_FUNC too: its target_name is the word "func" or "lambda" */
        struct {
            Expr *inner;
        } bake_expr;
    } as;
};

/* One "def f(patterns) when guard do body end". The guard can be NULL. */
typedef struct {
    Expr  *patterns[EDIT_MAX_PARAMS];
    int    param_count;
    Expr  *guard;
    Expr  *body;
} FnClause;

/* A function as it's written: all its clauses, in the order in which they're tried. Its machine code is in CodeCell. */
typedef struct {
    char      *name;
    const char *file;      /* the file load_file read it from (an interned string); NULL for the program itself */
    const char *path;      /* its __file__: where it was written down (interned); NULL if it was typed at the prompt */
    bool       is_cell;
    int        param_count;
    FnClause  *clauses;
    size_t     clause_count;
    size_t     clause_capacity;
    bool       is_func;       /* a func without a name; "name" is the word it was written with */
    ExprList   captures;      /* EXPR_VAR: the variables outside it that it uses */
    bool       source_missing; /* from a program made with --build: guard and body are NULL, only the name and the parameters are there */
} FnDef;

/* What parsing a file gives: its functions, and the lines outside of them, which run from top to bottom */
typedef struct {
    FnDef   **defs;
    size_t    def_count;
    size_t    def_capacity;
    ExprList  top_stmts;
} Program;

/* ---------- Syntax (edit has one: the Elixir-like syntax) ---------- */

/* What the rest of edit needs from a syntax. Three pointers to functions, so another syntax could take its place. */

typedef struct SyntaxFrontend {
    const char *name;
    bool (*parse)(const char *source, Program *out, char *error, size_t error_size);
    void (*print_fndef)(FILE *out, const FnDef *fn);
    int  (*incomplete_depth)(const char *source); /* >0 if the prompt should keep reading lines */
} SyntaxFrontend;

extern const SyntaxFrontend SYNTAX_ELIXIR;
char *expr_to_text(const Expr *expr);        /* as it's written in a program; for the caller to free */
/* Is a call of this name with so many arguments one of edit's own functions? Set by edit_lang; the sandbox, which only reads code, leaves it NULL. */
extern bool (*syntax_is_builtin_call)(const char *name, size_t argument_count);

/* ---------- Tree helpers (ast.c) ---------- */

char   *copy_string(const char *source);
const char *special_name(size_t index);      /* __file__, ...: names whose value edit gives; NULL after the last one */
bool    is_special_name(const char *name);
bool    is_settable_special_name(const char *name);   /* __debug__length__ */

/* ---------- Where Linux tells about the hardware (locations.c) ---------- */

enum { LOCATION_NUMBERED = 1,   /* there can be several: the path needs a number behind it */
       LOCATION_ROOT = 2 };     /* only for root, whatever the file itself says */
typedef struct {
    const char *name, *path;    /* __pci__, "/sys/bus/pci/devices" */
    const char *probe;          /* a file in it that shows whether it can be read; NULL: the path itself */
    const char *text;
    int         flags;
} Location;
typedef enum { LOCATION_READABLE, LOCATION_CLOSED, LOCATION_MISSING } LocationState;

const Location *location_at(size_t index);           /* NULL after the last one */
const Location *find_location(const char *name);     /* NULL if it isn't one */
const char     *location_path(const Location *location);
LocationState   location_state(const Location *location, char *who, size_t size);

char   *copy_string_part(const char *source, size_t length);
Expr   *expr_new(ExprKind kind, int line);
void    expr_list_push(ExprList *list, Expr *item);
void    expr_list_prepend(ExprList *list, Expr *item);
Expr   *expr_clone(const Expr *expr);
void    expr_bytes_push(Expr *bytes, Expr *item, uint16_t format, Expr *size);
int     bytes_name_index(const Expr *pattern, size_t before, const char *name);   /* the item with this name, or -1 */
FnDef  *fndef_from_func(const Expr *func, const char *file, const char *path);
/* Calls visit(context, name) for every variable a func uses that it doesn't make itself. */
void    expr_visit_outside_names(const Expr *func, void (*visit)(void *context, const char *name), void *context);
void    expr_each_child(const Expr *expr, void (*visit)(void *context, const Expr *child), void *context);
bool    expr_is_text(const Expr *expr);      /* "a", "a" <> b, <<1>>: inside <<...>> it needs no ::binary */
void    expr_free(Expr *expr);
FnDef  *fndef_clone(const FnDef *fn);
void    fndef_describe(const FnDef *fn, char *buffer, size_t size);   /* "f/1", or "f/1 (lists.edit)" from a loaded file */
void    fndef_free(FnDef *fn);
bool    program_add_clause(Program *program, const char *name, bool is_cell, FnClause clause, char *error, size_t error_size);
void    program_free(Program *program);

int     expr_count_bakes(const Expr *tmpl);
void    expr_collect_bakes(const Expr *tmpl, Expr **out, int *count, int max_out);
Expr   *expr_instantiate_bakes(const Expr *tmpl, const int64_t *values, int count, int *index);
int     expr_rename_var(Expr *expr, const char *old_name, const char *new_name);
int     fndef_rename_var(FnDef *fn, const char *old_name, const char *new_name, bool *was_alterable_out);

/* Calls visit(context, name) for every variable "expr" assigns that code after it can see
 * (not inside case and cond arms: those keep their variables to themselves). */
typedef void (*AssignVisitor)(void *context, const char *name);
void    expr_visit_assigns(const Expr *expr, AssignVisitor visit, void *context);
bool    expr_is_range(const Expr *expr);
/* Calls visit(context, name, is_rest) for every name a pattern gives a value; is_rest: the rest in [first | rest]. "_" isn't one. */
void    pattern_visit_names(const Expr *pattern, void (*visit)(void *context, const char *name, bool is_rest), void *context);

/* Functions in a module have their full name everywhere: Money.add. Inside defmodule Money a plain add(1, 2) becomes that one,
 * if "exists" knows it (arity -1: an @name). Also looks in the modules around it. */
typedef bool (*NameExists)(void *context, const char *full_name, const char *name, int arity, int line);
bool    module_of(const char *full_name, char *module, size_t size);     /* "Money" from "Money.add"; false if there's none */
void    expr_resolve_names(Expr *expr, const char *module, NameExists exists, void *context);
void    fndef_resolve_names(FnDef *fn, NameExists exists, void *context);
bool    expr_is_float(const Expr *expr);     /* surely a decimal, as far as the code itself shows: 1.5, a +. b, float_sqrt(x) */
bool    expr_is_whole(const Expr *expr);     /* surely a whole number: 5, a + b, list_length(x) */
char    number_kind(const char *builtin, int argument);   /* 'f' if it takes a decimal there, 'w' a whole number, 0: anything; -1 is what it gives */
bool    op_is_float(OpKind op);              /* +. and the others with a point */
double  float_of(int64_t word);              /* the decimal that a word holds, and the word that holds a decimal */
int64_t word_of(double number);
bool    looks_like_float(int64_t value);     /* for showing a word whose meaning only the program knows */
void    float_to_text(double number, char *buffer, size_t size);   /* as short as it can be and still read back the same: "0.1" */

const char *op_symbol(OpKind op);
char   *syntax_fndef_to_string(const SyntaxFrontend *syntax, const FnDef *fn);

/* ---------- Machine code records ---------- */

/* One instruction that the code generator made. The processor needs none of this. It's for people: error messages find the line
 * with it, and inspect_asm the text ("nasm"). */
typedef struct {
    size_t offset;
    size_t length;
    int    line;          /* source line that produced this instruction */
    bool   is_prologue;
    bool   is_epilogue;
    char   nasm[96];
} InsnInfo;

/* One byte that patch_hex or patch_bit changed */
typedef struct {
    size_t  offset;
    uint8_t old_byte;
    uint8_t new_byte;
    char    note[64];
} RawPatch;

/* An older version of a function, kept for revert */
typedef struct {
    uint64_t  version;
    FnDef    *ast;
    uint8_t  *code;       /* executable address of the preserved machine code */
    size_t    code_length;
    InsnInfo *insns;
    size_t    insn_count;
} CodeVersion;

/* A function in the running program. It stays the same one for as long as edit runs, however often its code changes: every call goes
 * to "trampoline", which jumps to "code". A cell can also be there before its function is: then "ast" is NULL, and the trampoline
 * goes to an error message. */
typedef struct {
    char      name[EDIT_MAX_NAME];
    int       arity;      /* functions are keyed by name and arity: f/1 and f/2 differ */
    bool      is_cell;
    FnDef    *ast;

    uint8_t  *trampoline;          /* executable address every call jumps through */
    uint8_t  *trampoline_writable; /* the same bytes, writable */
    uint8_t  *undefined_stub;      /* where the trampoline points until the function exists */
    uint8_t  *trace_stub;          /* where it points while the function is traced; NULL if it never was */
    bool      traced;
    uint8_t  *code;
    size_t    code_length;
    uint64_t  version;

    InsnInfo *insns;
    size_t    insn_count;
    size_t    insn_capacity;

    RawPatch *patches;
    size_t    patch_count;
    size_t    patch_capacity;
    bool      raw_patched;

    CodeVersion *history;
    size_t       history_count;
    size_t       history_capacity;

    bool         named_like_variable;   /* called as f(3) somewhere where f is a variable: for the hint, if there's no such function */
} CodeCell;

/* An @attribute: table[0] = site count, table[1] = current value,
 * table[2..] = writable addresses of every imm64 that holds the value.
 * Machine code holds the address of "table" (this struct field), never the
 * table itself, so the table can grow. */
typedef struct {
    char     name[EDIT_MAX_NAME];
    int64_t *table;
    size_t   capacity;
} AttrEntry;

/* Executable memory: chunks mapped twice (once executable, once writable). */
typedef struct {
    int      fd;
    uint8_t *executable;
    uint8_t *writable;
    size_t   capacity;
    size_t   used;
} ArenaChunk;

typedef struct {
    const char *name;
    size_t      chunk_size;
    ArenaChunk *chunks;
    size_t      chunk_count;
    size_t      chunk_capacity;
} Arena;

/* ---------- Runtime ----------
 *
 * Everything that a running edit_lang knows. There's one, made in main.c, and nearly every function gets it as "rt". */

/* A variable set at the top level (outside any def). It lives here, not in a stack frame,
 * so it keeps its value from one prompt input to the next. Compiled code reads and writes
 * "value" at a fixed address, so a TopVariable never moves once made. */
typedef struct {
    char    name[EDIT_MAX_NAME];
    int64_t value;
} TopVariable;

/* Top-level code that is running. A file run by load_file has its own, on top of its caller's,
 * so an error in either one can name a line. */
typedef struct TopCode {
    uint8_t        *code;
    size_t          length;
    InsnInfo       *insns;
    size_t          insn_count;
    const char     *file;      /* as in FnDef */
    struct TopCode *outer;
} TopCode;

/* A file whose code is running: load_file starts from its folder, and never loads it inside itself. */
typedef struct SourceFile {
    const char        *path;
    const char        *shown;  /* its name in error messages; NULL for the program itself */
    const char        *full;   /* from the root folder: the __file__ of its code */
    uint64_t           device, inode;
    size_t             built;  /* in a program made with --build: which of the files in it this is (1: the first). 0: it's on the disk */
    struct SourceFile *outer;
} SourceFile;

typedef struct {
    const SyntaxFrontend *syntax;
    const struct Backend *backend;    /* which code generator (backend.c) */
    struct ImageWriter   *image;      /* --build: everything that's compiled also goes in here (image.c). Otherwise NULL */

    Arena     code;
    Arena     trampolines;
    bool      dual_mapped;

    CodeCell **cells;
    int        cell_count;
    int        cell_capacity;

    CodeCell **funcs;          /* the code of every func: they have no name, so nothing looks for them in "cells" */
    size_t     func_count;
    size_t     func_capacity;
    uint8_t  **resting;        /* the stubs of freed funcs, the oldest first */
    size_t     resting_count;
    size_t     resting_capacity;

    struct BytesPattern **patterns;   /* what the code that takes binaries apart looks for */
    struct ListPattern **list_patterns;
    size_t                list_pattern_count;
    size_t     pattern_count;

    AttrEntry **attrs;
    int         attr_count;
    int         attr_capacity;

    FnDef   **templates;
    size_t    template_count;
    size_t    template_capacity;

    char    **literals;        /* interned string literals and atom names */
    size_t    literal_count;
    size_t    literal_capacity;

    TopVariable **variables;   /* top-level variables, kept between prompt inputs */
    size_t        variable_count;
    size_t        variable_capacity;

    TopCode    *top;           /* the innermost top-level code running now, or NULL */
    SourceFile *source;        /* the innermost file running now, or NULL (the prompt, -e) */

    struct { uint64_t device, inode; } *loaded_files;   /* every file that load_file or import has run: import runs none of them again */
    size_t      loaded_file_count;

    char      **arguments;     /* what follows the file name on the command line */
    int         argument_count;
    bool        loaded;        /* __loaded__: started as "edit_lang FILE", not as an interpreter */
    bool        at_prompt;     /* a prompt is open, or comes after this file (-i): exit in a program goes back to it */
    bool        exited;        /* the last run ended with exit(exit_code), and that's not an error */
    int         exit_code;
    int64_t     debug_length;  /* __debug__length__: how many lines __debug__ keeps (default 16) */
    char       *debug_text;    /* __debug__: the last error, as an interned text, or NULL */
    const char *debug_input;   /* what was typed at the prompt and runs now, for __debug__; NULL in a program */
    size_t      debug_number;  /* its number: In [8]; 0 when input is piped */
    char       *builtins_text; /* __builtins__: every builtin name, built once, interned */
} Runtime;

/* For the prompt (prompt.c) */
void        rt_open_prompt(void (*dying)(int signal_number));
bool        rt_take_interrupt(void);                        /* whether Ctrl+C came while no edit code ran; forgets it */
bool        rt_known_bytes(int64_t word, size_t *length);    /* is a <<...>> at this address, and how long is it? */
const char *rt_known_text(int64_t word);       /* the text at this address, or NULL if edit put none there */
bool        rt_line_open(void);                             /* whether the program's output ended in the middle of a line */

bool      rt_init(Runtime *rt, char *error, size_t error_size);
void      rt_destroy(Runtime *rt);

/* Arena helpers (runtime.c) */
bool      arena_take(Runtime *rt, Arena *arena, size_t size, uint8_t **executable_out, uint8_t **writable_out);
uint8_t  *arena_writable(Arena *arena, const uint8_t *executable);
void      arena_write_begin(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size);
void      arena_write_end(Runtime *rt, Arena *arena, const uint8_t *executable, size_t size);

CodeCell *rt_find_cell(Runtime *rt, const char *name, int arity);
TopVariable *rt_find_variable(Runtime *rt, const char *name);
TopVariable *rt_get_or_create_variable(Runtime *rt, const char *name);
void      rt_drop_variables_after(Runtime *rt, size_t count);   /* undo variables made by code that failed to compile */
CodeCell *rt_find_cell_by_name(Runtime *rt, const char *name);
CodeCell *rt_resolve_cell(Runtime *rt, const char *name, bool *ambiguous_out, char *error, size_t error_size); /* "f" or "f/2" */
CodeCell *rt_get_or_create_cell(Runtime *rt, const char *name, int arity);
AttrEntry *rt_get_or_create_attr(Runtime *rt, const char *name);
void      rt_register_attr_site(Runtime *rt, AttrEntry *entry, uint8_t *writable_imm64);
void      rt_forget_attr_sites(Runtime *rt, const uint8_t *writable_start, size_t length);
int64_t   rt_intern_string(Runtime *rt, const char *source);
int64_t   rt_special_value(Runtime *rt, const char *name, const char *path, const char *function, int line);   /* __file__ or __loaded__, in code from this path */
int64_t   rt_current_folder(Runtime *rt);                                      /* __pwd__ */
bool      help_takes_text(const char *name, int arity);                        /* is one of the values this builtin takes a text? */
int64_t   rt_builtins_text(Runtime *rt);                                       /* __builtins__ */
int64_t   rt_debug_text(Runtime *rt);                                          /* __debug__ */
void      rt_set_debug(Runtime *rt, const char *text);   /* remember an error for __debug__ */
int64_t   rt_register_template(Runtime *rt, FnDef *tmpl);
void      rt_push_history(CodeCell *cell, CodeVersion version);
/* New machine code for a function that's already in memory. *previous_out gets the old one, for the caller to keep or to free. */
void      rt_set_cell_code(Runtime *rt, CodeCell *cell, uint8_t *code, size_t length, InsnInfo *insns, size_t insn_count, CodeVersion *previous_out);
void      rt_keep_previous(CodeCell *cell, FnDef *old, CodeVersion previous);   /* puts that in the history, or frees it if there was none */
void      rt_describe_address(Runtime *rt, uintptr_t address, char *buffer, size_t size);

bool      rt_define_and_compile(Runtime *rt, FnDef *fn, char *error, size_t error_size);
bool      rt_eval_expr(Runtime *rt, Expr *expr, int64_t *result_out, char *error, size_t error_size);
bool      rt_define_functions(Runtime *rt, Program *program, char *error, size_t error_size);
bool      rt_run_program(Runtime *rt, Program *program, int64_t *last_value, char *error, size_t error_size);
bool      rt_compile_program(Runtime *rt, Program *program, const char *shown, const char *path, char *error, size_t error_size);   /* for --build: doesn't run it */
bool      rt_read_text(const char *path, char **text_out, size_t *length_out, char *error, size_t error_size);
const char *rt_full_path(Runtime *rt, const char *path);   /* from the root folder on, interned */
bool      rt_run_file(Runtime *rt, const char *path, bool is_program, int64_t *last_value, char *error, size_t error_size);
bool      rt_revert_cell(Runtime *rt, const char *name, char *error, size_t error_size);
void      rt_print_history(Runtime *rt, const char *name);

/* Code generation: backend.c passes these on to codegen.c or arm64.c */
bool      codegen_compile_cell(Runtime *rt, CodeCell *cell, CodeVersion *previous_out, char *error, size_t error_size);
bool      codegen_compile_thunk(Runtime *rt, Expr *body, uint8_t **code_out, size_t *length_out,
                                InsnInfo **insns_out, size_t *insn_count_out, char *error, size_t error_size);
/* The stub of a func: "word" goes in the register where the code looks for its outside variables (or, as_argument, in
 * that of the first argument), and it jumps to target. */
void      codegen_write_stub(Runtime *rt, uint8_t *stub, uint8_t *writable, uint64_t word, const void *target, bool as_argument);
void      codegen_patch_trampoline(Runtime *rt, CodeCell *cell, uint8_t *target);
bool      codegen_install_trace_stub(Runtime *rt, CodeCell *cell);   /* fills in cell->trace_stub */
int64_t   rt_traced_call(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, CodeCell *cell);   /* trace.c */
size_t    trace_depth(void);                                         /* how many traced calls haven't come back */
void      trace_set_depth(size_t depth);                             /* after an error jumped out of some */
bool      codegen_install_undefined_stub(Runtime *rt, CodeCell *cell);
bool      codegen_patch_bytes(Runtime *rt, CodeCell *cell, size_t offset, const uint8_t *bytes, size_t count, const char *note, char *error, size_t error_size);
const char *codegen_full_name(const char *short_name);

/* Builtins callable from machine code. Every argument and result is one 64-bit word. */
int64_t   rt_builtin_print(int64_t value);
int64_t   rt_builtin_print_hex(int64_t value);
int64_t   rt_builtin_print_string(Runtime *rt, const char *text);
int64_t   rt_builtin_write_string(Runtime *rt, const char *text);
int64_t   rt_builtin_string_length(Runtime *rt, const char *source);
int64_t   rt_builtin_string_concat(const char *left, const char *right);
int64_t   rt_bytes_start(void);                                                /* <<...>>: start, add every item, end */
void      rt_bytes_add(Runtime *rt, int64_t builder, int64_t value, int64_t format);
int64_t   rt_bytes_end(int64_t builder);

/* try do ... rescue ... end. begin gives the jmp_buf for setjmp. */
void     *rt_try_begin(Runtime *rt);
int64_t   rt_try_end(int64_t value);
int64_t   rt_try_caught(Runtime *rt, int jumped);
int64_t   rt_builtin_raise(Runtime *rt, int64_t reason);

/* ---------- What library.c needs from runtime.c ---------- */

/* What's at an address edit gave the program */
typedef enum { HANDED_NONE = 0, HANDED_MEMORY, HANDED_TEXT, HANDED_BYTES, HANDED_LIST, HANDED_MAP, HANDED_LITERAL, HANDED_FUNCTION } HandedKind;

HandedKind rt_kind_of(int64_t word);
bool       rt_is_text(int64_t word);                         /* a text, a literal or a <<...>> */
void       rt_plain_addresses(void);                         /* the first thing main does; see runtime.c */
bool       rt_could_be_address(int64_t word);                /* false: surely a number */
int64_t    rt_hand_out(void *memory, HandedKind kind, size_t length);   /* length: of a <<...>> */
int64_t    rt_hand_out_key(char *text, HandedKind kind, size_t length); /* belongs to a map: free refuses it */
bool       rt_take_back(int64_t address);                    /* forgets it; free() is up to the caller */
int64_t    rt_hand_out_read(char *bytes, size_t length);    /* a text, or with a 0 in it a binary */
int64_t    rt_hand_out_like(const char *like, char *text, size_t length);   /* a <<...>> if "like" is one, or else a text */
size_t     rt_text_length(const char *text);
void      *rt_take_memory(size_t size);
bool       rt_stop_wanted(void);                             /* Ctrl+C was pressed: come back soon */
void       rt_line_ended(void);                              /* what was printed last ended its line */
CodeCell  *rt_cell_at(Runtime *rt, uintptr_t address);       /* whose machine code this is, or NULL */
void       rt_error(Runtime *rt, void *return_address, const char *format, ...) __attribute__((format(printf, 3, 4)));

/* ---------- Functions as values, and C libraries (functions.c) ---------- */

typedef struct FuncValue FuncValue;
CodeCell  *rt_compile_func(Runtime *rt, FnDef *fn, char *error, size_t error_size);   /* takes fn, also when it fails */
CodeCell  *rt_new_func_cell(Runtime *rt, FnDef *fn, char *error, size_t error_size);   /* the two halves of rt_compile_func, for a func whose */
void       rt_func_cell_ready(Runtime *rt, CodeCell *cell);                            /*   machine code is there already */
int64_t    rt_func_new(Runtime *rt, CodeCell *cell, const int64_t *values);
FuncValue *rt_func_value(int64_t word);                      /* NULL if it isn't a func */
bool       rt_func_release(Runtime *rt, FuncValue *value);   /* for free; false if there's nothing to give back */
void       rt_func_forget(FuncValue *value);
CodeCell  *rt_func_cell(int64_t word);
void       rt_show_func(int64_t word, bool whole, FILE *out, void (*show_captured)(const char *name, int64_t value, size_t index));
void      *rt_need_function(Runtime *rt, void *caller, const char *who, int64_t word, int arguments);
int64_t    rt_set_debug_length(Runtime *rt, int64_t lines);   /* __debug__length__ = lines */
bool       rt_describe_c_address(uintptr_t address, char *buffer, size_t size);
int64_t    rt_builtin_library_open(Runtime *rt, const char *path);
int64_t    rt_builtin_library_function(Runtime *rt, int64_t library, const char *name);
int64_t    rt_builtin_library_close(Runtime *rt, int64_t library);
int64_t    rt_builtin_signed_32(int64_t value);

/* The types in "double pow(double x, double y)". What fits in a word as it is, is a C_WORD: long, int64_t, every pointer.
 * The small ones only matter for what a function gives: the rest of the register can be anything then. */
typedef enum { C_WORD, C_DOUBLE, C_FLOAT, C_INT, C_UNSIGNED, C_SHORT, C_UNSIGNED_SHORT, C_SIGNED_CHAR, C_UNSIGNED_CHAR, C_VOID } CType;
#define EDIT_C_STUB_SIZE 160
size_t     codegen_make_c_stub(uint8_t *code, const CType *types, int count, CType result, const void *target);

/* ---------- Decimals (decimals.c) ---------- */

int64_t rt_builtin_print_float(int64_t number);
int64_t rt_builtin_float_to_string(int64_t number);
int64_t rt_builtin_float_to_string_digits(Runtime *rt, int64_t number, int64_t digits);
int64_t rt_builtin_string_to_float(const char *text);
int64_t rt_builtin_integer_to_float(int64_t number);
int64_t rt_builtin_float_to_integer(Runtime *rt, int64_t number);
int64_t rt_builtin_float_round(int64_t number);
int64_t rt_builtin_float_round_digits(Runtime *rt, int64_t number, int64_t digits);
int64_t rt_builtin_float_sqrt(int64_t number);
int64_t rt_builtin_float_absolute(int64_t number);
int64_t rt_builtin_float_minimum(int64_t a, int64_t b);
int64_t rt_builtin_float_maximum(int64_t a, int64_t b);

/* ---------- Lists, maps, text, time and the system (library.c) ---------- */

int64_t rt_text_start(void);                                        /* "a #{x} b": start, add every part, end */
void    rt_text_add(Runtime *rt, int64_t builder, int64_t value);
int64_t rt_text_end(int64_t builder);

/* <<...>> = x. slots: one for each item, for its value; before the call a size that isn't in the pattern itself is there. */
typedef struct BytesPattern BytesPattern;
const BytesPattern *rt_make_bytes_pattern(Runtime *rt, const Expr *pattern);
int64_t rt_bytes_match(Runtime *rt, const BytesPattern *pattern, int64_t *slots, int64_t value, int64_t must);
int64_t rt_builtin_bytes_at(Runtime *rt, int64_t address, int64_t length);

/* [a, b] = x and [first | rest] = x. slots: one for each name. The rests are lists of their own, and are made
 * only when everything fits: rt_list_match, then rt_list_rests (and rt_list_drop_rests if the "when" says no after all). */
typedef struct ListPattern ListPattern;
const ListPattern *rt_make_list_pattern(Runtime *rt, const Expr *pattern);
size_t      rt_list_pattern_count(const ListPattern *pattern);
const char *rt_list_pattern_name(const ListPattern *pattern, size_t index, bool *is_rest);
int64_t rt_list_match(Runtime *rt, const ListPattern *pattern, int64_t *slots, int64_t value, int64_t must);
int64_t rt_list_rests(Runtime *rt, const ListPattern *pattern, int64_t *slots, int64_t value);
int64_t rt_list_drop_rests(Runtime *rt, const ListPattern *pattern, const int64_t *slots);
int64_t rt_text_fits(int64_t value, int64_t text);                  /* "add" as a pattern: any word can be compared with it */

int64_t rt_list_new(void);
int64_t rt_for_item(Runtime *rt, int64_t list, int64_t *place);     /* where the next item (or key of a map) is, or 0 past the end */
int64_t rt_for_pair(Runtime *rt, int64_t list, int64_t *slots);     /* slots: the place, then the key (or position) and value it finds; 0 past the end */
int64_t rt_assert_failed(Runtime *rt, const char *condition, int64_t left, int64_t right, int64_t kind);   /* kind: ASSERT_... */
enum { ASSERT_PLAIN, ASSERT_WORDS, ASSERT_FLOATS, ASSERT_SAME };    /* nothing to show; two words; two decimals; two words compared with == */
int64_t rt_range_count(Runtime *rt, int64_t min, int64_t max, int64_t step);   /* how many numbers there are in it */
int64_t rt_builtin_range(Runtime *rt, int64_t min, int64_t max);
int64_t rt_builtin_range_to(Runtime *rt, int64_t max);
int64_t rt_builtin_range_step(Runtime *rt, int64_t min, int64_t max, int64_t step);
int64_t rt_builtin_list_map(Runtime *rt, int64_t list, int64_t function);
int64_t rt_builtin_list_filter(Runtime *rt, int64_t list, int64_t function);
int64_t rt_builtin_list_reduce(Runtime *rt, int64_t list, int64_t start, int64_t function);
int64_t rt_builtin_list_sort_by(Runtime *rt, int64_t list, int64_t function);
int64_t rt_map_new(void);
void    rt_collection_release(HandedKind kind, void *collection);   /* what a list or map holds itself, not its items */
void    rt_visit_collection(int64_t word, void (*visit)(void *context, int64_t key, int64_t value), void *context);
size_t  rt_collection_count(int64_t word);
int64_t rt_builtin_free_all(Runtime *rt, int64_t word);
int64_t rt_builtin_list_add(Runtime *rt, int64_t list, int64_t value);
int64_t rt_builtin_list_insert(Runtime *rt, int64_t list, int64_t n, int64_t value);
int64_t rt_builtin_list_reverse(Runtime *rt, int64_t list);
int64_t rt_builtin_list_slice(Runtime *rt, int64_t list, int64_t start, int64_t length);
int64_t rt_builtin_list_concat(Runtime *rt, int64_t left, int64_t right);
int64_t rt_builtin_list_equal(Runtime *rt, int64_t left, int64_t right);
int64_t rt_builtin_map_equal(Runtime *rt, int64_t left, int64_t right);
int64_t rt_builtin_map_values(Runtime *rt, int64_t map);
int64_t rt_builtin_string_trim(const char *text);
int64_t rt_builtin_string_pad(Runtime *rt, const char *text, int64_t width);
int64_t rt_builtin_string_pad_with(Runtime *rt, const char *text, int64_t width, const char *filler);
int64_t rt_builtin_string_pad_left(Runtime *rt, const char *text, int64_t width);
int64_t rt_builtin_string_pad_left_with(Runtime *rt, const char *text, int64_t width, const char *filler);
int64_t rt_builtin_string_repeat(Runtime *rt, const char *text, int64_t times);
int64_t rt_builtin_string_starts(const char *text, const char *part);
int64_t rt_builtin_string_ends(const char *text, const char *part);
int64_t rt_builtin_absolute(int64_t number);
int64_t rt_builtin_minimum(int64_t a, int64_t b);
int64_t rt_builtin_maximum(int64_t a, int64_t b);
int64_t rt_builtin_format_time(Runtime *rt, int64_t seconds);
int64_t rt_builtin_format_time_as(Runtime *rt, int64_t seconds, const char *format);
int64_t rt_builtin_assert(Runtime *rt, int64_t condition);
int64_t rt_builtin_assert_message(Runtime *rt, int64_t condition, int64_t message);
void    rt_free_list_patterns(Runtime *rt);

/* ---------- JSON (json.c) ---------- */

int64_t rt_builtin_json_to_value(Runtime *rt, const char *text);
int64_t rt_builtin_value_to_json(Runtime *rt, int64_t value);
int64_t rt_builtin_json_true(void);
int64_t rt_builtin_json_false(void);
int64_t rt_builtin_json_null(void);

/* ---------- Code of other processors (disassemble.c) ---------- */

int64_t rt_builtin_disassemble(Runtime *rt, int64_t code, int64_t name);
int64_t rt_builtin_disassemble_at(Runtime *rt, int64_t code, int64_t name, int64_t address);
int64_t rt_builtin_instructions(Runtime *rt, int64_t code, int64_t name);
int64_t rt_builtin_instructions_at(Runtime *rt, int64_t code, int64_t name, int64_t address);
int64_t rt_builtin_find_texts(Runtime *rt, int64_t binary);
int64_t rt_builtin_find_texts_from(Runtime *rt, int64_t binary, int64_t shortest);
int64_t rt_builtin_signed_8(int64_t value);
int64_t rt_builtin_signed_16(int64_t value);

/* ---------- Forensics (forensics.c; the times are in library.c) ---------- */

int64_t rt_builtin_hash(Runtime *rt, int64_t data, int64_t name);
int64_t rt_builtin_hash_file(Runtime *rt, const char *path, int64_t name);
int64_t rt_builtin_bytes_to_hex(Runtime *rt, int64_t data);
int64_t rt_builtin_hex_to_bytes(Runtime *rt, const char *text);
int64_t rt_builtin_bytes_to_base64(Runtime *rt, int64_t data);
int64_t rt_builtin_base64_to_bytes(Runtime *rt, const char *text);
int64_t rt_builtin_xor_bytes(Runtime *rt, int64_t data, int64_t key);
int64_t rt_builtin_entropy(Runtime *rt, int64_t data);
int64_t rt_builtin_compare_bytes(Runtime *rt, int64_t left, int64_t right);
int64_t rt_builtin_find_wide_texts(Runtime *rt, int64_t data);
int64_t rt_builtin_find_wide_texts_from(Runtime *rt, int64_t data, int64_t shortest);
int64_t rt_builtin_find_pattern(Runtime *rt, int64_t file, const char *text);
int64_t rt_builtin_file_type(Runtime *rt, int64_t file);
int64_t rt_builtin_find_files(Runtime *rt, int64_t file);
int64_t rt_builtin_file_info(Runtime *rt, const char *path);
int64_t rt_builtin_disk_partitions(Runtime *rt, int64_t file);
int64_t rt_builtin_memory_regions_own(Runtime *rt);
int64_t rt_builtin_memory_regions(Runtime *rt, int64_t pid);
int64_t rt_builtin_read_memory(Runtime *rt, int64_t pid, int64_t address, int64_t length);
int64_t rt_builtin_network_connections(Runtime *rt);
int64_t rt_builtin_time_from(Runtime *rt, int64_t value, int64_t system);
int64_t rt_builtin_format_time_utc(Runtime *rt, int64_t seconds);
int64_t rt_builtin_format_time_utc_as(Runtime *rt, int64_t seconds, const char *format);

/* ---------- https (web.c) ---------- */

int64_t rt_builtin_tls_connect(Runtime *rt, const char *host, int64_t port);
int64_t rt_builtin_tls_accept(Runtime *rt, int64_t server, const char *certificate, const char *key);
int64_t rt_builtin_http_get(Runtime *rt, const char *url);
int64_t rt_builtin_http_request(Runtime *rt, const char *method, const char *url, int64_t headers, int64_t body);

int64_t rt_builtin_list_get(Runtime *rt, int64_t list, int64_t n);
int64_t rt_builtin_list_set(Runtime *rt, int64_t list, int64_t n, int64_t value);
int64_t rt_builtin_list_remove(Runtime *rt, int64_t list, int64_t n);
int64_t rt_builtin_list_length(Runtime *rt, int64_t list);
int64_t rt_builtin_list_find(Runtime *rt, int64_t list, int64_t value);
int64_t rt_builtin_list_sort(Runtime *rt, int64_t list);
int64_t rt_builtin_list_join(Runtime *rt, int64_t list, const char *separator);
int64_t rt_builtin_map_set(Runtime *rt, int64_t map, int64_t key, int64_t value);
int64_t rt_builtin_map_get(Runtime *rt, int64_t map, int64_t key);
int64_t rt_builtin_map_has(Runtime *rt, int64_t map, int64_t key);
int64_t rt_builtin_map_remove(Runtime *rt, int64_t map, int64_t key);
int64_t rt_builtin_map_length(Runtime *rt, int64_t map);
int64_t rt_builtin_map_keys(Runtime *rt, int64_t map);
int64_t rt_builtin_string_find(const char *text, const char *part);
int64_t rt_builtin_string_replace(const char *text, const char *old, const char *replacement);
int64_t rt_builtin_string_split(const char *text, const char *separator);
int64_t rt_builtin_string_upper(const char *text);
int64_t rt_builtin_string_lower(const char *text);
int64_t rt_builtin_read_line(void);
int64_t rt_builtin_time(void);
int64_t rt_builtin_time_milliseconds(void);
int64_t rt_builtin_sleep(int64_t milliseconds);
int64_t rt_builtin_random(Runtime *rt, int64_t limit);
int64_t rt_builtin_environment(const char *name);
int64_t rt_builtin_run_command(const char *command);
int64_t rt_builtin_command_output(Runtime *rt, const char *command);
int64_t rt_builtin_list_folder(Runtime *rt, const char *path);
int64_t rt_builtin_process_list(Runtime *rt);
int64_t rt_builtin_process_list_with(Runtime *rt, int64_t text);
int64_t rt_builtin_process_info(Runtime *rt, int64_t pid);
int64_t rt_builtin_process_info_own(Runtime *rt);
int64_t rt_builtin_hardware_info(Runtime *rt);
int64_t rt_builtin_elf_info(Runtime *rt, int64_t file);
int64_t rt_builtin_elf_symbols(Runtime *rt, int64_t file);
int64_t rt_builtin_elf_function(Runtime *rt, int64_t file, int64_t which);
int64_t rt_builtin_live_function(Runtime *rt, int64_t pid, int64_t file, int64_t which);
int64_t rt_builtin_code_blocks(Runtime *rt, int64_t code, int64_t name);
int64_t rt_builtin_code_blocks_at(Runtime *rt, int64_t code, int64_t name, int64_t address);
int64_t rt_builtin_trace(Runtime *rt, const char *name);
int64_t rt_builtin_untrace(Runtime *rt, const char *name);
int64_t rt_literal(const char *word);      /* a text that's part of edit itself */
int64_t rt_new_text(const char *text);     /* a copy, for the program */
void    rt_map_put(Runtime *rt, int64_t map, const char *key, int64_t value);   /* key: a literal */
int64_t rt_builtin_print_value(int64_t value);
void    show_value(int64_t value, bool whole);         /* 5, "text", [1, "a"], ...: prompt.c */
int64_t   rt_builtin_string_equal(const char *left, const char *right);
int64_t   rt_builtin_string_byte(const char *source, int64_t index);
int64_t   rt_builtin_string_slice(const char *source, int64_t start, int64_t length);
int64_t   rt_builtin_string_contains(const char *haystack, const char *needle);
int64_t   rt_builtin_integer_to_string(int64_t number);
int64_t   rt_builtin_hex_to_string(int64_t number);
int64_t   rt_builtin_string_to_integer(const char *source);
int64_t   rt_builtin_argument(Runtime *rt, int64_t index);
int64_t   rt_builtin_argument_count(Runtime *rt);
int64_t   rt_builtin_exit(Runtime *rt, int64_t code);
int64_t   rt_builtin_load_file(Runtime *rt, const char *path);
int64_t   rt_builtin_import(Runtime *rt, const char *name);   /* import money */
int64_t   rt_builtin_allocate(int64_t bytes);
int64_t   rt_builtin_free(Runtime *rt, int64_t address);
int64_t   rt_builtin_system_call(int64_t number, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e);
int64_t   rt_builtin_open(Runtime *rt, const char *path, int64_t mode);
int64_t   rt_builtin_read(int64_t fd, int64_t buffer, int64_t length);
int64_t   rt_builtin_write(int64_t fd, int64_t buffer, int64_t length);
int64_t   rt_builtin_close(int64_t fd);
int64_t   rt_builtin_seek(Runtime *rt, int64_t fd, int64_t offset, int64_t from);
int64_t   rt_builtin_ioctl(int64_t fd, int64_t request, int64_t argument);
int64_t   rt_builtin_file_size(const char *path);
int64_t   rt_builtin_read_file(const char *path);
int64_t   rt_builtin_write_file(const char *path, int64_t buffer, int64_t length);
int64_t   rt_builtin_write_file_text(Runtime *rt, const char *path, int64_t text);
int64_t   rt_builtin_append_file(const char *path, int64_t buffer, int64_t length);
int64_t   rt_builtin_append_file_text(Runtime *rt, const char *path, int64_t text);
int64_t   rt_builtin_file_exists(const char *path);
int64_t   rt_builtin_delete_file(const char *path);
int64_t   rt_builtin_rename_file(const char *path, const char *new_path);
int64_t   rt_builtin_make_folder(const char *path);
int64_t   rt_builtin_map_file(const char *path, int64_t offset, int64_t length);
int64_t   rt_builtin_unmap(int64_t address, int64_t length);
int64_t   rt_builtin_error_text(int64_t code);
int64_t   rt_builtin_bits(int64_t value, int64_t start, int64_t count);
int64_t   rt_builtin_hex_dump(int64_t address, int64_t length);
int64_t   rt_builtin_hex_dump_from(int64_t address, int64_t length, int64_t shown);
int64_t   rt_builtin_tcp_listen(const char *host, int64_t port);
int64_t   rt_builtin_tcp_accept(int64_t server_fd);
int64_t   rt_builtin_tcp_connect(const char *host, int64_t port);
int64_t   rt_builtin_tcp_send(int64_t fd, const char *data);
int64_t   rt_builtin_tcp_recv(int64_t fd, int64_t max_bytes);
int64_t   rt_builtin_tcp_close(int64_t fd);
int64_t   rt_builtin_inspect_ast(Runtime *rt, const char *name);
int64_t   rt_builtin_inspect_asm(Runtime *rt, const char *name);
int64_t   rt_builtin_inspect_hex(Runtime *rt, const char *name);
int64_t   rt_builtin_inspect_binary(Runtime *rt, const char *name);
int64_t   rt_builtin_inspect_all(Runtime *rt, const char *name);
int64_t   rt_builtin_source(Runtime *rt, const char *name);
int64_t   rt_builtin_rewrite(Runtime *rt, const char *source);
int64_t   rt_builtin_rename(Runtime *rt, const char *fn_name, const char *old_var, const char *new_var);
int64_t   rt_builtin_versions(Runtime *rt, const char *name);
int64_t   rt_builtin_revert(Runtime *rt, const char *name);
int64_t   rt_builtin_code_length(Runtime *rt, const char *name);
int64_t   rt_builtin_code_address(Runtime *rt, const char *name);
int64_t   rt_builtin_read_byte(Runtime *rt, const char *name, int64_t offset);
int64_t   rt_builtin_patch_byte(Runtime *rt, const char *name, int64_t offset, int64_t byte_value);
int64_t   rt_builtin_patch_bit(Runtime *rt, const char *name, int64_t byte_offset, int64_t bit_index, int64_t bit_value);
int64_t   rt_builtin_snapshot(Runtime *rt, const char *path);
int64_t   rt_builtin_alter_apply(Runtime *rt, int64_t template_id, const int64_t *bake_values, int64_t bake_count, int64_t mode);
int64_t   rt_builtin_no_match_error(Runtime *rt, const char *fn_name, int64_t line);
void      rt_builtin_undefined_function(Runtime *rt, CodeCell *cell, uintptr_t return_address);

#endif
