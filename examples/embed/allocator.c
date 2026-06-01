/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: custom allocator with allocation tracking.
 *
 * Demonstrates the VolaAllocator API. The host provides its own
 * malloc/realloc/free functions and passes a userdata pointer
 * (here a statistics struct) that receives every call.
 *
 * Build:
 *   gcc -O2 -I../../include -o allocator allocator.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./allocator [allocator.vola]
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Allocation statistics (the userdata) ──────────────── */

typedef struct {
    size_t bytes_allocated;      /* total bytes currently allocated */
    size_t peak_bytes;           /* high-water mark */
    size_t n_mallocs;            /* number of successful malloc calls */
    size_t n_reallocs;
    size_t n_frees;
    size_t n_failures;           /* allocation failures */
} AllocStats;

/* ── Custom allocator functions ────────────────────────── */

static void *tracked_malloc(void *userdata, size_t size) {
    AllocStats *st = (AllocStats *)userdata;
    void *ptr = malloc(size);
    if (ptr) {
        st->bytes_allocated += size;
        if (st->bytes_allocated > st->peak_bytes)
            st->peak_bytes = st->bytes_allocated;
        st->n_mallocs++;
    } else {
        st->n_failures++;
    }
    return ptr;
}

static void *tracked_realloc(void *userdata, void *ptr, size_t size) {
    AllocStats *st = (AllocStats *)userdata;
    /* We don't know the old size, so we just count the new allocation.
       A real allocator would track per-block metadata. */
    void *new_ptr = realloc(ptr, size);
    if (new_ptr) {
        st->bytes_allocated += size;   /* rough — doesn't subtract freed */
        if (st->bytes_allocated > st->peak_bytes)
            st->peak_bytes = st->bytes_allocated;
        st->n_reallocs++;
    } else {
        st->n_failures++;
    }
    return new_ptr;
}

static void tracked_free(void *userdata, void *ptr) {
    AllocStats *st = (AllocStats *)userdata;
    st->n_frees++;
    free(ptr);
}

/* ── Main ──────────────────────────────────────────────── */

int main(int argc, char **argv) {
    printf("Custom allocator with allocation tracking\n");
    printf("=========================================\n\n");

    /* Set up the allocator */
    AllocStats stats = {0};
    VolaAllocator alloc = {
        .malloc_fn  = tracked_malloc,
        .realloc_fn = tracked_realloc,
        .free_fn    = tracked_free,
        .userdata   = &stats,
    };

    /* Create Vola state with our custom allocator */
    VolaState *S = vola_create(&alloc);
    if (!S) {
        fprintf(stderr, "vola_create failed\n");
        return 1;
    }

    /* Run a user-supplied script that does allocations */
    const char *script = (argc > 1) ? argv[1] : "examples/embed/allocator.vola";
    if (vola_exec_file(S, script) != 0) {
        fprintf(stderr, "vola error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* Read back a result */
    int64_t fib15 = vola_as_i64(vola_get_global(S, "result"));
    printf("fib(15) from C = %ld\n\n", (long)fib15);

    /* Print stats before destroy */
    printf("Allocator statistics:\n");
    printf("  mallocs:       %zu\n", stats.n_mallocs);
    printf("  reallocs:      %zu\n", stats.n_reallocs);
    printf("  frees:         %zu\n", stats.n_frees);
    printf("  failures:      %zu\n", stats.n_failures);
    printf("  peak bytes:    %zu\n", stats.peak_bytes);

    vola_destroy(S);

    /* After destroy, everything should be freed.
       In a real allocator you'd assert bytes_allocated == 0. */
    printf("\nAfter vola_destroy:\n");
    printf("  frees:         %zu (should match mallocs + reallocs)\n", stats.n_frees);

    return 0;
}
