/* The builtin table: every name edit compiles to a call (or to one instruction),
 * shared by every machine code backend (codegen.c for x86-64, arm64.c for ARM64). */
#include "edit.h"
#include "builtins.h"

#include <string.h>

/* ---------- Builtins (every name follows the six-letter rule) ---------- */

#define BUILTIN(name, arity, pass_rt, function) { name, arity, pass_rt, (AnyFunction)function, #function }

static const Builtin BUILTINS[] = {
    BUILTIN("print",             1, false, rt_builtin_print),
    BUILTIN("print_hex",         1, false, rt_builtin_print_hex),
    BUILTIN("print_string",      1, true,  rt_builtin_print_string),
    BUILTIN("write_string",      1, true,  rt_builtin_write_string),
    BUILTIN("string_length",     1, true,  rt_builtin_string_length),
    BUILTIN("string_concat",     2, false, rt_builtin_string_concat),
    BUILTIN("string_equal",      2, false, rt_builtin_string_equal),
    BUILTIN("string_byte",       2, false, rt_builtin_string_byte),
    BUILTIN("string_slice",      3, false, rt_builtin_string_slice),
    BUILTIN("string_contains",   2, false, rt_builtin_string_contains),
    BUILTIN("integer_to_string", 1, false, rt_builtin_integer_to_string),
    BUILTIN("hex_to_string",     1, false, rt_builtin_hex_to_string),
    BUILTIN("string_to_integer", 1, false, rt_builtin_string_to_integer),
    BUILTIN("print_float",       1, false, rt_builtin_print_float),
    BUILTIN("float_to_string",   1, false, rt_builtin_float_to_string),
    BUILTIN("float_to_string",   2, true,  rt_builtin_float_to_string_digits),
    BUILTIN("string_to_float",   1, false, rt_builtin_string_to_float),
    BUILTIN("integer_to_float",  1, false, rt_builtin_integer_to_float),
    BUILTIN("float_to_integer",  1, true,  rt_builtin_float_to_integer),
    BUILTIN("float_round",       1, false, rt_builtin_float_round),
    BUILTIN("float_round",       2, true,  rt_builtin_float_round_digits),
    BUILTIN("float_sqrt",        1, false, rt_builtin_float_sqrt),
    BUILTIN("print_value",       1, false, rt_builtin_print_value),
    BUILTIN("raise",             1, true,  rt_builtin_raise),
    BUILTIN("free_all",          1, true,  rt_builtin_free_all),
    BUILTIN("bytes_at",          2, true,  rt_builtin_bytes_at),
    BUILTIN("library_open",      1, true,  rt_builtin_library_open),
    BUILTIN("library_function",  2, true,  rt_builtin_library_function),
    BUILTIN("library_close",     1, true,  rt_builtin_library_close),
    BUILTIN("signed_32",         1, false, rt_builtin_signed_32),
    BUILTIN("range",             2, true,  rt_builtin_range),
    BUILTIN("range",             1, true,  rt_builtin_range_to),
    BUILTIN("range",             3, true,  rt_builtin_range_step),
    BUILTIN("list_length",       1, true,  rt_builtin_list_length),
    BUILTIN("list_get",          2, true,  rt_builtin_list_get),
    BUILTIN("list_set",          3, true,  rt_builtin_list_set),
    BUILTIN("list_add",          2, true,  rt_builtin_list_add),
    BUILTIN("list_remove",       2, true,  rt_builtin_list_remove),
    BUILTIN("list_find",         2, true,  rt_builtin_list_find),
    BUILTIN("list_sort",         1, true,  rt_builtin_list_sort),
    BUILTIN("list_sort",         2, true,  rt_builtin_list_sort_by),
    BUILTIN("list_map",          2, true,  rt_builtin_list_map),
    BUILTIN("list_filter",       2, true,  rt_builtin_list_filter),
    BUILTIN("list_reduce",       3, true,  rt_builtin_list_reduce),
    BUILTIN("list_join",         2, true,  rt_builtin_list_join),
    BUILTIN("map_length",        1, true,  rt_builtin_map_length),
    BUILTIN("map_get",           2, true,  rt_builtin_map_get),
    BUILTIN("map_set",           3, true,  rt_builtin_map_set),
    BUILTIN("map_has",           2, true,  rt_builtin_map_has),
    BUILTIN("map_remove",        2, true,  rt_builtin_map_remove),
    BUILTIN("map_keys",          1, true,  rt_builtin_map_keys),
    BUILTIN("string_find",       2, false, rt_builtin_string_find),
    BUILTIN("string_replace",    3, false, rt_builtin_string_replace),
    BUILTIN("string_split",      2, false, rt_builtin_string_split),
    BUILTIN("string_upper",      1, false, rt_builtin_string_upper),
    BUILTIN("string_lower",      1, false, rt_builtin_string_lower),
    BUILTIN("read_line",         0, false, rt_builtin_read_line),
    BUILTIN("time",              0, false, rt_builtin_time),
    BUILTIN("time_milliseconds", 0, false, rt_builtin_time_milliseconds),
    BUILTIN("sleep",             1, false, rt_builtin_sleep),
    BUILTIN("random",            1, true,  rt_builtin_random),
    BUILTIN("environment",       1, false, rt_builtin_environment),
    BUILTIN("run_command",       1, false, rt_builtin_run_command),
    BUILTIN("command_output",    1, true,  rt_builtin_command_output),
    BUILTIN("list_folder",       1, true,  rt_builtin_list_folder),
    BUILTIN("argument",          1, true,  rt_builtin_argument),
    BUILTIN("argument_count",    0, true,  rt_builtin_argument_count),
    BUILTIN("exit",              1, true,  rt_builtin_exit),
    BUILTIN("load_file",         1, true,  rt_builtin_load_file),
    BUILTIN("allocate",          1, false, rt_builtin_allocate),
    BUILTIN("free",              1, true,  rt_builtin_free),
    BUILTIN("system_call",       6, false, rt_builtin_system_call),
    BUILTIN("open",              2, true,  rt_builtin_open),
    BUILTIN("read",              3, false, rt_builtin_read),
    BUILTIN("write",             3, false, rt_builtin_write),
    BUILTIN("close",             1, false, rt_builtin_close),
    BUILTIN("seek",              3, true,  rt_builtin_seek),
    BUILTIN("ioctl",             3, false, rt_builtin_ioctl),
    BUILTIN("file_size",         1, false, rt_builtin_file_size),
    BUILTIN("read_file",         1, false, rt_builtin_read_file),
    BUILTIN("write_file",        3, false, rt_builtin_write_file),
    BUILTIN("map_file",          3, false, rt_builtin_map_file),
    BUILTIN("unmap",             2, false, rt_builtin_unmap),
    BUILTIN("error_text",        1, false, rt_builtin_error_text),
    BUILTIN("bits",              3, false, rt_builtin_bits),
    BUILTIN("hex_dump",          2, false, rt_builtin_hex_dump),
    BUILTIN("tcp_listen",        2, false, rt_builtin_tcp_listen),
    BUILTIN("tcp_accept",        1, false, rt_builtin_tcp_accept),
    BUILTIN("tcp_connect",       2, false, rt_builtin_tcp_connect),
    BUILTIN("tcp_send",          2, false, rt_builtin_tcp_send),
    BUILTIN("tcp_recv",          2, false, rt_builtin_tcp_recv),
    BUILTIN("tcp_close",         1, false, rt_builtin_tcp_close),
    BUILTIN("inspect_ast",       1, true,  rt_builtin_inspect_ast),
    BUILTIN("inspect_asm",       1, true,  rt_builtin_inspect_asm),
    BUILTIN("inspect_hex",       1, true,  rt_builtin_inspect_hex),
    BUILTIN("inspect_binary",    1, true,  rt_builtin_inspect_binary),
    BUILTIN("inspect_all",       1, true,  rt_builtin_inspect_all),
    BUILTIN("source",            1, true,  rt_builtin_source),
    BUILTIN("rewrite",           1, true,  rt_builtin_rewrite),
    BUILTIN("rename",            3, true,  rt_builtin_rename),
    BUILTIN("versions",          1, true,  rt_builtin_versions),
    BUILTIN("revert",            1, true,  rt_builtin_revert),
    BUILTIN("code_length",       1, true,  rt_builtin_code_length),
    BUILTIN("code_address",      1, true,  rt_builtin_code_address),
    BUILTIN("read_byte",         2, true,  rt_builtin_read_byte),
    BUILTIN("peek",              2, true,  rt_builtin_read_byte),
    BUILTIN("patch_bit",         4, true,  rt_builtin_patch_bit),
    BUILTIN("snapshot",          1, true,  rt_builtin_snapshot),
};

