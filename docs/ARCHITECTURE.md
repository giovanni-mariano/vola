<!--
SPDX-FileCopyrightText: 2026 Giovanni MARIANO

SPDX-License-Identifier: MPL-2.0
-->

# Architecture

This document explains how Vola works internally. Read this if you want to embed the language, contribute, or understand the design decisions.

## The Big Picture

Vola is a two-file library. `vola.c` contains the lexer, parser, bytecode compiler, VM, GC, and public API. `vola_jit.c` contains the `@jit` C code generation and platform-specific compilation. One `VolaState` holds everything: the global variable table, VM stack, call frames, GC object list, and JIT entries.

There is no global state. Two `VolaState` instances are completely independent. You can create multiple states and use them from different threads (one state per thread).

## Execution Pipeline

```
Source code
    │
    ▼
  Lexer          Tokenizes: numbers, strings, keywords, operators
    │
    ▼
  Parser         Recursive descent → AST (arena-allocated)
    │
    ├──────────── @jit functions: store source text for later C codegen
    │
    ▼
  Compiler       AST → bytecode chunk (opcodes + constant pool)
    │
    ▼
  VM             Stack-based interpreter, 29 opcodes
    │
    ▼
  Result         Global variables readable via vola_get_global()
```

For `@jit` functions, a separate pipeline runs when `vola_compile_jit()` is called:

```
Stored source text
    │
    ▼
  Re-parse       Using a temporary VolaState (no arena corruption)
    │
    ▼
  Type check     Forward type inference on AST
    │
    ▼
  C emitter      AST → clean C source with restrict, matched types, minimal parens
    │
    ▼
  Compile        fork/execvp cc -O2 -shared (Unix) or CreateProcess cl.exe (Windows)
    │
    ▼
  dlopen         Load .so/.dll, extract function pointer
    │
    ▼
  Function ptr   Bare C function pointer — callable from OpenMP
```

## Bytecode VM

### Opcodes (29)

| Category | Opcodes |
|----------|---------|
| Constants | `CONST`, `NULL`, `TRUE`, `FALSE` |
| Stack | `POP` |
| Variables | `GET_LOCAL`, `SET_LOCAL`, `GET_UPVALUE`, `GET_GLOBAL`, `SET_GLOBAL` |
| Arithmetic | `ADD`, `SUB`, `MUL`, `DIV`, `IDIV`, `MOD` |
| Comparison | `EQ`, `NEQ`, `LT`, `GT`, `LE`, `GE` |
| Unary | `NEGATE`, `NOT`, `BIT_NOT` |
| Control | `JUMP`, `JUMP_IF_FALSE`, `LOOP` |
| Functions | `CALL`, `METHOD_CALL`, `RETURN`, `CLOSURE` |
| Access | `GET_FIELD`, `GET_INDEX` |
| Constructors | `LIST`, `MAP`, `CONCAT` |

Each instruction is 1 byte opcode + 0-3 bytes operand. `CONST`, `GET_GLOBAL`, `SET_GLOBAL`, `GET_FIELD`, `METHOD_CALL`, `LIST`, `MAP`, `CLOSURE` take a 16-bit operand. `GET_LOCAL`, `SET_LOCAL`, `GET_UPVALUE`, `CALL`, `CONCAT` take an 8-bit operand. `JUMP`, `JUMP_IF_FALSE`, `LOOP` take a 16-bit offset.

### Stack Layout

The VM uses a flat value stack (`VolaState.vm_stack[2048]`). Each call frame has a `slots` pointer into the stack where its locals begin.

```
vm_stack:
[global_local_0][global_local_1]...[fn_arg_0][fn_arg_1][fn_local_0]...
^                                  ^
frame[0].slots                     frame[1].slots
```

Locals are stack slots resolved at compile time. No hash table lookups for local variables.

### Global Variables

Globals use a flat array (`VolaState.gvals[]`) indexed by compile-time slot numbers. The compiler calls `gval_ensure(name)` which assigns a sequential index to each unique global name. At runtime, `OP_GET_GLOBAL idx` reads `S->gvals[idx]` — a direct array access with no hashing.

Builtins (`print`, `sqrt`, `sin`, etc.) occupy the first ~25 slots. User globals start after them.

### Closures

