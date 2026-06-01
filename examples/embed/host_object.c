/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Example: host object with finalizer, tostring, and all operator overloads.
 *
 * Defines a Vec3 type accessible from Vola scripts. Demonstrates:
 *   - vola_object() to wrap C data
 *   - Methods callable from Vola: .length(), .normalize(), .dot()
 *   - Operator overloading: +, -, *, /, unary -, ~
 *   - tostring for print() / string interpolation
 *   - destroy finalizer for cleanup on GC
 *   - vola_object_data() to retrieve the C pointer
 *   - vola_is_object_type() for type checking in C callbacks
 *
 * Build:
 *   gcc -O2 -I../../include -o host_object host_object.c -L../../build -lvola -ldl -lm
 *   LD_LIBRARY_PATH=../../build ./host_object [host_object.vola]
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

/* ================================================================
 * Vec3 data type
 * ================================================================ */

typedef struct {
    double x, y, z;
} Vec3;

static int vec3_count = 0;      /* total Vec3s ever created */
static int vec3_live   = 0;     /* currently alive (not GC'd) */

/* ================================================================
 * Vec3 methods
 * ================================================================ */

static VolaVal vec3_length(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    return vola_f64(sqrt(v->x * v->x + v->y * v->y + v->z * v->z));
}

static VolaVal vec3_normalize(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    double len = sqrt(v->x * v->x + v->y * v->y + v->z * v->z);
    if (len < 1e-12) return argv[0]; /* degenerate — return self */

    Vec3 *norm = malloc(sizeof(Vec3));
    norm->x = v->x / len;
    norm->y = v->y / len;
    norm->z = v->z / len;
    vec3_count++; vec3_live++;

    /* Get the type from the input object so the output has the same type */
    return vola_object(S, vola_object_type(argv[0]), norm);
}

static VolaVal vec3_dot(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    Vec3 *a = vola_object_data(argv[0]);
    Vec3 *b = vola_object_data(argv[1]);
    return vola_f64(a->x * b->x + a->y * b->y + a->z * b->z);
}

static VolaVal vec3_x(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    return vola_f64(((Vec3 *)vola_object_data(argv[0]))->x);
}

static VolaVal vec3_y(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    return vola_f64(((Vec3 *)vola_object_data(argv[0]))->y);
}

static VolaVal vec3_z(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    return vola_f64(((Vec3 *)vola_object_data(argv[0]))->z);
}

static VolaObjMethod vec3_methods[] = {
    { "length",    vec3_length },
    { "normalize", vec3_normalize },
    { "dot",       vec3_dot },
    { "x",         vec3_x },
    { "y",         vec3_y },
    { "z",         vec3_z },
};

/* ================================================================
 * Vec3 operator overloads
 * ================================================================ */