/* Old short names: edit writes out every word of 6 letters or fewer. */
static const struct { const char *short_name; const char *full_name; } SHORT_NAMES[] = {
    { "puts",        "print_string (text) or print (a number)" },
    { "to_string",   "\"#{x}\" (a text of any number or text)" },
    { "write_str",   "write_string" },
    { "str_len",     "string_length" },
    { "str_length",  "string_length" },
    { "str_concat",  "string_concat" },
    { "str_eq",      "string_equal" },
    { "str_byte",    "string_byte" },
    { "str_slice",   "string_slice" },
    { "str_contains","string_contains" },
    { "int_to_str",  "integer_to_string" },
    { "hex_to_str",  "hex_to_string" },
    { "str_to_int",  "string_to_integer" },
    { "inspect_bin", "inspect_binary" },
    { "code_len",    "code_length" },
    { "alloc",       "allocate" },
    { "int_to_float", "integer_to_float" },
    { "float_to_int", "float_to_integer" },
    { "str_to_float", "string_to_float" },
    { "float_to_str", "float_to_string" },
    { "unquote",     "bake" },   /* Elixir's name; not short, but people will try it */
};

const char *codegen_full_name(const char *short_name) {
    for (size_t i = 0; i < sizeof(SHORT_NAMES) / sizeof(SHORT_NAMES[0]); i++) {
        if (strcmp(short_name, SHORT_NAMES[i].short_name) == 0) return SHORT_NAMES[i].full_name;
    }
    return NULL;
}

