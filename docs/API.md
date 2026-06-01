<!--
SPDX-FileCopyrightText: 2026 Giovanni MARIANO

SPDX-License-Identifier: MPL-2.0
-->

# C API Reference

All public functions are declared in `include/vola.h`. Link with `-lvola -ldl -lm`.

## Lifecycle

```c
VolaState *vola_create(const VolaAllocator *allocator); // NULL = libc malloc
void      vola_destroy(VolaState *S);                   // Destroy state, free all resources
```

Pass `NULL` for the default libc allocator. `vola_create` returns `NULL`
if the initial state allocation fails. Later allocation failures are reported
through `vola_get_error(S)` as `out of memory`.

```c
typedef struct {
    VolaMallocFn  malloc_fn;
    VolaReallocFn realloc_fn;
    VolaFreeFn    free_fn;
    void         *userdata;
} VolaAllocator;
```

## Execution

```c
int  vola_exec(VolaState *S, const char *source);   // Execute source string. Returns 0 on success.
int  vola_exec_file(VolaState *S, const char *path); // Execute a .vola file. Returns 0 on success.
const char *vola_get_error(VolaState *S);            // Last error message, or NULL.

void vola_set_op_limit(VolaState *S, uint64_t max_ops); // 0 = unlimited (default)
```

Globals persist across `vola_exec()` calls. The arena (AST memory) is freed between calls.

`vola_set_op_limit` caps the number of interpreter instructions executed **per
`vola_exec()`/`vola_exec_file()` call**; when exceeded the run aborts with an
error. Use it to bound runaway loops in buggy or untrusted input decks. It does
not limit `@jit` kernels (those are native function pointers run by the host).
To bound memory, supply an allocator that returns `NULL` past your ceiling — the
engine reports out-of-memory and aborts cleanly.

## Host Functions

```c
void vola_register(VolaState *S, const char *name, VolaCFunc fn);
```

Register a C function callable from Vola. Signature:

```c
typedef VolaVal (*VolaCFunc)(VolaState *S, int argc, VolaVal *argv);
```

`argc` is the number of arguments. `argv[0..argc-1]` are the arguments. Return a `VolaVal`.

To reject bad input, raise an error instead of returning a value:

```c
VolaVal vola_set_error(VolaState *S, const char *fmt, ...);
```

It sets the error state and aborts the script as soon as the callback returns;
the message is then available via `vola_get_error()`. It returns `vola_null()`,
so you can write the guard inline:

```c
static VolaVal query_cell(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 1) return vola_set_error(S, "query_cell(id) expects 1 arg, got %d", argc);
    ...
}
```

See [`examples/embed/bindings.c`](../examples/embed/bindings.c) for a full host-binding pattern.

## Global Variables

```c
VolaVal vola_get_global(VolaState *S, const char *name);
void   vola_set_global(VolaState *S, const char *name, VolaVal val);
VolaVal vola_get_path(VolaState *S, const char *path); // "config.physics.flux"
```

## Value Constructors

```c
VolaVal vola_null(void);
VolaVal vola_bool(bool b);
VolaVal vola_i64(int64_t v);
VolaVal vola_f64(double v);
VolaVal vola_string(VolaState *S, const char *s, size_t len);
```

## Value Access

```c
bool        vola_is_null(VolaVal v);
bool        vola_is_bool(VolaVal v);
bool        vola_is_i64(VolaVal v);
bool        vola_is_f64(VolaVal v);
bool        vola_is_string(VolaVal v);
bool        vola_is_list(VolaVal v);
bool        vola_is_map(VolaVal v);
bool        vola_is_buffer(VolaVal v);
bool        vola_is_object(VolaVal v);
bool        vola_is_object_type(VolaVal v, VolaObjType *type);

bool        vola_as_bool(VolaVal v);
int64_t     vola_as_i64(VolaVal v);
double      vola_as_f64(VolaVal v);
double      vola_as_number(VolaVal v);   // Works for both i64 and f64
const char *vola_as_string(VolaVal v, size_t *len_out);

int         vola_list_len(VolaVal list);
VolaVal      vola_list_get(VolaVal list, int index);
void        vola_list_push(VolaVal list, VolaVal item);

int         vola_map_len(VolaVal map);
VolaVal      vola_map_get(VolaVal map, const char *key);
bool        vola_map_next(VolaVal map, uint32_t *cursor, VolaVal *key_out, VolaVal *value_out);
```

### Building collections to return

To hand structured data back to a script, create a fresh list or map and fill it:

```c
VolaVal vola_list_new(VolaState *S);
bool    vola_list_set(VolaVal list, int index, VolaVal val);  // index must be in range
VolaVal vola_map_new(VolaState *S);
void    vola_map_set(VolaVal map, VolaState *S, const char *key, VolaVal val);
```

`vola_list_push` (above) appends; `vola_list_set` overwrites an existing slot. The
returned collections are GC-managed and become rooted once you return them.

```c
VolaVal neighbors = vola_list_new(S);
vola_list_push(neighbors, vola_i64(1));
vola_list_push(neighbors, vola_i64(2));

VolaVal result = vola_map_new(S);
vola_map_set(result, S, "material", vola_string(S, "UO2", 3));
vola_map_set(result, S, "neighbors", neighbors);
return result;   // script sees { material: "UO2", neighbors: [1, 2] }
```

