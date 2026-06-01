/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: loading a user configuration script.
 *
 * The most common embedding pattern: your simulation has parameters,
 * the user writes them in a clean Vola file, and C reads them back.
 *
 * Shows:
 *   - vola_exec_file for loading external scripts
 *   - vola_get_path for dotted access into nested configs
 *   - vola_map_next for iterating dynamic keys
 *   - Reading lists, maps, scalars
 *
 * Build:
 *   gcc -O2 -I../../include -o config config.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./config [config.vola]
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    VolaState *S = vola_create(NULL);

    /* The user supplies the config as a Vola script. We just load the file
       and read the globals back — editing config.vola needs no recompile. */
    const char *script = (argc > 1) ? argv[1] : "examples/embed/config.vola";
    if (vola_exec_file(S, script) != 0) {
        fprintf(stderr, "config error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* ── Read flat values ──────────────────────────────── */

    const char *title = vola_as_string(vola_get_global(S, "title"), NULL);
    printf("Simulation: %s\n\n", title);

    /* ── Read nested values with vola_get_path ──────────── */

    double pin_r   = vola_as_number(vola_get_path(S, "geometry.pin_radius"));
    double pitch   = vola_as_number(vola_get_path(S, "geometry.pin_pitch"));
    int n_rings    = (int)vola_as_i64(vola_get_path(S, "geometry.n_rings"));

    printf("Geometry:\n");
    printf("  pin radius    = %.4f cm\n", pin_r);
    printf("  pin pitch     = %.3f cm\n", pitch);
    printf("  n_rings       = %d\n", n_rings);

    /* Read a list via path */
    VolaVal rings_list = vola_get_path(S, "geometry.n_pins_per_ring");
    printf("  pins per ring = [");
    for (int i = 0; i < vola_list_len(rings_list); i++) {
        if (i) printf(", ");
        printf("%ld", (long)vola_as_i64(vola_list_get(rings_list, i)));
    }
    printf("]\n\n");

    /* ── Read physics parameters ────────────────────────── */

    double flux  = vola_as_number(vola_get_path(S, "physics.flux"));
    double temp  = vola_as_number(vola_get_path(S, "physics.temperature"));
    int n_hist   = (int)vola_as_i64(vola_get_path(S, "physics.n_histories"));
    int n_batch  = (int)vola_as_i64(vola_get_path(S, "physics.n_batches"));

    printf("Physics:\n");
    printf("  flux          = %.1e n/cm²/s\n", flux);
    printf("  temperature   = %.1f K\n", temp);
    printf("  histories     = %d\n", n_hist);
    printf("  batches       = %d (%d active)\n\n", n_batch,
           n_batch - (int)vola_as_i64(vola_get_path(S, "physics.n_inactive")));

    /* ── Iterate materials list of maps ─────────────────── */

    printf("Materials:\n");
    VolaVal mats = vola_get_global(S, "materials");
    for (int i = 0; i < vola_list_len(mats); i++) {
        VolaVal mat = vola_list_get(mats, i);
        const char *name = vola_as_string(vola_map_get(mat, "name"), NULL);
        double mt = vola_as_number(vola_map_get(mat, "temperature"));
        double md = vola_as_number(vola_map_get(mat, "density"));
        printf("  [%d] %-8s  T=%.0f K  ρ=%.2f g/cm³\n", i, name, mt, md);
    }

    /* ── Iterate depletion steps ────────────────────────── */

    printf("\nDepletion steps:\n");
    VolaVal steps = vola_get_global(S, "steps");
    for (int i = 0; i < vola_list_len(steps); i++) {
        VolaVal step = vola_list_get(steps, i);
        double t = vola_as_number(vola_map_get(step, "time"));
        double f = vola_as_number(vola_map_get(step, "flux"));
        printf("  step %d: %.2e s, flux=%.1e\n", i + 1, t, f);
    }

    /* ── Bonus: iterate all keys in a map ───────────────── */

    printf("\nAll physics parameters:\n");
    VolaVal phys = vola_get_path(S, "physics");
    uint32_t cursor = 0;
    VolaVal key, val;
    while (vola_map_next(phys, &cursor, &key, &val)) {
        const char *k = vola_as_string(key, NULL);
        printf("  physics.%-14s = %g\n", k, vola_as_number(val));
    }

    vola_destroy(S);
    return 0;
}
