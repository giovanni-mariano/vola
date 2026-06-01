<!--
SPDX-FileCopyrightText: 2026 Giovanni MARIANO

SPDX-License-Identifier: MPL-2.0
-->

# Concepts

This document explains the design philosophy and key concepts behind Vola.

## Two Modes, One Language

Vola serves two purposes with one syntax:

**Interpreted mode** handles configuration, orchestration, and setup. It runs in a bytecode VM at ~34x slower than C. Variables are dynamically typed. This is where you load data, set parameters, build geometry, and call host APIs.

**Compiled mode** (`@jit`) handles hot-path computation. Functions annotated with `@jit` are compiled to native code via C codegen and can be called from OpenMP parallel regions. Types are explicit. This is where you define source distributions, weight functions, and scoring filters.

The transition between the two is seamless — they live in the same file, share the same syntax, and the host C code decides which to call.

## Values

| Kind | Example | Size | Heap? |
|------|---------|------|-------|
| null | `null` | 0 | no |
| bool | `true`, `false` | 1 bit | no |
| i64 | `42`, `-1`, `1000000` | 8 bytes | no |
| f64 | `3.14`, `1e13`, `2.5e-3` | 8 bytes | no |
| string | `"hello"`, `"${x}"` | varies | yes |
| list | `[1, 2, 3]` | varies | yes |
| map | `{ key: value }` | varies | yes |
| buffer | `f64buf(n)`, `i32buf(n)` | varies | yes |
| function | `fn(x) { x * x }` | pointer | yes |
| cfunc | registered C function | pointer | no |
| object | host-created object | pointer | yes (wrapper) |

Scalars (null, bool, i64, f64, cfunc) are passed by value — no heap allocation. Heap types (string, list, map, buffer, function, object) are garbage collected.

A **buffer** is a flat, contiguous, typed numeric array (`f64`/`f32`/`i32`/`i64`). Unlike a list of boxed values, its backing store is a real C array, so the host reads it zero-copy (`vola_buffer_ptr`) and passes it straight to a `@jit` `[f64]`/`[i32]`/… kernel. This is the bridge between interpreted input data and compiled kernels.

## Scoping

- **Globals**: all top-level assignments create globals. Globals persist across `vola_exec()` calls.
- **Locals**: function parameters and for-loop variables are locals. They live on the VM stack and are resolved to slot indices at compile time (no hash table lookup).
- **Closures**: inner functions capture outer variables by value at creation time.

There is no `local` keyword. Inside a function, the compiler resolves names as: local → upvalue → global.

## Host Objects

Host objects are the bridge between Vola scripts and C code. A `VolaObjType` descriptor defines:
- **Methods**: named C functions callable with `obj.method(args)` syntax
- **Operators**: `+`, `-`, `*`, `/`, unary `-`, `~` — for domain-specific algebra (CSG booleans, vector math)
- **tostring**: optional custom string representation

The host owns the data. Vola only holds a typed pointer. The GC tracks the wrapper object but does not manage the C data's lifetime.

## Named Arguments

Named arguments use `=` syntax inside function calls:

```vola
sys.cell(region = fuel, material = 1, density = 10.97)
```

The parser collects `name = value` pairs and packs them into a map, passed as the last argument. The host C function unpacks the map to read named fields. This is how Lua's `sys:cell{id=1, ...}` pattern works in Vola, but with cleaner syntax.

Maps use `:` for literals, `=` for named args:
```vola
config = { width: 512 }              # map literal (data)
sys.render(width = 512, height = 256) # named args (call)
```

## @jit Type System

`@jit` functions operate in a restricted, statically typed subset of Vola:

- Parameters and return type must be annotated
- Only numeric types and arrays: `f64`, `f32`, `i64`, `i32`, `bool`, `[f64]`, etc.
- Only pure computation: no strings, no maps, no host objects, no closures
- Math functions (`exp`, `sin`, `sqrt`, etc.) are whitelisted and map directly to C

The emitter produces C code that is compiled with `cc -O2 -shared -fPIC`. Array parameters emit `restrict` pointers for auto-vectorization. Loop counter types match range bounds to avoid type mismatches.

## Parallel Execution

Vola supports two forms of parallelism:

1. **@jit + OpenMP**: compiled functions are bare function pointers. The host calls them from `#pragma omp parallel for`. No VM state, no GC, no locks.

2. **pmap**: `pmap(list, cfunc)` calls a C function for each list element in parallel. The C function must be thread-safe (no GC allocation). Results are collected in order.

3. **bmap**: `bmap(buffer, "kernel")` applies a `(f64) -> f64` `@jit` kernel element-wise over an `f64` buffer into a new `f64` buffer, in parallel. The parallel region is pure C — a bare function pointer over flat arrays, no GC, no VM, no locks.

The Vola VM itself is single-threaded. Parallelism happens in C code that doesn't touch the VM.

## Garbage Collection

Mark-and-sweep, stop-the-world. Runs when the allocation count exceeds a dynamic threshold (starts at 256, doubles after each collection).

Root set: global variable table + VM value stack + active chunk constants + temp roots. No manual retain/release, no reference counting. Host objects may set an optional `destroy` finalizer (called when the wrapper is collected) to release host-owned data; finalizers must not call back into Vola.

## @jit Caching

Compiled `.so`/`.dll` files are cached in `.vola_cache/` by content hash. The hash includes a version constant so emitter changes invalidate stale caches. Recompilation only happens when the emitted C code changes.
