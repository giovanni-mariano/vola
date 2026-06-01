/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — Small Fast Embeddable Programming Language
 * Public C API
 */
#ifndef VOLA_H
#define VOLA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque state handle */
typedef struct VolaState VolaState;

/* Forward declarations */
typedef struct VolaVal       VolaVal;
typedef struct VolaNode      VolaNode;
typedef struct VolaScope     VolaScope;
typedef struct VolaGcObj     VolaGcObj;
typedef struct VolaStringData VolaStringData;
typedef struct VolaListData  VolaListData;
typedef struct VolaMapEntry  VolaMapEntry;
typedef struct VolaMapData   VolaMapData;
typedef struct VolaFnData    VolaFnData;
typedef struct VolaObjData   VolaObjData;
typedef struct VolaObjType   VolaObjType;
typedef struct VolaBufferData VolaBufferData;

typedef void *(*VolaMallocFn)(void *userdata, size_t size);
typedef void *(*VolaReallocFn)(void *userdata, void *ptr, size_t size);
typedef void  (*VolaFreeFn)(void *userdata, void *ptr);

typedef struct {
    VolaMallocFn  malloc_fn;
    VolaReallocFn realloc_fn;
    VolaFreeFn    free_fn;
    void         *userdata;
} VolaAllocator;

/* C function callable from Vola */
typedef VolaVal (*VolaCFunc)(VolaState *S, int argc, VolaVal *argv);

/* Value kinds */
typedef enum {
    VAL_NULL,
    VAL_BOOL,
    VAL_I64,
    VAL_F64,
    VAL_STRING,
    VAL_LIST,
    VAL_MAP,
    VAL_FN,
    VAL_CFUNC,
    VAL_OBJECT,
    VAL_BUFFER,   /* flat, contiguous, typed numeric array (f64/f32/i32/i64) */
} VolaValKind;

/* Value: passed by value for scalars, pointer to heap for collections */
struct VolaVal {
    VolaValKind kind;
    union {
        bool          bval;
        int64_t       ival;
        double        fval;
        VolaStringData *str;
        VolaListData   *list;
        VolaMapData    *map;
        VolaFnData     *fn;
        VolaCFunc       cfunc;
        VolaObjData    *obj;
        VolaBufferData *buf;
    } as;
};

typedef struct VolaChunk VolaChunk;

/*
 * Host object type descriptor.
 * Registered once per type via vola_register_type().
 * Shared by all instances of that type.
 */
typedef struct {
    const char *name;
    VolaCFunc    method;     /* method(S, argc, argv) — argv[0] is the object */
} VolaObjMethod;

typedef void (*VolaObjFinalizer)(void *data);

struct VolaObjType {
    const char   *name;       /* type name, e.g. "System", "Node" */
    VolaObjMethod *methods;    /* NULL-terminated array */
    int           n_methods;

    /* Operator overloads (any can be NULL) */
    VolaCFunc op_add;          /* a + b */
    VolaCFunc op_sub;          /* a - b */
    VolaCFunc op_mul;          /* a * b */
    VolaCFunc op_div;          /* a / b */
    VolaCFunc op_neg;          /* -a   (unary) */
    VolaCFunc op_not;          /* ~a   (unary, complement) */

    /* tostring: optional, for print/interpolation */
    VolaCFunc tostring;

    /* destroy: optional, called when the object wrapper is collected/destroyed.
     * Finalizers must not call back into Vola. */
    VolaObjFinalizer destroy;
};

/* ── Lifecycle ──────────────────────────────────────────── */
VolaState   *vola_create(const VolaAllocator *allocator); /* NULL = libc malloc */
void        vola_destroy(VolaState *S);

/* ── Execution ──────────────────────────────────────────── */
int         vola_exec(VolaState *S, const char *source);
int         vola_exec_file(VolaState *S, const char *path);

/* Execution budget: the maximum number of bytecode instructions the
 * interpreter may execute per vola_exec()/vola_exec_file() call. 0 (default)
 * = unlimited. When exceeded, execution aborts and vola_get_error() reports
 * it. This bounds runaway loops in buggy or untrusted input decks. It does
 * NOT limit @jit kernels — those are native function pointers run by the host.
 * To bound memory, supply an allocator (see vola_create) that returns NULL
 * past your ceiling; the engine reports out-of-memory and aborts cleanly. */
void        vola_set_op_limit(VolaState *S, uint64_t max_ops);

/* ── Error handling ─────────────────────────────────────── */
const char *vola_get_error(VolaState *S);

/* Raise an error from a host C function. Sets the error state and aborts
 * script execution as soon as the function returns; the message is then
 * available via vola_get_error(). Returns vola_null() so a callback can do:
 *     if (argc != 2) return vola_set_error(S, "f(x, y) expects 2 args");
 * Only the first error in a run is kept (matching the interpreter). */
VolaVal      vola_set_error(VolaState *S, const char *fmt, ...);

/* ── Host API: register C functions ─────────────────────── */
void        vola_register(VolaState *S, const char *name, VolaCFunc fn);

/* ── Host API: get/set globals ──────────────────────────── */
VolaVal      vola_get_global(VolaState *S, const char *name);
void        vola_set_global(VolaState *S, const char *name, VolaVal val);
VolaVal      vola_get_path(VolaState *S, const char *path);

