/* The builtin table: every name edit compiles to a call (or to one instruction),
 * shared by every machine code backend (codegen.c for x86-64, arm64.c for ARM64).
 *
 * This file, builtins.c, is used by arm64.c, build.c, codegen.c, complete.c, functions.c, help.c, image.c, main.c, own_code.c,
 * prompt.c and runtime.c. What they use is declared in builtins.h and edit.h. */
#include "edit.h"
#include "builtins.h"

#include <string.h>

/* ---------- Builtins (every name follows the six-letter rule) ---------- */

/* One line for each builtin: its name in the language, how many values it takes, whether the C function wants the Runtime first ("pass_rt"),
 * and the C function. The same name can be there more than once, with other numbers of values.
 *
 * (AnyFunction) is there because the functions have different types and the column has one (builtins.h). #function makes a text of the
 * name, for the label. The table is const and has its values from the compiler, so nothing has to fill it when edit starts. */
#define BUILTIN(name, arity, pass_rt, function) { name, arity, pass_rt, (AnyFunction)function, #function }

static const Builtin BUILTINS[] = {
    /* Showing things, and texts */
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
    /* Numbers to texts and back, decimals */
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
    BUILTIN("float_absolute",    1, false, rt_builtin_float_absolute),
    BUILTIN("float_minimum",     2, false, rt_builtin_float_minimum),
    BUILTIN("float_maximum",     2, false, rt_builtin_float_maximum),
    BUILTIN("print_value",       1, false, rt_builtin_print_value),
    /* Errors, memory, C libraries, numbers with a sign */
    BUILTIN("raise",             1, true,  rt_builtin_raise),
    BUILTIN("free_all",          1, true,  rt_builtin_free_all),
    BUILTIN("bytes_at",          2, true,  rt_builtin_bytes_at),
    BUILTIN("library_open",      1, true,  rt_builtin_library_open),
    BUILTIN("library_function",  2, true,  rt_builtin_library_function),
    BUILTIN("library_close",     1, true,  rt_builtin_library_close),
    BUILTIN("signed_8",          1, false, rt_builtin_signed_8),
    BUILTIN("signed_16",         1, false, rt_builtin_signed_16),
    BUILTIN("signed_32",         1, false, rt_builtin_signed_32),
    /* Lists and maps */
    BUILTIN("range",             2, true,  rt_builtin_range),
    BUILTIN("range",             1, true,  rt_builtin_range_to),
    BUILTIN("range",             3, true,  rt_builtin_range_step),
    BUILTIN("list_length",       1, true,  rt_builtin_list_length),
    BUILTIN("list_get",          2, true,  rt_builtin_list_get),
    BUILTIN("list_set",          3, true,  rt_builtin_list_set),
    BUILTIN("list_add",          2, true,  rt_builtin_list_add),
    BUILTIN("list_insert",       3, true,  rt_builtin_list_insert),
    BUILTIN("list_remove",       2, true,  rt_builtin_list_remove),
    BUILTIN("list_reverse",      1, true,  rt_builtin_list_reverse),
    BUILTIN("list_slice",        3, true,  rt_builtin_list_slice),
    BUILTIN("list_concat",       2, true,  rt_builtin_list_concat),
    BUILTIN("list_equal",        2, true,  rt_builtin_list_equal),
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
    BUILTIN("map_values",        1, true,  rt_builtin_map_values),
    BUILTIN("map_equal",         2, true,  rt_builtin_map_equal),
    /* More for texts, and small helpers for numbers */
    BUILTIN("string_find",       2, false, rt_builtin_string_find),
    BUILTIN("string_replace",    3, false, rt_builtin_string_replace),
    BUILTIN("string_split",      2, false, rt_builtin_string_split),
    BUILTIN("string_upper",      1, false, rt_builtin_string_upper),
    BUILTIN("string_lower",      1, false, rt_builtin_string_lower),
    BUILTIN("string_trim",       1, false, rt_builtin_string_trim),
    BUILTIN("string_pad",        2, true,  rt_builtin_string_pad),
    BUILTIN("string_pad",        3, true,  rt_builtin_string_pad_with),
    BUILTIN("string_pad_left",   2, true,  rt_builtin_string_pad_left),
    BUILTIN("string_pad_left",   3, true,  rt_builtin_string_pad_left_with),
    BUILTIN("string_repeat",     2, true,  rt_builtin_string_repeat),
    BUILTIN("string_starts",     2, false, rt_builtin_string_starts),
    BUILTIN("string_ends",       2, false, rt_builtin_string_ends),
    BUILTIN("absolute",          1, false, rt_builtin_absolute),
    BUILTIN("minimum",           2, false, rt_builtin_minimum),
    BUILTIN("maximum",           2, false, rt_builtin_maximum),
    BUILTIN("assert",            1, true,  rt_builtin_assert),
    BUILTIN("assert",            2, true,  rt_builtin_assert_message),
    /* JSON */
    BUILTIN("json_to_value",     1, true,  rt_builtin_json_to_value),
    BUILTIN("value_to_json",     1, true,  rt_builtin_value_to_json),
    BUILTIN("json_true",         0, false, rt_builtin_json_true),
    BUILTIN("json_false",        0, false, rt_builtin_json_false),
    BUILTIN("json_null",         0, false, rt_builtin_json_null),
    /* The keyboard, time, chance, other programs, this computer */
    BUILTIN("read_line",         0, false, rt_builtin_read_line),
    BUILTIN("time",              0, false, rt_builtin_time),
    BUILTIN("time_milliseconds", 0, false, rt_builtin_time_milliseconds),
    BUILTIN("format_time",       1, true,  rt_builtin_format_time),
    BUILTIN("format_time",       2, true,  rt_builtin_format_time_as),
    BUILTIN("sleep",             1, false, rt_builtin_sleep),
    BUILTIN("random",            1, true,  rt_builtin_random),
    BUILTIN("environment",       1, false, rt_builtin_environment),
    BUILTIN("run_command",       1, true,  rt_builtin_run_command),
    BUILTIN("command_output",    1, true,  rt_builtin_command_output),
    BUILTIN("list_folder",       1, true,  rt_builtin_list_folder),
    BUILTIN("process_list",      0, true,  rt_builtin_process_list),
    BUILTIN("process_list",      1, true,  rt_builtin_process_list_with),
    BUILTIN("process_info",      0, true,  rt_builtin_process_info_own),
    BUILTIN("process_info",      1, true,  rt_builtin_process_info),
    BUILTIN("hardware_info",     0, true,  rt_builtin_hardware_info),
    /* The program itself: its arguments, its end, its other files */
    BUILTIN("argument",          1, true,  rt_builtin_argument),
    BUILTIN("argument_count",    0, true,  rt_builtin_argument_count),
    BUILTIN("exit",              1, true,  rt_builtin_exit),
    BUILTIN("load_file",         1, true,  rt_builtin_load_file),
    BUILTIN("import",            1, true,  rt_builtin_import),
    /* Text patterns, letters, and what's outside (patterns.c, outside.c); curves, powers and times */
    BUILTIN("kind_of",            1, true,  rt_builtin_kind_of),
    BUILTIN("string_match",        2, true,  rt_builtin_string_match),
    BUILTIN("string_matches",      2, true,  rt_builtin_string_matches),
    BUILTIN("string_replace_match", 3, true,  rt_builtin_string_replace_match),
    BUILTIN("string_split_match",  2, true,  rt_builtin_string_split_match),
    BUILTIN("string_letters",      1, false, rt_builtin_string_letters),
    BUILTIN("letter_to_integer",   1, false, rt_builtin_letter_to_integer),
    BUILTIN("integer_to_letter",   1, true,  rt_builtin_integer_to_letter),
    BUILTIN("url_encode",          1, false, rt_builtin_url_encode),
    BUILTIN("url_decode",          1, false, rt_builtin_url_decode),
    BUILTIN("html_escape",         1, false, rt_builtin_html_escape),
    BUILTIN("integer_power",       2, true,  rt_builtin_integer_power),
    BUILTIN("count_bits",          1, false, rt_builtin_count_bits),
    BUILTIN("float_pi",            0, false, rt_builtin_float_pi),
    BUILTIN("float_sine",          1, false, rt_builtin_float_sine),
    BUILTIN("float_cosine",        1, false, rt_builtin_float_cosine),
    BUILTIN("float_tangent",       1, false, rt_builtin_float_tangent),
    BUILTIN("float_angle",         2, false, rt_builtin_float_angle),
    BUILTIN("float_power",         2, false, rt_builtin_float_power),
    BUILTIN("float_exponential",   1, false, rt_builtin_float_exponential),
    BUILTIN("float_logarithm",     1, false, rt_builtin_float_logarithm),
    BUILTIN("float_logarithm",     2, false, rt_builtin_float_logarithm_to),
    BUILTIN("float_floor",         1, false, rt_builtin_float_floor),
    BUILTIN("float_ceiling",       1, false, rt_builtin_float_ceiling),
    BUILTIN("float_remainder",     2, false, rt_builtin_float_remainder),
    BUILTIN("time_nanoseconds",    0, false, rt_builtin_time_nanoseconds),
    BUILTIN("time_parts",          1, true,  rt_builtin_time_parts),
    BUILTIN("time_parts_utc",      1, true,  rt_builtin_time_parts_utc),
    BUILTIN("string_to_time",      2, true,  rt_builtin_string_to_time),
    BUILTIN("string_to_time_utc",  2, true,  rt_builtin_string_to_time_utc),
    BUILTIN("random_bytes",        1, true,  rt_builtin_random_bytes),
    BUILTIN("start_program",       1, true,  rt_builtin_start_program),
    BUILTIN("wait_program",        1, false, rt_builtin_wait_program),
    BUILTIN("send_signal",         2, true,  rt_builtin_send_signal),
    BUILTIN("set_environment",     2, true,  rt_builtin_set_environment),
    BUILTIN("change_folder",       1, false, rt_builtin_change_folder),
    BUILTIN("copy_file",           2, false, rt_builtin_copy_file),
    BUILTIN("read_text",           2, true,  rt_builtin_read_text),
    BUILTIN("write_text",          2, true,  rt_builtin_write_text),
    BUILTIN("read_line",           1, true,  rt_builtin_read_line_from),
    BUILTIN("read_key",            0, false, rt_builtin_read_key),
    BUILTIN("read_key",            1, false, rt_builtin_read_key_within),
    BUILTIN("read_secret",         1, true,  rt_builtin_read_secret),
    BUILTIN("window_size",         0, true,  rt_builtin_window_size),
    BUILTIN("host_address",        1, false, rt_builtin_host_address),
    BUILTIN("udp_open",            2, false, rt_builtin_udp_open),
    BUILTIN("udp_send",            4, true,  rt_builtin_udp_send),
    BUILTIN("udp_receive",         1, true,  rt_builtin_udp_receive),
    /* Memory and Linux, as directly as in C */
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
    BUILTIN("write_file",        2, true,  rt_builtin_write_file_text),
    BUILTIN("append_file",       3, false, rt_builtin_append_file),
    BUILTIN("append_file",       2, true,  rt_builtin_append_file_text),
    BUILTIN("file_exists",       1, false, rt_builtin_file_exists),
    BUILTIN("delete_file",       1, false, rt_builtin_delete_file),
    BUILTIN("rename_file",       2, false, rt_builtin_rename_file),
    BUILTIN("make_folder",       1, false, rt_builtin_make_folder),
    BUILTIN("map_file",          3, false, rt_builtin_map_file),
    BUILTIN("unmap",             2, false, rt_builtin_unmap),
    BUILTIN("error_text",        1, false, rt_builtin_error_text),
    BUILTIN("bits",              3, false, rt_builtin_bits),
    BUILTIN("hex_dump",          2, false, rt_builtin_hex_dump),
    BUILTIN("hex_dump",          3, false, rt_builtin_hex_dump_from),
    /* Programs and machine code */
    BUILTIN("disassemble",       2, true,  rt_builtin_disassemble),
    BUILTIN("disassemble",       3, true,  rt_builtin_disassemble_at),
    BUILTIN("instructions",      2, true,  rt_builtin_instructions),
    BUILTIN("instructions",      3, true,  rt_builtin_instructions_at),
    BUILTIN("code_blocks",       2, true,  rt_builtin_code_blocks),
    BUILTIN("code_blocks",       3, true,  rt_builtin_code_blocks_at),
    BUILTIN("elf_info",          1, true,  rt_builtin_elf_info),
    BUILTIN("elf_symbols",       1, true,  rt_builtin_elf_symbols),
    BUILTIN("elf_function",      2, true,  rt_builtin_elf_function),
    BUILTIN("live_function",     3, true,  rt_builtin_live_function),
    BUILTIN("find_texts",        1, true,  rt_builtin_find_texts),
    BUILTIN("find_texts",        2, true,  rt_builtin_find_texts_from),
    /* Looking for traces (forensics.c) */
    BUILTIN("hash",               2, true,  rt_builtin_hash),
    BUILTIN("hash_file",          2, true,  rt_builtin_hash_file),
    BUILTIN("file_info",          1, true,  rt_builtin_file_info),
    BUILTIN("file_type",          1, true,  rt_builtin_file_type),
    BUILTIN("find_files",         1, true,  rt_builtin_find_files),
    BUILTIN("find_pattern",       2, true,  rt_builtin_find_pattern),
    BUILTIN("find_wide_texts",    1, true,  rt_builtin_find_wide_texts),
    BUILTIN("find_wide_texts",    2, true,  rt_builtin_find_wide_texts_from),
    BUILTIN("compare_bytes",      2, true,  rt_builtin_compare_bytes),
    BUILTIN("entropy",            1, true,  rt_builtin_entropy),
    BUILTIN("bytes_to_hex",       1, true,  rt_builtin_bytes_to_hex),
    BUILTIN("hex_to_bytes",       1, true,  rt_builtin_hex_to_bytes),
    BUILTIN("bytes_to_base64",    1, true,  rt_builtin_bytes_to_base64),
    BUILTIN("base64_to_bytes",    1, true,  rt_builtin_base64_to_bytes),
    BUILTIN("xor_bytes",          2, true,  rt_builtin_xor_bytes),
    BUILTIN("disk_partitions",    1, true,  rt_builtin_disk_partitions),
    BUILTIN("memory_regions",     0, true,  rt_builtin_memory_regions_own),
    BUILTIN("memory_regions",     1, true,  rt_builtin_memory_regions),
    BUILTIN("read_memory",        3, true,  rt_builtin_read_memory),
    BUILTIN("network_connections",0, true,  rt_builtin_network_connections),
    BUILTIN("time_from",          2, true,  rt_builtin_time_from),
    BUILTIN("format_time_utc",    1, true,  rt_builtin_format_time_utc),
    BUILTIN("format_time_utc",    2, true,  rt_builtin_format_time_utc_as),
    /* The network */
    BUILTIN("tcp_listen",        2, false, rt_builtin_tcp_listen),
    BUILTIN("tcp_accept",        1, false, rt_builtin_tcp_accept),
    BUILTIN("tcp_connect",       2, false, rt_builtin_tcp_connect),
    BUILTIN("tcp_send",          2, false, rt_builtin_tcp_send),
    BUILTIN("tcp_recv",          2, false, rt_builtin_tcp_recv),
    BUILTIN("tcp_close",         1, false, rt_builtin_tcp_close),
    BUILTIN("tls_connect",       2, true,  rt_builtin_tls_connect),
    BUILTIN("tls_accept",        3, true,  rt_builtin_tls_accept),
    BUILTIN("http_get",          1, true,  rt_builtin_http_get),
    BUILTIN("http_request",      4, true,  rt_builtin_http_request),
    /* Functions of the running program: looking at them and changing them */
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
    BUILTIN("trace",             1, true,  rt_builtin_trace),
    BUILTIN("untrace",           1, true,  rt_builtin_untrace),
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
    { "abs",         "absolute" },
    { "min",         "minimum" },
    { "max",         "maximum" },
    { "str_trim",    "string_trim" },
    { "str_pad",     "string_pad" },
    { "mkdir",       "make_folder" },
    { "int_to_float", "integer_to_float" },
    { "float_to_int", "float_to_integer" },
    { "str_to_float", "string_to_float" },
    { "float_to_str", "float_to_string" },
    { "unquote",     "bake" },   /* Elixir's name; not short, but people will try it */
};