const Builtin *find_builtin(const char *name) {
    for (size_t i = 0; i < sizeof(BUILTINS) / sizeof(BUILTINS[0]); i++) {
        if (strcmp(name, BUILTINS[i].name) == 0) return &BUILTINS[i];
    }
    return NULL;
}

const Builtin *find_builtin_call(const char *name, size_t argument_count) {
    for (size_t i = 0; i < sizeof(BUILTINS) / sizeof(BUILTINS[0]); i++) {
        if (BUILTINS[i].arity == argument_count && strcmp(name, BUILTINS[i].name) == 0) return &BUILTINS[i];
    }
    return NULL;
}

bool is_patch_name(const char *name) {
    return strcmp(name, "patch_byte") == 0 || strcmp(name, "patch_hex") == 0 || strcmp(name, "poke") == 0;
}

static const MemoryAccess MEMORY_ACCESS[] = {
    { "load_byte",  true,  1 }, { "store_byte",  false, 1 },
    { "load_16",    true,  2 }, { "store_16",    false, 2 },
    { "load_32",    true,  4 }, { "store_32",    false, 4 },
    { "load_word",  true,  8 }, { "store_word",  false, 8 },
};

const MemoryAccess *find_memory_access(const char *name) {
    for (size_t i = 0; i < sizeof(MEMORY_ACCESS) / sizeof(MEMORY_ACCESS[0]); i++) {
        if (strcmp(name, MEMORY_ACCESS[i].name) == 0) return &MEMORY_ACCESS[i];
    }
    return NULL;
}

bool is_memory_name(const char *name) {
    return find_memory_access(name) != NULL;
}

/* byte_swap* turn big-endian numbers into the CPU's little-endian order (and back). */
bool is_byte_swap_name(const char *name) {
    return strcmp(name, "byte_swap") == 0 || strcmp(name, "byte_swap_32") == 0 || strcmp(name, "byte_swap_16") == 0;
}

bool is_builtin_name(const char *name) {
    return find_builtin(name) || is_patch_name(name) || is_memory_name(name) || is_byte_swap_name(name);
}
