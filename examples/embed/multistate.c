/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: multiple independent Vola states and @jit with registered C externs.
 *
 * Demonstrates:
 *   1. Two VolaState instances running independently — no shared state.
 *   2. vola_register_jit(): registering C functions that work both in the
 *      interpreter and in @jit-compiled code.
 *   3. JIT caching: second compilation hits the cache.
 *
 * Build:
 *   gcc -O2 -I../../include -o multistate multistate.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./multistate
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

/* ================================================================
 * A C function registered for both interpreter and @jit.
 * ================================================================ */

/* The pure C version — callable from @jit generated code */
static double cross_section_c(double E) {
    /* Toy 1/v cross section: σ(E) = σ₀ / √E */
    if (E <= 0.0) return 0.0;
    return 1.0 / sqrt(E);
}

/* The interpreter wrapper — same logic, VolaCFunc signature */
static VolaVal cross_section_interp(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    double E = vola_as_number(argv[0]);
    if (E <= 0.0) return vola_f64(0.0);
    return vola_f64(1.0 / sqrt(E));
}

/* Register it for both modes */
static void register_cross_section(VolaState *S) {
    static const VolaTypeTag sig[] = { VOLA_TYPE_F64 };  /* (f64) -> f64 */
    vola_register_jit(S, "xs", cross_section_interp,
                      (void *)cross_section_c,
                      VOLA_TYPE_F64, 1, sig);
}

/* ================================================================
 * Timing helper
 * ================================================================ */

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ================================================================
 * Main
 * ================================================================ */

int main(void) {
    printf("Multiple independent Vola states + @jit externs\n");
    printf("================================================\n\n");

    /* ── State A: configuration ─────────────────────────── */

    VolaState *A = vola_create(NULL);
    vola_exec(A, "state_name = \"Configuration loader\"");
    vola_exec(A, "n_particles = 100000");
    vola_exec(A, "domain = 10.0");

    printf("State A:\n");
    printf("  %s\n", vola_as_string(vola_get_global(A, "state_name"), NULL));
    printf("  n_particles = %ld\n", (long)vola_as_i64(vola_get_global(A, "n_particles")));
    printf("  domain      = %g\n", vola_as_number(vola_get_global(A, "domain")));

    /* ── State B: physics ────────────────────────────────── */

    VolaState *B = vola_create(NULL);

    /* Register the cross-section function in State B */
    register_cross_section(B);

    /* Define a @jit function that calls the C extern */
    const char *jit_script =
        "@jit\n"
        "fn reaction_rate(flux: f64, E: f64) -> f64 {\n"
        "  flux * xs(E)\n"
        "}\n"
        "\n"
        "# Interpreted: test the extern in the VM\n"
        "test_1ev = xs(1.0)\n"
        "test_025ev = xs(0.0253)\n";

    if (vola_exec(B, jit_script) != 0) {
        fprintf(stderr, "B error: %s\n", vola_get_error(B));
        vola_destroy(A); vola_destroy(B);
        return 1;
    }

    printf("\nState B (physics):\n");
    printf("  xs(1.0 eV)    = %.4f (interpreted)\n",
           vola_as_f64(vola_get_global(B, "test_1ev")));
    printf("  xs(0.0253 eV) = %.4f (interpreted)\n",
           vola_as_f64(vola_get_global(B, "test_025ev")));

    /* ── Compile @jit in B and call from C ───────────────── */

    if (vola_compile_jit(B) != 0) {
        fprintf(stderr, "jit error: %s\n", vola_get_error(B));
        vola_destroy(A); vola_destroy(B);
        return 1;
    }

    typedef double (*RateFn)(double, double);
    RateFn rate = (RateFn)(intptr_t)vola_get_jit_fn(B, "reaction_rate");
    if (!rate) {
        fprintf(stderr, "jit fn not found\n");
        vola_destroy(A); vola_destroy(B);
        return 1;
    }

    double jit_result = rate(1e13, 0.0253);
    printf("  rate(1e13, 0.0253eV) = %.4e (@jit, from C)\n", jit_result);

    /* The @jit reaction_rate function calls the C extern xs() inside
       its generated code. vola_register_jit makes xs() available in both
       the interpreter and the compiled @jit world. */

    /* ── Benchmark @jit vs interpreted extern ────────────── */

    printf("\n--- Benchmark: @jit reaction_rate vs interpreted ---\n");
    int N = 5000000;

    /* Interpreted: live in the VM, calling xs() */
    double t0 = now_sec();
    char bench_code[256];
    snprintf(bench_code, sizeof(bench_code),
        "s = 0.0\n"
        "for i in 0..%d { s = s + 1e13 * xs(1.0 + i * 0.01) }\n", N);
    vola_exec(B, bench_code);
    double t_interp = now_sec() - t0;
    double s_interp = vola_as_f64(vola_get_global(B, "s"));

    /* @jit: reaction_rate from C */
    t0 = now_sec();
    double s_jit = 0.0;
    for (int i = 0; i < N; i++)
        s_jit += rate(1e13, 1.0 + i * 0.01);
    double t_jit = now_sec() - t0;

    printf("  interpreted:  %.3f ms  (sum=%.4f)\n", t_interp * 1e3, s_interp);
    printf("  @jit:         %.3f ms  (sum=%.4f)\n", t_jit * 1e3, s_jit);
    printf("  speedup:      %.0fx\n", t_interp / t_jit);

    /* ── Independence: A doesn't see B's globals ─────────── */

    printf("\n--- State independence ---\n");
    printf("  A has 'n_particles'?  %s\n",
           vola_is_null(vola_get_global(A, "n_particles")) ? "no" : "yes");
    printf("  B has 'n_particles'?  %s\n",
           vola_is_null(vola_get_global(B, "n_particles")) ? "no" : "yes");
    printf("  A has 'test_1ev'?     %s\n",
           vola_is_null(vola_get_global(A, "test_1ev")) ? "no" : "yes");
    printf("  B has 'test_1ev'?     %s\n",
           vola_is_null(vola_get_global(B, "test_1ev")) ? "no" : "yes");

    /* ── JIT compilation is cached ────────────────────────── */

    printf("\n--- JIT caching ---\n");

    /* Compile again in a fresh state with the same source.
       This should hit .vola_cache/. */
    VolaState *C = vola_create(NULL);
    register_cross_section(C);

    t0 = now_sec();
    vola_exec(C, jit_script);
    vola_compile_jit(C);
    double t_first = now_sec() - t0;

    printf("  First compile:  %.3f ms\n", t_first * 1e3);
    printf("  (subsequent compiles with same source hit the cache)\n");

    vola_destroy(C);

    /* Cleanup */
    vola_destroy(A);
    vola_destroy(B);

    printf("\nAll states destroyed.\n");
    return 0;
}
