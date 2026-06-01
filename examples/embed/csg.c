/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: CSG geometry builder using Vola host objects.
 * Mimics the libvola pattern: surface creation, boolean ops, cell definitions.
 *
 * This shows how libvola would replace its Lua bindings with Vola.
 *
 * Build: make csg   (from project root)
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ================================================================
 * Mock geometry types (simplified libvola-style)
 * ================================================================ */

typedef struct {
    int    id;
    char   type;     /* 'S'=sphere, 'C'=cylinder, 'P'=plane, 'B'=box */
    double params[4]; /* x, y, z, r for sphere; x, y, r for cylinder */
} Surface;

typedef struct {
    int  id;
    char op;        /* '+'=inside, '-'=outside, '*'=intersect, 'U'=union,
                       'D'=diff, '~'=complement */
    int  surf_id;   /* for leaf nodes: surface id */
    int  left, right; /* for compound nodes */
} Region;

typedef struct {
    int id;
    int region_id;
    int material;
    double density;
} Cell;

/* Simple system container */
typedef struct {
    Surface surfaces[64];
    int n_surfaces;
    Region regions[128];
    int n_regions;
    Cell cells[64];
    int n_cells;
} System;

static int next_region_id = 1;

/* ================================================================
 * Vola type descriptors
 * ================================================================ */

/* ── System type ────────────────────────────────────────── */

static VolaObjType system_type;
static VolaObjType region_type;
static System *g_sys = NULL;

static VolaVal sys_sphere(VolaState *S, int argc, VolaVal *argv) {
    System *sys = vola_object_data(argv[0]);
    if (argc < 5) { printf("sphere(x, y, z, r)\n"); return vola_null(); }
    Surface *s = &sys->surfaces[sys->n_surfaces];
    s->id = sys->n_surfaces + 1;
    s->type = 'S';
    s->params[0] = vola_as_number(argv[1]);
    s->params[1] = vola_as_number(argv[2]);
    s->params[2] = vola_as_number(argv[3]);
    s->params[3] = vola_as_number(argv[4]);
    sys->n_surfaces++;
    /* Return "inside sphere" region */
    Region *r = &sys->regions[sys->n_regions];
    r->id = next_region_id++;
    r->op = '+'; r->surf_id = s->id; r->left = 0; r->right = 0;
    sys->n_regions++;
    return vola_object(S, &region_type, r);
}

static VolaVal sys_cylinder_z(VolaState *S, int argc, VolaVal *argv) {
    System *sys = vola_object_data(argv[0]);
    if (argc < 4) { printf("cylinder_z(x, y, r)\n"); return vola_null(); }
    Surface *s = &sys->surfaces[sys->n_surfaces];
    s->id = sys->n_surfaces + 1;
    s->type = 'C';
    s->params[0] = vola_as_number(argv[1]);
    s->params[1] = vola_as_number(argv[2]);
    s->params[2] = vola_as_number(argv[3]);
    sys->n_surfaces++;
    Region *r = &sys->regions[sys->n_regions];
    r->id = next_region_id++;
    r->op = '+'; r->surf_id = s->id; r->left = 0; r->right = 0;
    sys->n_regions++;
    return vola_object(S, &region_type, r);
}

static VolaVal sys_cell(VolaState *S, int argc, VolaVal *argv) {
    System *sys = vola_object_data(argv[0]);
    if (argc < 3) { printf("cell(region, material, [density])\n"); return vola_null(); }
    (void)S;
    Cell *c = &sys->cells[sys->n_cells];
    c->id = sys->n_cells + 1;
    Region *reg = vola_object_data(argv[1]);
    c->region_id = reg ? reg->id : 0;
    c->material = (int)vola_as_i64(argv[2]);
    c->density = (argc > 3) ? vola_as_number(argv[3]) : 0.0;
    sys->n_cells++;
    return vola_null();
}

static VolaVal sys_summary(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    System *sys = vola_object_data(argv[0]);
    printf("  System: %d surfaces, %d regions, %d cells\n",
           sys->n_surfaces, sys->n_regions, sys->n_cells);
    for (int i = 0; i < sys->n_cells; i++) {
        Cell *c = &sys->cells[i];
        printf("    cell %d: region=%d mat=%d density=%.2f\n",
               c->id, c->region_id, c->material, c->density);
    }
    return vola_null();
}

static VolaObjMethod system_methods[] = {
    { "sphere",     sys_sphere },
    { "cylinder_z", sys_cylinder_z },
    { "cell",       sys_cell },
    { "summary",    sys_summary },
};

static void system_destroy(void *data) {
    if (g_sys == data) g_sys = NULL;
    free(data);
}

static VolaObjType system_type = {
    .name = "System",
    .methods = system_methods,
    .n_methods = 4,
    .destroy = system_destroy,
};

/* ── Region type (with operator overloading) ────────────── */

/* We need access to the system's regions array to allocate new regions.
   For simplicity, use a global pointer (in real libvola, this would
   come from the system context). */

static Region *alloc_region(char op, int left, int right) {
    Region *r = &g_sys->regions[g_sys->n_regions++];
    r->id = next_region_id++; r->op = op;
    r->left = left; r->right = right; r->surf_id = 0;
    return r;
}

static VolaVal region_mul(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Region *a = vola_object_data(argv[0]);
    Region *b = vola_object_data(argv[1]);
    return vola_object(S, &region_type, alloc_region('*', a->id, b->id));
}

static VolaVal region_add(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Region *a = vola_object_data(argv[0]);
    Region *b = vola_object_data(argv[1]);
    return vola_object(S, &region_type, alloc_region('U', a->id, b->id));
}

static VolaVal region_sub(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Region *a = vola_object_data(argv[0]);
    Region *b = vola_object_data(argv[1]);
    return vola_object(S, &region_type, alloc_region('D', a->id, b->id));
}

static VolaVal region_compl(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Region *a = vola_object_data(argv[0]);
    return vola_object(S, &region_type, alloc_region('~', a->id, 0));
}

static VolaVal region_id(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    Region *r = vola_object_data(argv[0]);
    return vola_i64(r->id);
}

static VolaObjMethod region_methods[] = {
    { "id", region_id },
};

static VolaObjType region_type = {
    .name = "Region",
    .methods = region_methods,
    .n_methods = 1,
    .op_mul = region_mul,
    .op_add = region_add,
    .op_sub = region_sub,
    .op_not = region_compl,
};

/* ── Host function: create a new system ─────────────────── */

static VolaVal host_create_system(VolaState *S, int argc, VolaVal *argv) {
    (void)argc; (void)argv;
    System *sys = calloc(1, sizeof(System));
    g_sys = sys;
    return vola_object(S, &system_type, sys);
}

/* ================================================================ */

int main(int argc, char **argv) {
    printf("CSG geometry builder — Vola host objects example\n");
    printf("================================================\n\n");

    VolaState *S = vola_create(NULL);
    vola_register(S, "create_system", host_create_system);
    next_region_id = 1;

    /* The host provides the CSG primitives; the geometry itself is a script. */
    const char *script = (argc > 1) ? argv[1] : "examples/embed/csg.vola";
    if (vola_exec_file(S, script) != 0) {
        fprintf(stderr, "error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* The host can also read back values */
    printf("\n--- Host-side access ---\n");
    VolaVal sys_val = vola_get_global(S, "sys");
    if (vola_is_object_type(sys_val, &system_type)) {
        System *sys = vola_object_data(sys_val);
        printf("System has %d cells (read from C host)\n", sys->n_cells);
    }

    vola_destroy(S);
    return 0;
}
