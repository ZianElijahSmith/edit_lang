/* trace(:f): shows each call of f while the program runs, with what goes in and what comes out.
 *
 * Every call in edit goes through the function's trampoline. While f is traced, its trampoline goes to a small stub instead
 * of the code. The stub calls rt_traced_call with the same values and the function behind them, and that calls the code.
 * So nothing has to stop the program, as a debugger does, and a function that isn't traced isn't any slower. The code is
 * looked up at each call: a function that's altered while it's traced stays traced.
 *
 * This file, trace.c, is used by arm64.c, codegen.c and runtime.c. What they use is declared in edit.h. */
#include "edit.h"
#include "colors.h"

#include <stdlib.h>

/* The address of a compiled function, as C can call it. It always gets six values, also when the function takes fewer: they're in
 * registers, and a function doesn't look at those that it has no parameter for. So one type is enough for all of them. */
typedef int64_t (*Code)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);

/* For the calls that haven't come back yet, where each one is on the stack. An error jumps out of calls without telling
 * anyone; the next call is then in a place that those had, and they're dropped.
 * uintptr_t and not void *, because these places are only compared. What was there can be gone already, so nobody may read it. */
static uintptr_t *g_calls;
static size_t     g_depth, g_room;

/* How many traced calls are going on. try/rescue writes it down and puts it back after an error. */
size_t trace_depth(void) { return g_depth; }
void   trace_set_depth(size_t depth) { if (depth < g_depth) g_depth = depth; }

/* Starts a line of the trace, further to the right the deeper the call is. */
static void start_line(size_t depth) {
    if (rt_line_open()) rt_builtin_write_string(NULL, "\n");
    printf("%*s", (int)(depth < 40 ? depth * 2 : 80), "");
}

/* A traced function starts here instead of in its own code. It shows the values, calls the real code, and shows what came back. After an error
 * or a throw some calls never came back. Those are taken off the list first: a call that's still going on is always at a higher address on the
 * stack than this one. */
int64_t rt_traced_call(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, CodeCell *cell) {
    /* six parameters can't be gone through with a loop, an array can */
    const int64_t values[EDIT_MAX_ARGS] = { a, b, c, d, e, f };
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    while (g_depth > 0 && g_calls[g_depth - 1] <= here) g_depth--;
    if (g_depth == g_room) {
        g_room = g_room ? g_room * 2 : 256;
        uintptr_t *bigger = realloc(g_calls, g_room * sizeof(*bigger));
        if (!bigger) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
        g_calls = bigger;
    }
    size_t depth = g_depth;
    g_calls[g_depth++] = here;
    uint64_t version = cell->version;

    start_line(depth);
    printf("%s%s(%s", color(COLOR_COMMAND), cell->name, color_end());
    for (int i = 0; i < cell->arity; i++) {
        if (i) fputs(", ", stdout);
        show_value(values[i], false);
    }
    printf("%s)%s\n", color(COLOR_COMMAND), color_end());
    rt_line_ended();
    fflush(stdout);

    int64_t result = ((Code)(uintptr_t)cell->code)(a, b, c, d, e, f);

    g_depth = depth;
    start_line(depth);
    printf("%s=>%s ", color(COLOR_RESULT), color_end());
    show_value(result, false);
    /* %llu wants an unsigned long long. A uint64_t is an unsigned long here: as wide, but another type for the compiler, so it has to be
     * said */
    if (cell->version != version) printf("%s   (%s is version %llu now)%s", color(COLOR_INFO), cell->name, (unsigned long long)cell->version, color_end());
    putchar('\n');
    rt_line_ended();
    fflush(stdout);
    return result;
}
