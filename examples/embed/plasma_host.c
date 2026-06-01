/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Generic particle source sampler — host driver.
 *
 * Loads a Vola source script that defines:
 *   n_random       — number of random numbers per particle
 *   n_output       — number of output values per particle
 *   source_state   — opaque state array built during interpretation
 *   @jit sample_particle(out: [f64], rn: [f64], state: [f64]) -> f64
 *
 * The host is source-agnostic: all physics lives in the Vola script.
 *
 * Build: make plasma   (from project root)
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include <time.h>

#ifdef _OPENMP
#include <omp.h>
#endif

/* ── Simple xoshiro256** RNG (per-thread, fast) ─────────── */

static void rng_seed(uint64_t s[4], uint64_t seed) {
    s[0] = seed; s[1] = seed ^ 0x9E3779B97F4A7C15ULL;
    s[2] = seed ^ 0x6A09E667F3BCC908ULL; s[3] = seed ^ 0xBB67AE8584CAA73BULL;
    for (int i = 0; i < 8; i++) { /* warm up */
        uint64_t t = s[1] << 17; s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
        s[2] ^= t; s[3] = (s[3] << 45) | (s[3] >> 19);
    }
}

static double rng_next(uint64_t s[4]) {
    uint64_t result = ((s[1] * 5) << 7 | (s[1] * 5) >> 57) * 9;
    uint64_t t = s[1] << 17;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
    s[2] ^= t; s[3] = (s[3] << 45) | (s[3] >> 19);
    return (double)(result >> 11) * 0x1.0p-53;
}

/* ── Timing ─────────────────────────────────────────────── */

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ── Main ───────────────────────────────────────────────── */

int main(int argc, char **argv) {
    const char *script = (argc > 1) ? argv[1] : "examples/embed/plasma.vola";
    int n_particles = (argc > 2) ? atoi(argv[2]) : 1000000;

    printf("Particle Source Sampler — Vola + OpenMP\n");
    printf("======================================\n\n");

    /* 1. Load and execute the Vola source script */
    VolaState *S = vola_create(NULL);
    if (vola_exec_file(S, script) != 0) {
        fprintf(stderr, "vola: %s\n", vola_get_error(S));
        vola_destroy(S); return 1;
    }

    /* 2. Read source interface */
    int n_random = (int)vola_as_i64(vola_get_global(S, "n_random"));
    int n_output = (int)vola_as_i64(vola_get_global(S, "n_output"));

    /* Extract source_state list → flat C array */
    VolaVal state_list = vola_get_global(S, "source_state");
    int state_len = vola_list_len(state_list);
    double *state = malloc(sizeof(double) * state_len);
    for (int i = 0; i < state_len; i++)
        state[i] = vola_as_number(vola_list_get(state_list, i));

    printf("Source: n_random=%d n_output=%d state_len=%d\n", n_random, n_output, state_len);

    /* 3. Compile @jit functions */
    if (vola_compile_jit(S) != 0) {
        fprintf(stderr, "jit: %s\n", vola_get_error(S));
        vola_destroy(S); return 1;
    }

    typedef double (*SampleFn)(double*, double*, double*);
    SampleFn sample = (SampleFn)(intptr_t)vola_get_jit_fn(S, "sample_particle");
    if (!sample) {
        fprintf(stderr, "Missing @jit sample_particle\n");
        vola_destroy(S); return 1;
    }

    /* 4. Sample particles in parallel */
    printf("\nSampling %d particles...\n", n_particles);

    double *particles = malloc(sizeof(double) * n_output * n_particles);

    double t0 = now_sec();

    #pragma omp parallel
    {
        uint64_t local_rng[4];
        int tid = 0;
        #ifdef _OPENMP
        tid = omp_get_thread_num();
        #endif
        rng_seed(local_rng, 42 + (uint64_t)tid * 2654435761ULL);

        double *rn = malloc(sizeof(double) * n_random);

        #pragma omp for schedule(dynamic, 1024)
        for (int i = 0; i < n_particles; i++) {
            for (int j = 0; j < n_random; j++) rn[j] = rng_next(local_rng);
            sample(&particles[i * n_output], rn, state);
        }

        free(rn);
    }

    double elapsed = now_sec() - t0;

    /* 5. Print statistics */
    printf("\nResults:\n");
    printf("  Time: %.3f ms (%.0f particles/sec)\n",
           elapsed * 1e3, n_particles / elapsed);

    #ifdef _OPENMP
    printf("  Threads: %d\n", omp_get_max_threads());
    #endif

    printf("\n  First 5 particles:\n");
    for (int i = 0; i < 5 && i < n_particles; i++) {
        double *p = &particles[i * n_output];
        printf("    [%2d]", i);
        for (int j = 0; j < n_output; j++) printf(" %10.4f", p[j]);
        printf("\n");
    }

    /* Average of each output column */
    printf("\n  Averages:");
    for (int j = 0; j < n_output; j++) {
        double avg = 0.0;
        for (int i = 0; i < n_particles; i++) avg += particles[i * n_output + j];
        printf(" %.4f", avg / n_particles);
    }
    printf("\n");

    free(particles);
    free(state);
    vola_destroy(S);
    return 0;
}