/* ── Value constructors ─────────────────────────────────── */
VolaVal      vola_null(void);
VolaVal      vola_bool(bool b);
VolaVal      vola_i64(int64_t v);
VolaVal      vola_f64(double v);
VolaVal      vola_string(VolaState *S, const char *s, size_t len);

/* ── Host objects ───────────────────────────────────────── */
VolaVal      vola_object(VolaState *S, VolaObjType *type, void *data);
bool        vola_is_object(VolaVal v);
bool        vola_is_object_type(VolaVal v, VolaObjType *type);
void       *vola_object_data(VolaVal v);
VolaObjType *vola_object_type(VolaVal v);

/* ── Value access ───────────────────────────────────────── */
bool        vola_is_null(VolaVal v);
bool        vola_is_bool(VolaVal v);
bool        vola_is_i64(VolaVal v);
bool        vola_is_f64(VolaVal v);
bool        vola_is_string(VolaVal v);
bool        vola_is_list(VolaVal v);
bool        vola_is_map(VolaVal v);

bool        vola_as_bool(VolaVal v);
int64_t     vola_as_i64(VolaVal v);
double      vola_as_f64(VolaVal v);
double      vola_as_number(VolaVal v);
const char *vola_as_string(VolaVal v, size_t *len_out);

int         vola_list_len(VolaVal list);
VolaVal      vola_list_get(VolaVal list, int index);
void        vola_list_push(VolaVal list, VolaVal item);

int         vola_map_len(VolaVal map);
VolaVal      vola_map_get(VolaVal map, const char *key);
bool        vola_map_next(VolaVal map, uint32_t *cursor, VolaVal *key_out, VolaVal *value_out);

/* ── Build collections to return from host functions ────── */
/* Create fresh, GC-managed collections, then fill them with the calls below.
 * Returned values are rooted by the VM stack once you return them. */
VolaVal      vola_list_new(VolaState *S);
bool        vola_list_set(VolaVal list, int index, VolaVal val);  /* index must be in range */
VolaVal      vola_map_new(VolaState *S);
void        vola_map_set(VolaVal map, VolaState *S, const char *key, VolaVal val);

/* ── @jit: compile and retrieve function pointer ────────── */

/* JIT type tags (used by vola_register_jit) */
typedef enum {
    VOLA_TYPE_VOID, VOLA_TYPE_BOOL,
    VOLA_TYPE_I32, VOLA_TYPE_I64, VOLA_TYPE_F32, VOLA_TYPE_F64,
    VOLA_TYPE_PTR_F64, VOLA_TYPE_PTR_F32, VOLA_TYPE_PTR_I32, VOLA_TYPE_PTR_I64,
    VOLA_TYPE_PTR,
} VolaTypeTag;

int         vola_compile_jit(VolaState *S);
void       *vola_get_jit_fn(VolaState *S, const char *name);
void        vola_set_cache_dir(VolaState *S, const char *dir);

/* Compile all @jit functions to the cache WITHOUT loading them (no dlopen).
 * Use this to warm a shared cache before a parallel launch: run it once
 * (e.g. on rank 0, or offline on a login node), then every process calls
 * vola_compile_jit() — which finds the cached objects and only loads them,
 * so the compiler is not forked in every rank. Returns 0 on success.
 * See vola_set_cache_dir() to place the cache on a shared filesystem. */
int         vola_jit_precompile(VolaState *S);

/* Override the command used to build each @jit shared object. The template is
 * whitespace-separated; the tokens {out} and {src} are replaced with the
 * output library and the generated C source. NULL restores the default
 * ("cc -O2 -shared -fPIC -o {out} {src} -lm" on Unix). Set this when compute
 * nodes lack a default `cc`, or to use a specific toolchain (icx, Cray cc, …).
 * Note: paths in the template itself must not contain spaces. */
void        vola_set_jit_compiler(VolaState *S, const char *command);

/* Register a C function for both interpreter and @jit.
 * interp_fn: VolaCFunc wrapper for interpreter (also registered as global).
 * jit_fn:    native C function pointer for generated code (NULL = interp only).
 * ret_type, param_count, param_types: JIT signature (ignored if jit_fn is NULL). */
void        vola_register_jit(VolaState *S, const char *name, VolaCFunc interp_fn,
                             void *jit_fn, VolaTypeTag ret_type, int param_count,
                             const VolaTypeTag *param_types);

/* ── Typed numeric buffers ──────────────────────────────── */
/* A buffer is a flat, contiguous, GC-managed C array of a single numeric
 * element type. Its backing store is a real `double*`/`int32_t*`/... so it
 * maps zero-copy onto a @jit `[f64]`/`[i32]`/... parameter: read the pointer
 * with vola_buffer_ptr() and pass it straight to a compiled kernel.
 *
 * elem_type must be one of VOLA_TYPE_F64, F32, I32, I64.
 * Scripts construct buffers with f64buf(n) / f32buf(n) / i32buf(n) / i64buf(n)
 * and index them with the usual b[i] syntax. */
VolaVal      vola_buffer_new(VolaState *S, VolaTypeTag elem_type, int len);
bool        vola_is_buffer(VolaVal v);
void       *vola_buffer_ptr(VolaVal v);          /* raw backing store, or NULL */
int         vola_buffer_len(VolaVal v);          /* element count, or 0 */
VolaTypeTag  vola_buffer_elem_type(VolaVal v);    /* VOLA_TYPE_VOID if not a buffer */

#ifdef __cplusplus
}
#endif

#endif /* VOLA_H */