/* Some builtins have a short name that people try first, like "len". This gives the full one for the hint, or NULL. */
const char *codegen_full_name(const char *short_name) {
    for (size_t i = 0; i < sizeof(SHORT_NAMES) / sizeof(SHORT_NAMES[0]); i++) {
        if (strcmp(short_name, SHORT_NAMES[i].short_name) == 0) return SHORT_NAMES[i].full_name;
    }
    return NULL;
}

/* Finds a builtin by its name. The same name can be in the table more than once, with other argument counts; this gives the first. */
const Builtin *find_builtin(const char *name) {
    for (size_t i = 0; i < sizeof(BUILTINS) / sizeof(BUILTINS[0]); i++) {
        if (strcmp(name, BUILTINS[i].name) == 0) return &BUILTINS[i];
    }
    return NULL;
}

/* Finds the row for exactly this many arguments. NULL if the name is wrong or the count is. */
const Builtin *find_builtin_call(const char *name, size_t argument_count) {
    for (size_t i = 0; i < sizeof(BUILTINS) / sizeof(BUILTINS[0]); i++) {
        if ((size_t)BUILTINS[i].arity == argument_count && strcmp(name, BUILTINS[i].name) == 0) return &BUILTINS[i];
    }
    return NULL;
}

/* "label" is unique for each row, also when names aren't. The code generator uses it in its listings. */
const Builtin *find_builtin_label(const char *label) {
    for (size_t i = 0; i < sizeof(BUILTINS) / sizeof(BUILTINS[0]); i++) if (strcmp(label, BUILTINS[i].label) == 0) return &BUILTINS[i];
    return NULL;
}