static VolaVal vec3_add(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *a = vola_object_data(argv[0]);
    Vec3 *b = vola_object_data(argv[1]);
    Vec3 *r = malloc(sizeof(Vec3));
    r->x = a->x + b->x; r->y = a->y + b->y; r->z = a->z + b->z;
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

static VolaVal vec3_sub(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *a = vola_object_data(argv[0]);
    Vec3 *b = vola_object_data(argv[1]);
    Vec3 *r = malloc(sizeof(Vec3));
    r->x = a->x - b->x; r->y = a->y - b->y; r->z = a->z - b->z;
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

static VolaVal vec3_mul_scalar(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    double s = vola_as_number(argv[1]);
    Vec3 *r = malloc(sizeof(Vec3));
    r->x = v->x * s; r->y = v->y * s; r->z = v->z * s;
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

static VolaVal vec3_div_scalar(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    double s = vola_as_number(argv[1]);
    Vec3 *r = malloc(sizeof(Vec3));
    r->x = v->x / s; r->y = v->y / s; r->z = v->z / s;
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

static VolaVal vec3_neg(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    Vec3 *r = malloc(sizeof(Vec3));
    r->x = -v->x; r->y = -v->y; r->z = -v->z;
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

static VolaVal vec3_not(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    /* ~v = normalize(v) — a natural "complement" for vectors */
    Vec3 *v = vola_object_data(argv[0]);
    double len = sqrt(v->x * v->x + v->y * v->y + v->z * v->z);
    Vec3 *r = malloc(sizeof(Vec3));
    if (len < 1e-12) { r->x = 0; r->y = 0; r->z = 0; }
    else { r->x = v->x / len; r->y = v->y / len; r->z = v->z / len; }
    vec3_count++; vec3_live++;
    return vola_object(S, vola_object_type(argv[0]), r);
}

/* ================================================================
 * Vec3 tostring and finalizer
 * ================================================================ */

static VolaVal vec3_tostring(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    Vec3 *v = vola_object_data(argv[0]);
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "Vec3(%.3f, %.3f, %.3f)", v->x, v->y, v->z);
    return vola_string(S, buf, n);
}

static void vec3_destroy(void *data) {
    Vec3 *v = (Vec3 *)data;
    printf("    [GC] freeing Vec3(%.1f, %.1f, %.1f)\n", v->x, v->y, v->z);
    free(v);
    vec3_live--;
}

/* ================================================================
 * Vec3 type descriptor
 * ================================================================ */

static VolaObjType vec3_type = {
    .name     = "Vec3",
    .methods  = vec3_methods,
    .n_methods = 6,
    .op_add   = vec3_add,
    .op_sub   = vec3_sub,
    .op_mul   = vec3_mul_scalar,
    .op_div   = vec3_div_scalar,
    .op_neg   = vec3_neg,
    .op_not   = vec3_not,
    .tostring = vec3_tostring,
    .destroy  = vec3_destroy,
};

/* ================================================================
 * Host function: create a Vec3 from Vola
 * ================================================================ */

static VolaVal host_vec3(VolaState *S, int argc, VolaVal *argv) {
    Vec3 *v = malloc(sizeof(Vec3));
    v->x = (argc > 0) ? vola_as_number(argv[0]) : 0.0;
    v->y = (argc > 1) ? vola_as_number(argv[1]) : 0.0;
    v->z = (argc > 2) ? vola_as_number(argv[2]) : 0.0;
    vec3_count++; vec3_live++;
    return vola_object(S, &vec3_type, v);
}

/* ================================================================
 * Main
 * ================================================================ */

int main(int argc, char **argv) {
    printf("Host objects: Vec3 with operators, finalizer, and tostring\n");
    printf("========================================================\n\n");

    VolaState *S = vola_create(NULL);
    vola_register(S, "Vec3", host_vec3);

    /* The host provides the Vec3 type; the user drives it from a script. */
    const char *script = (argc > 1) ? argv[1] : "examples/embed/host_object.vola";
    if (vola_exec_file(S, script) != 0) {
        fprintf(stderr, "vola error: %s\n", vola_get_error(S));
        vola_destroy(S);
        return 1;
    }

    /* Read back computed values from C */
    printf("\n--- Results from C ---\n");
    printf("  v.length() = %g\n", vola_as_f64(vola_get_global(S, "len")));
    printf("  a.dot(b)   = %g\n", vola_as_f64(vola_get_global(S, "dot_ab")));

    /* Verify type checking */
    VolaVal v = vola_get_global(S, "v");
    printf("  is_object(v)          = %s\n", vola_is_object(v) ? "true" : "false");
    printf("  is_object_type(v,Vec3)= %s\n", vola_is_object_type(v, &vec3_type) ? "true" : "false");

    /* Access the C data directly */
    Vec3 *raw = vola_object_data(v);
    printf("  raw access: x=%g y=%g z=%g\n", raw->x, raw->y, raw->z);

    printf("\nBefore destroy: %d Vec3s created, %d live\n", vec3_count, vec3_live);
    printf("\n--- vola_destroy (watch finalizers fire) ---\n");
    vola_destroy(S);
    printf("After destroy:  %d live\n", vec3_live);

    return 0;
}
