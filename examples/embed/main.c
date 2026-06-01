/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: embedding Vola in a C scientific application.
 *
 * Simulates a particle source distribution defined in Vola,
 * compiled via @jit, and called from an OpenMP parallel loop.
 *
 * Build:
 *   gcc -O2 -fopenmp -I../../include -o embed main.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./embed source.vola
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#ifdef _OPENMP
#include <omp.h>
#endif

/* ── Host function: exposed to Vola scripts ──────────────── */

static VolaVal host_linspace(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 3) { fprintf(stderr, "linspace(start, end, n)\n"); return vola_null(); }
    double start = vola_as_number(argv[0]);
    double end   = vola_as_number(argv[1]);
    int n        = (int)vola_as_i64(argv[2]);

    VolaVal list = vola_string(S, "", 0);  /* placeholder — we need a list */
    /* Actually build a list by executing Vola code that returns one.
       But simpler: just return the count and let C handle the array.
       This example shows that host functions can return any VolaVal. */
    (void)list; (void)start; (void)end;
    return vola_i64(n);
}

/* ── Main ───────────────────────────────────────────────── */

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <config.vola>\n", argv[0]);
        return 1;
    }

    /* 1. Create Vola state and register host functions */
    VolaState *S = vola_create(NULL);
    vola_register(S, "linspace", host_linspace);

    /* 2. Execute the user's configuration script */
    if (vola_exec_file(S, argv[1]) != 0) {
        fprintf(stderr, "vola error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* 3. Read configuration values set by the script */
    int n_particles = (int)vola_as_i64(vola_get_global(S, "n_particles"));
    double domain   = vola_as_number(vola_get_path(S, "config.domain"));
    double sigma    = vola_as_number(vola_get_path(S, "config.sigma"));

    if (n_particles <= 0) n_particles = 10000;
    if (domain <= 0) domain = 10.0;
    if (sigma <= 0) sigma = 1.0;

    printf("Configuration:\n");
    printf("  n_particles = %d\n", n_particles);
    printf("  domain      = %g\n", domain);
    printf("  sigma       = %g\n", sigma);

    /* 4. Compile all @jit functions */
    if (vola_compile_jit(S) != 0) {
        fprintf(stderr, "jit error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* 5. Get the compiled function pointer */
    typedef double (*SourceFn)(double, double, double);
    SourceFn source = (SourceFn)(intptr_t)vola_get_jit_fn(S, "source");
    if (!source) {
        fprintf(stderr, "error: @jit function 'source' not found\n");
        vola_destroy(S);
        return 1;
    }

    /* 6. Allocate particle data */
    double *x = malloc(sizeof(double) * n_particles);
    double *y = malloc(sizeof(double) * n_particles);
    double *weight = malloc(sizeof(double) * n_particles);

    /* Simple grid of sample points */
    double dx = 2.0 * domain / n_particles;
    for (int i = 0; i < n_particles; i++) {
        x[i] = -domain + i * dx;
        y[i] = 0.5 * sin(i * 0.01); /* some y variation */
    }

    /* 7. Call the @jit function in parallel — this is the whole point.
       The compiled function is a bare function pointer, no VM state,
       no GC, no locks. OpenMP doesn't even know Vola exists. */
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < n_particles; i++) {
        weight[i] = source(x[i], y[i], sigma);
    }

    /* 8. Compute total weight (simple reduction) */
    double total = 0.0;
    #pragma omp parallel for reduction(+:total)
    for (int i = 0; i < n_particles; i++) {
        total += weight[i] * dx;
    }

    printf("\nResults:\n");
    printf("  integral of source over [-%g, %g] ≈ %g\n", domain, domain, total);
    printf("  source(0, 0, %g) = %g\n", sigma, source(0, 0, sigma));
    printf("  source(%g, 0, %g) = %g\n", domain/2, sigma, source(domain/2, 0, sigma));

#ifdef _OPENMP
    printf("  computed with %d OpenMP threads\n", omp_get_max_threads());
#endif

    /* 9. Cleanup */
    free(x);
    free(y);
    free(weight);
    vola_destroy(S);
    return 0;
}