## Typed Buffers

A buffer is a flat, contiguous, GC-managed array of one numeric element type
(`f64`/`f32`/`i32`/`i64`). Its backing store is a real `double*`/`int32_t*`/…,
so it maps **zero-copy** onto a `@jit` `[f64]`/`[i32]`/… parameter — no
marshaling.

```c
VolaVal      vola_buffer_new(VolaState *S, VolaTypeTag elem_type, int len);
bool         vola_is_buffer(VolaVal v);
void        *vola_buffer_ptr(VolaVal v);        // raw backing store, or NULL
int          vola_buffer_len(VolaVal v);        // element count, or 0
VolaTypeTag  vola_buffer_elem_type(VolaVal v);  // VOLA_TYPE_VOID if not a buffer
```

Scripts construct buffers with `f64buf(n)` / `f32buf(n)` / `i32buf(n)` /
`i64buf(n)`, index them with `b[i]`, and query length with `len(b)` or
`b.length`. The host reads the backing store directly and hands it to a kernel:

```c
VolaVal sv = vola_get_global(S, "state");      // built/filled in the deck
double *p  = vola_buffer_ptr(sv);              // no copy
int     n  = vola_buffer_len(sv);
sum = my_jit_kernel(p, n);                     // pass straight to a [f64] kernel
```

The kernel and the deck share the same memory, so writes from a compiled kernel
are visible to the script. `bmap(buffer, "kernel")` (script side) applies a
`(f64) -> f64` `@jit` kernel element-wise over an `f64` buffer in parallel,
returning a new `f64` buffer.

## Host Objects

```c
VolaVal      vola_object(VolaState *S, VolaObjType *type, void *data);
void       *vola_object_data(VolaVal v);     // Get the C pointer
VolaObjType *vola_object_type(VolaVal v);     // Get the type descriptor
```

### Type Descriptor

```c
typedef struct {
    const char   *name;       // "System", "Node", etc.
    VolaObjMethod *methods;    // Array of {name, cfunc} pairs
    int           n_methods;

    // Operator overloads (NULL = not supported)
    VolaCFunc op_add;          // a + b
    VolaCFunc op_sub;          // a - b
    VolaCFunc op_mul;          // a * b
    VolaCFunc op_div;          // a / b
    VolaCFunc op_neg;          // -a
    VolaCFunc op_not;          // ~a

    VolaCFunc tostring;        // Custom string representation
    VolaObjFinalizer destroy;  // Optional; receives object data at cleanup
} VolaObjType;

typedef struct {
    const char *name;         // Method name
    VolaCFunc    method;       // argv[0] = object, argv[1..] = args
} VolaObjMethod;
```

Finalizers must not call back into Vola. Use them only to release host-owned
data attached to the object wrapper.

## @jit Compilation

```c
int   vola_compile_jit(VolaState *S);                    // Compile all @jit functions, then load
void *vola_get_jit_fn(VolaState *S, const char *name);   // Get function pointer by name
void  vola_set_cache_dir(VolaState *S, const char *dir); // Set .so cache directory

int   vola_jit_precompile(VolaState *S);                 // Compile to cache WITHOUT loading
void  vola_set_jit_compiler(VolaState *S, const char *command); // Override compile command
```

Cast the `void*` to the appropriate function signature:

```c
typedef double (*GFn)(double, double, double);
GFn g = (GFn)vola_get_jit_fn(S, "gaussian");
double r = g(1.0, 2.0, 3.0);
```

`vola_compile_jit` is idempotent and cache-aware: objects already present in the
cache are loaded, not rebuilt. `vola_jit_precompile` builds the objects into the
cache **without** loading them — use it to warm a shared cache before a parallel
launch (e.g. on rank 0, or offline on a login node), then have every process
call `vola_compile_jit`. `vola_set_jit_compiler` overrides the build command; the
tokens `{out}` and `{src}` are replaced with the output library and generated C
(`NULL` restores the default `cc -O2 -shared -fPIC -o {out} {src} -lm`). See the
README's "Parallel Launch & the JIT Cache" section for MPI/HPC patterns.

## Named Arguments (Host Side)

When a Vola script calls `f(42, width = 100, height = 200)`, the host function receives:
- `argv[0]` = `42` (positional)
- `argv[1]` = `{width: 100, height: 200}` (map of named args)

To read named arguments from the map:

```c
static VolaVal my_func(VolaState *S, int argc, VolaVal *argv) {
    // Positional arg
    double x = vola_as_number(argv[0]);

    // Named args (last arg is a map)
    VolaVal opts = argv[argc - 1];
    if (vola_is_map(opts)) {
        VolaVal width = vola_map_get(opts, "width");
        VolaVal height = vola_map_get(opts, "height");

        uint32_t cursor = 0;
        VolaVal key, val;
        while (vola_map_next(opts, &cursor, &key, &val)) {
            const char *name = vola_as_string(key, NULL);
            // ... use key and val
        }
    }
    return vola_null();
}
```
