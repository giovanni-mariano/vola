/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: host bindings that return structured results and validate input.
 *
 * This is the pattern most C libraries need when exposing a query API to a
 * scripting layer: a C function inspects its
 * arguments, raises a clean error on misuse, and hands back a nested
 * result built from maps and lists.
 *
 * Shows:
 *   - vola_map_new / vola_map_set, vola_list_new / vola_list_push
 *     to build return values in C
 *   - vola_set_error to reject bad arguments and abort the script
 *
 * Build:
 *   gcc -O2 -I../../include -o bindings bindings.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./bindings [bindings.vola]
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A tiny mock "geometry database" the host owns. */
typedef struct { const char *material; double density; int neighbors[3]; } Cell;
static const Cell CELLS[] = {
    { "UO2",    10.97, { 1, 2, 3 } },
    { "Zry-4",   6.55, { 0, 2, 4 } },
    { "Water",   0.74, { 0, 1, 3 } },
};
static const int N_CELLS = (int)(sizeof(CELLS) / sizeof(CELLS[0]));

/* query_cell(id) -> { id, material, density, neighbors: [...] }
 * Raises an error (instead of returning garbage) on misuse. */
static VolaVal query_cell(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 1)
        return vola_set_error(S, "query_cell(id) expects 1 argument, got %d", argc);
    if (!vola_is_i64(argv[0]))
        return vola_set_error(S, "query_cell(id): id must be an integer");

    int64_t id = vola_as_i64(argv[0]);
    if (id < 0 || id >= N_CELLS)
        return vola_set_error(S, "query_cell(id): id %ld out of range [0, %d)",
                              (long)id, N_CELLS);

    const Cell *c = &CELLS[id];

    VolaVal neighbors = vola_list_new(S);
    for (int i = 0; i < 3; i++)
        vola_list_push(neighbors, vola_i64(c->neighbors[i]));

    VolaVal result = vola_map_new(S);
    vola_map_set(result, S, "id",        vola_i64(id));
    vola_map_set(result, S, "material",  vola_string(S, c->material, strlen(c->material)));
    vola_map_set(result, S, "density",   vola_f64(c->density));
    vola_map_set(result, S, "neighbors", neighbors);
    return result;
}

int main(int argc, char **argv) {
    printf("Host bindings: structured results + argument validation\n");
    printf("=======================================================\n\n");

    VolaState *S = vola_create(NULL);
    vola_register(S, "query_cell", query_cell);

    const char *script = (argc > 1) ? argv[1] : "examples/embed/bindings.vola";
    if (vola_exec_file(S, script) != 0) {
        /* A bad query inside the script lands here with a clear message. */
        fprintf(stderr, "\nscript error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    vola_destroy(S);
    return 0;
}