/* Row number "index" of the table, or NULL past its end. */
const Builtin *builtin_at(size_t index) { return index < sizeof(BUILTINS) / sizeof(BUILTINS[0]) ? &BUILTINS[index] : NULL; }

/* Would this call go to a builtin? If the name isn't in the table, it can still be one of those that the code generator makes itself, like
 * load8. */
bool is_builtin_call(const char *name, size_t argument_count) {
    return find_builtin(name) ? find_builtin_call(name, argument_count) != NULL : is_builtin_name(name);
}

/* The builtins that change machine code. The code generator handles them itself, because the first value is the name of a function and not a
 * value. */
bool is_patch_name(const char *name) {
    return strcmp(name, "patch_byte") == 0 || strcmp(name, "patch_hex") == 0 || strcmp(name, "poke") == 0;
}

static const MemoryAccess MEMORY_ACCESS[] = {
    { "load_byte",  true,  1 }, { "store_byte",  false, 1 },
    { "load_16",    true,  2 }, { "store_16",    false, 2 },
    { "load_32",    true,  4 }, { "store_32",    false, 4 },
    { "load_word",  true,  8 }, { "store_word",  false, 8 },
};

/* load8, store32 and so on: how many bytes, and whether it reads or writes. These become a few machine instructions, not a call. */
const MemoryAccess *find_memory_access(const char *name) {
    for (size_t i = 0; i < sizeof(MEMORY_ACCESS) / sizeof(MEMORY_ACCESS[0]); i++) {
        if (strcmp(name, MEMORY_ACCESS[i].name) == 0) return &MEMORY_ACCESS[i];
    }
    return NULL;
}

/* Is it one of those? */
bool is_memory_name(const char *name) {
    return find_memory_access(name) != NULL;
}

/* byte_swap* turn big-endian numbers into the CPU's little-endian order (and back). */
bool is_byte_swap_name(const char *name) {
    return strcmp(name, "byte_swap") == 0 || strcmp(name, "byte_swap_32") == 0 || strcmp(name, "byte_swap_16") == 0;
}

/* Is this name taken by any builtin at all? A def can't use it then. */
bool is_builtin_name(const char *name) {
    return find_builtin(name) || is_patch_name(name) || is_memory_name(name) || is_byte_swap_name(name);
}
