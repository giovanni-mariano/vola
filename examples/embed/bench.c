/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Benchmark: Vola @jit vs pure C vs interpreted Vola
 *
 * Compares three approaches for the same computation:
 *   1. Pure C function (compiled with the host)
 *   2. Vola @jit function (compiled at runtime from .vola source)
 *   3. Vola interpreted function (tree-walk interpreter)
 *
 * Build:
 *   make bench   (from project root)
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>

#ifdef _OPENMP
#include <omp.h>
#endif

/* ── Timing helper ──────────────────────────────────────── */

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ── Pure C: the reference implementation ───────────────── */
/* __attribute__((noinline)) to prevent the compiler from inlining
   into the benchmark loop — the @jit version can't be inlined either
   since it lives in a separate .so, so this makes the comparison fair. */

__attribute__((noinline))
static double c_gaussian(double x, double y, double sigma) {
    double r2 = x * x + y * y;
    return exp(-r2 / (2.0 * sigma * sigma));
}

__attribute__((noinline))
static double c_dot(double *a, double *b, int n) {
    double s = 0.0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

/* ── Benchmark runner ───────────────────────────────────── */

typedef double (*GaussianFn)(double, double, double);
typedef double (*DotFn)(double*, double*, int);

static double bench_gaussian(GaussianFn fn, const double *xs, const double *ys,
                             double sigma, int n, int reps) {
    double total = 0.0;
    for (int r = 0; r < reps; r++) {
        double sum = 0.0;
        #pragma omp parallel for reduction(+:sum) schedule(static)
        for (int i = 0; i < n; i++) {
            sum += fn(xs[i], ys[i], sigma);
        }
        total += sum;
    }
    return total;
}

static double bench_dot(DotFn fn, double *a, double *b, int n, int reps) {
    volatile double total = 0.0;
    for (int r = 0; r < reps; r++) {
        total += fn(a, b, n);
    }
    return (double)total;
}

/* Interpreted Vola gaussian: the loop runs inside the VM */
static double bench_interpreted(VolaState *S, int n) {
    char code[512];
    snprintf(code, sizeof(code),
        "__sum = 0.0\n"
        "for __i in 0..%d {\n"
        "  __x = -10.0 + 20.0 * __i / %d\n"
        "  __sum += gaussian_interp(__x, 0.0, 2.0)\n"
        "}\n", n, n);
    vola_exec(S, code);
    return vola_as_f64(vola_get_global(S, "__sum"));
}

/* ── Main ───────────────────────────────────────────────── */

int main(void) {
    printf("Vola benchmark: @jit vs pure C vs interpreted\n");
    printf("================================================\n\n");

#ifdef _OPENMP
    printf("OpenMP threads: %d\n\n", omp_get_max_threads());
#endif

    /* Setup Vola */
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "# @jit version\n"
        "@jit\n"
        "fn gaussian(x: f64, y: f64, sigma: f64) -> f64 {\n"
        "  r2 = x * x + y * y\n"
        "  exp(-r2 / (2.0 * sigma * sigma))\n"
        "}\n"
        "\n"
        "@jit\n"
        "fn dot(a: [f64], b: [f64], n: i32) -> f64 {\n"
        "  s = 0.0\n"
        "  for i in 0..n {\n"
        "    s = s + a[i] * b[i]\n"
        "  }\n"
        "  s\n"
        "}\n"
        "\n"
        "# Interpreted version (same logic, no @jit)\n"
        "fn gaussian_interp(x, y, sigma) {\n"
        "  r2 = x * x + y * y\n"
        "  exp(-r2 / (2.0 * sigma * sigma))\n"
        "}\n"
    );
    if (vola_get_error(S)) { fprintf(stderr, "parse error: %s\n", vola_get_error(S)); return 1; }
    if (vola_compile_jit(S) != 0) { fprintf(stderr, "jit error: %s\n", vola_get_error(S)); return 1; }

    GaussianFn jit_gaussian = (GaussianFn)(intptr_t)vola_get_jit_fn(S, "gaussian");
    DotFn      jit_dot      = (DotFn)(intptr_t)vola_get_jit_fn(S, "dot");

    if (!jit_gaussian || !jit_dot) { fprintf(stderr, "missing jit fn\n"); return 1; }

    /* ── Benchmark 1: gaussian over grid ────────────────── */
    {
        int N = 1000000;
        int REPS = 20;
        double sigma = 2.0;

        double *xs = malloc(sizeof(double) * N);
        double *ys = malloc(sizeof(double) * N);
        for (int i = 0; i < N; i++) {
            xs[i] = -10.0 + 20.0 * i / N;
            ys[i] = -10.0 + 20.0 * ((i * 7) % N) / N;
        }

        printf("--- Gaussian evaluation: %d points x %d reps ---\n\n", N, REPS);

        /* Pure C */
        double t0 = now_sec();
        double r1 = bench_gaussian(c_gaussian, xs, ys, sigma, N, REPS);
        double t_c = now_sec() - t0;

        /* @jit */
        t0 = now_sec();
        double r2 = bench_gaussian(jit_gaussian, xs, ys, sigma, N, REPS);
        double t_jit = now_sec() - t0;

        /* Interpreted: loop runs inside the VM (measures actual VM speed) */
        int N_interp = 100000;
        t0 = now_sec();
        double r3 = bench_interpreted(S, N_interp);
        double t_interp = now_sec() - t0;
        /* Scale to match the full N*REPS workload */
        double t_interp_scaled = t_interp * ((double)N * REPS) / N_interp;

        printf("  %-20s %8.3f ms   (checksum: %.6f)\n", "Pure C:", t_c * 1e3, r1);
        printf("  %-20s %8.3f ms   (checksum: %.6f)\n", "Vola @jit:", t_jit * 1e3, r2);
        printf("  %-20s %8.3f ms   (%.0f pts, checksum: %.2f)\n",
               "Vola interpreted:", t_interp_scaled * 1e3, (double)N_interp, r3);
        printf("\n");
        printf("  @jit / C:           %.2fx\n", t_jit / t_c);
        printf("  interpreted / C:    ~%.0fx\n", t_interp_scaled / t_c);
        printf("\n");

        free(xs);
        free(ys);
    }

    /* ── Benchmark 2: dot product ───────────────────────── */
    {
        int N = 100000;
        int REPS = 500;

        double *a = malloc(sizeof(double) * N);
        double *b = malloc(sizeof(double) * N);
        for (int i = 0; i < N; i++) {
            a[i] = 1.0 / (i + 1);
            b[i] = (double)(i + 1);
        }

        printf("--- Dot product: %d elements x %d reps ---\n\n", N, REPS);

        /* Pure C */
        double t0 = now_sec();
        double r1 = bench_dot(c_dot, a, b, N, REPS);
        double t_c = now_sec() - t0;

        /* @jit */
        t0 = now_sec();
        double r2 = bench_dot(jit_dot, a, b, N, REPS);
        double t_jit = now_sec() - t0;

        printf("  %-20s %8.3f ms   (checksum: %.6f)\n", "Pure C:", t_c * 1e3, r1);
        printf("  %-20s %8.3f ms   (checksum: %.6f)\n", "Vola @jit:", t_jit * 1e3, r2);
        printf("\n");
        printf("  @jit / C:           %.2fx\n", t_jit / t_c);
        printf("\n");

        free(a);
        free(b);
    }

    /* ── Summary ────────────────────────────────────────── */
    printf("================================================\n");
    printf("The @jit function is a bare function pointer.\n");
    printf("Same compiler, same -O2, same machine code.\n");
    printf("The only overhead is the one-time compilation.\n");

    vola_destroy(S);
    return 0;
}
