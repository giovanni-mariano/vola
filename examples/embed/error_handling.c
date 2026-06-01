/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: error handling and recovery.
 *
 * Shows how to:
 *   1. Detect parse errors and read the error message
 *   2. Detect runtime errors
 *   3. Recover and continue execution after an error
 *   4. Use vola_get_error() idiomatically
 *
 * Key insight: globals set before the error persist. You can
 * partially execute a script, check for errors, and continue.
 *
 * Build:
 *   gcc -O2 -I../../include -o error_handling error_handling.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./error_handling
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>

static void try_exec(VolaState *S, const char *label, const char *source) {
    printf("--- %s ---\n", label);
    printf("source: %s\n", source);

    if (vola_exec(S, source) != 0) {
        printf("  ERROR: %s\n", vola_get_error(S));
    } else {
        printf("  OK\n");
    }
    printf("\n");
}

int main(void) {
    VolaState *S = vola_create(NULL);

    /* ── 1. Parse errors ──────────────────────────────── */

    try_exec(S, "Parse error: missing closing paren",
        "x = (2 + 3");

    try_exec(S, "Parse error: unknown token",
        "x = 1 @ 2");

    try_exec(S, "Parse error: unterminated string",
        "x = \"hello");

    /* ── 2. Runtime errors ──────────────────────────────── */

    try_exec(S, "Runtime: calling non-function",
        "x = 42\n"
        "x()");

    try_exec(S, "Runtime: index on non-list",
        "x = 42\n"
        "y = x[0]");

    try_exec(S, "Runtime: undefined variable",
        "print(undefined_var)");

    /* ── 3. Recovery: globals persist across errors ─────── */

    printf("=== Recovery: globals persist ===\n\n");

    /* First, successfully set some globals */
    vola_exec(S, "counter = 0");
    vola_exec(S, "counter = counter + 1");
    printf("counter = %ld (after two successful calls)\n",
           (long)vola_as_i64(vola_get_global(S, "counter")));

    /* Now an error — counter should be preserved */
    try_exec(S, "Error — but counter survives",
        "counter = counter + 1\n"
        "bad_syntax_here(");

    printf("counter = %ld (still intact after parse error)\n",
           (long)vola_as_i64(vola_get_global(S, "counter")));

    /* Continue normally */
    vola_exec(S, "counter = counter + 1");
    printf("counter = %ld (resumed after error)\n\n",
           (long)vola_as_i64(vola_get_global(S, "counter")));

    /* ── 4. Checking for errors explicitly ─────────────── */

    printf("=== Explicit error checking pattern ===\n\n");

    const char *user_script =
        "# User-provided configuration\n"
        "temperature = 600.0\n"
        "density = 10.97\n"
        "materials = [\"UO2\", \"Zircaloy\", \"Water\"]\n";

    if (vola_exec(S, user_script) != 0) {
        fprintf(stderr, "Failed to load user config: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* Read validated values */
    double temp = vola_as_number(vola_get_global(S, "temperature"));
    double dens = vola_as_number(vola_get_global(S, "density"));
    int nmats = vola_list_len(vola_get_global(S, "materials"));

    printf("Loaded config successfully:\n");
    printf("  temperature = %.1f K\n", temp);
    printf("  density     = %.2f g/cm³\n", dens);
    printf("  materials   = %d materials\n", nmats);
    for (int i = 0; i < nmats; i++) {
        const char *mat = vola_as_string(
            vola_list_get(vola_get_global(S, "materials"), i), NULL);
        printf("    [%d] %s\n", i, mat);
    }

    vola_destroy(S);
    return 0;
}