Closures capture variables **by value** at creation time. When the compiler encounters an inner function referencing an outer local, it records an upvalue descriptor. At runtime, `OP_CLOSURE` copies the values from the enclosing frame's stack slots into a heap-allocated upvalue array.

This means mutations to a captured variable after the closure is created are not visible to the closure. This is simpler than Lua/Python's reference-based captures and sufficient for the configuration scripting use case.

## Memory Management

### Arena Allocator

AST nodes are allocated from a bump-pointer arena (`VolaArena`). The entire arena is freed in one shot at the end of `vola_exec()`. This eliminates per-node `free()` calls and fragmentation.

### Mark-and-Sweep GC

Heap-allocated values (strings, lists, maps, buffers, closures, host objects) are tracked via an intrusive linked list (`VolaGcObj`). The GC runs when the allocation count exceeds a dynamic threshold.

**Root set:**
- Global variable table (`S->gvals[]`)
- VM value stack (`vm_stack[0..vm_sp]`)
- Call frame chunk constants (string names used by opcodes)
- GC temp roots (for C API callbacks)

**Sweep:** Dead objects are freed. Strings have their `data` freed. Lists have their `items` array freed. Maps have their `entries` array freed. Buffers have their backing store freed. Closures have their `upvalues` array freed. Host objects (`GC_OBJECT`) call the type's optional `destroy` finalizer and then free the wrapper.

### String Interning

Short strings (≤ 64 chars) are deduplicated through a dedicated open-addressing hash table keyed on (hash, content). The table holds weak pointers to live string objects and is rebuilt from the survivors after every sweep, so lookups are O(1), interning never keeps a string alive, and entries never dangle. All strings cache their FNV-1a hash on creation.

## Host Objects

Host objects (`VAL_OBJECT`) wrap a C pointer + a type descriptor:

```c
VolaObjType system_type = {
    .name = "System",
    .methods = (VolaObjMethod[]){
        { "sphere", sys_sphere },
        { "cell",   sys_cell },
    },
    .n_methods = 2,
    .op_mul = region_intersect,  // a * b
    .op_add = region_union,      // a + b
    .op_not = region_complement, // ~a
};

VolaVal sys = vola_object(S, &system_type, my_system_ptr);
```

Method dispatch: `OP_METHOD_CALL` does a linear scan of the type's method array. Operator overloading: `OP_ADD`/`OP_MUL`/etc. check if either operand is `VAL_OBJECT` and dispatch to the type's operator function.

## @jit Compilation

### Type System

`@jit` functions require explicit type annotations on parameters and return type. Supported types:

| Vola type | C type |
|----------|--------|
| `f64` | `double` |
| `f32` | `float` |
| `i64` | `int64_t` |
| `i32` | `int32_t` |
| `bool` | `_Bool` |
| `[f64]` | `double* restrict` |
| `[i32]` | `int32_t* restrict` |

Array types emit `restrict` pointers for auto-vectorization.

### C Code Quality

The emitter produces clean, human-readable C:
- Precedence-aware parenthesization (no unnecessary parens)
- Loop counter types match range bound types (no `int64_t i` vs `int32_t n` mismatch)
- Plain integer literals (no `LL` suffix noise)
- `restrict` on all pointer parameters

### Caching

Emitted `.so`/`.dll` files are cached in `.vola_cache/` by content hash. A version constant is XOR'd into the hash so emitter changes invalidate stale caches.

## Named Arguments

Function calls support `name = value` syntax:

```vola
sys.cell(region = r, material = 1, density = 10.97)
```

The parser collects all `name = value` pairs after positional arguments and packs them into a `NODE_MAP`. The host C function receives the map as the last argument and unpacks it.

## Parallel Map

`pmap(list, cfunc)` calls a C function for each list element in parallel using OpenMP. The C function must be thread-safe (no GC allocation, no VM access). Results are collected in order.

```vola
results = pmap(configs, betty.solve_config)
```

This enables parameter sweeps, batch computations, and embarrassingly parallel workloads from a sequential-looking script.

For numeric arrays, `bmap(buffer, "kernel")` applies a `(f64) -> f64` `@jit` kernel element-wise over an `f64` buffer into a new `f64` buffer (`#pragma omp parallel for`). Because both the buffer backing store and the kernel are bare C — flat `double*` and a function pointer — the parallel region touches no GC and no VM state.
