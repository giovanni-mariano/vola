<!--
SPDX-FileCopyrightText: 2026 Giovanni MARIANO

SPDX-License-Identifier: MPL-2.0
-->

# Vola — Small Fast Embeddable Programming Language

> A tiny, zero-dependency scripting language with JIT compilation for scientific codes.
> Embed it, script it, compile it — all from the same syntax.

**Vola** is an embeddable language designed for scientific simulation hosts (Monte Carlo transport, plasma physics, neutronics, CFD). It gives you two things in one package:

| Mode | What it does | Speed |
|------|-------------|-------|
| **Interpreted** (bytecode VM) | Configuration, geometry setup, orchestration | ~34× slower than C |
| **@jit** (compiled to native) | Hot-path physics kernels, source distributions | ~1× C speed |

The key trick: `@jit` functions compile to **bare C function pointers** with no VM state, no GC, and no locks. Call them from `#pragma omp parallel for` — OpenMP doesn't even know Vola exists.

**Version 0.1.0** — under active development. The API may change.

---

## Hello World

```vola
name = "Vola"
print("hello " + name)

fn factorial(n) {
  if n <= 1 { return 1 }
  n * factorial(n - 1)
}

print("10! =", factorial(10))
```

```bash
build/vola hello.vola
```

## The Big Idea: Script + JIT in One File

```vola
# ── Configuration (interpreted, once at startup) ──
n_particles = 100000
config = { domain: 10.0, sigma: 2.0 }

# ── Hot-path physics (compiled to native, called millions of times) ──
@jit
fn source(x: f64, y: f64, sigma: f64) -> f64 {
  r2 = x * x + y * y
  exp(-r2 / (2.0 * sigma * sigma))
}
```

The host C code loads this file once, reads `n_particles` and `config` from global variables, then gets a compiled function pointer for `source` — and calls it from an OpenMP loop with zero overhead:

```c
#include "vola.h"

int main(void) {
    VolaState *S = vola_create(NULL);

    vola_exec_file(S, "config.vola");       // run the interpreted part
    vola_compile_jit(S);                     // compile @jit functions

    typedef double (*SourceFn)(double, double, double);
    SourceFn src = (SourceFn)vola_get_jit_fn(S, "source");

    #pragma omp parallel for
    for (int i = 0; i < n_particles; i++)
        weight[i] = src(x[i], y[i], sigma);

    vola_destroy(S);
}
```

```bash
gcc -O2 -fopenmp -Iinclude main.c -Lbuild -lvola -ldl -lm
```

## Feature Overview

- **Bytecode VM** with 29 opcodes, fast enough for configuration and setup
- **@jit compilation** via C codegen + `cc -O2 -shared` with automatic caching
- **Host objects** with method dispatch and operator overloading (`*`, `+`, `-`, `~`)
- **Named arguments**: `sys.cell(region = fuel, material = 1, density = 10.97)`
- **Closures**: `fn make_adder(n) { fn(x) { x + n } }`
- **Typed numeric buffers**: `f64buf(n)`/`i32buf(n)` — flat C arrays the host reads zero-copy and passes straight to a `[f64]` kernel
- **Parallel map**: `pmap(configs, solve)` over a list, or `bmap(buf, "kernel")` to run a `@jit` kernel element-wise over a buffer
- **Mark-and-sweep GC** with value stack rooting, no manual memory management
- **Cross-platform**: Unix (fork + dlopen) and Windows (CreateProcess + LoadLibrary)
- **~4300 lines of C11** — two source files, no external dependencies beyond libc, libdl, and libm
- **String internment**, compound assignment, string interpolation
- **Lists and maps** for structured configuration data

## Embedding in C — Full Example (CSG Geometry)

Vola replaces Lua in particle transport codes. Host objects with operator overloading let you write CSG algebra directly in the script:

```vola
sys = create_system()

s1 = sys.sphere(0, 0, 0, 0.4)     # fuel pin
s2 = sys.cylinder_z(0, 0, 0.45)    # clad inner
s3 = sys.cylinder_z(0, 0, 0.5)     # clad outer
s4 = sys.sphere(0, 0, 0, 50.0)     # boundary

# Boolean CSG using operator overloading
fuel = s1
gap  = ~s1 * s2                     # complement + intersect
clad = ~s2 * s3
mod  = ~s3 * s4
outside = ~s4

sys.cell(fuel, 1, 10.97)            # UO2
sys.cell(gap, 0)                    # void
sys.cell(clad, 2, 6.55)             # Zircaloy
sys.cell(mod, 3, 1.0)               # water
sys.cell(outside, 0)
```

The `*`, `+`, `-`, and `~` operators dispatch to C functions that manipulate a region tree. The script is the input deck — no separate schema, no serialization.

See [`docs/TUTORIAL.md`](docs/TUTORIAL.md) for a guided walkthrough and [`examples/embed/csg.c`](examples/embed/csg.c) for the full host-side implementation.

## Language Quick Reference

```vola
# Types
x = 42              # i64
pi = 3.14           # f64
name = "vola"        # string
ok = true           # bool
items = [1, 2, 3]   # list
config = { width: 512, height: 256 }    # map

# Arithmetic: / is true division (f64), // is floor division (i64)
half = 7 / 2        # 3.5  (f64)
idx  = 7 // 2       # 3    (i64, floors toward -infinity)

# Functions
fn square(x) { x * x }                  # implicit return
fn fib(n) { if n < 2 { n } else { fib(n-1) + fib(n-2) } }

# Control flow
if x > 0 { print("positive") } else { print("non-positive") }
for i in 0..10 { print(i) }             # range (exclusive end)
for item in items { print(item) }
for k, v in config { print(k + " = " + v) }
while x > 0 { x -= 1 }

# Closures
fn make_adder(n) { fn(x) { x + n } }

# Named arguments — packed into a map, passed as last argument
sys.render(width = 512, height = 512, eye = [25, 25, 15])

# @jit — compiled to native via C codegen
@jit
fn gaussian(x: f64, y: f64, sigma: f64) -> f64 {
  r2 = x * x + y * y
  exp(-r2 / (2.0 * sigma * sigma))
}

# Built-in math: exp, log, sqrt, sin, cos, tan, asin, acos, atan, atan2,
#                pow, fabs, fmin, fmax, floor, ceil, round, cbrt, log2, log10
# Constants: PI, E
```

## @jit Type System

`@jit` functions use explicit types. Supported types:

| Vola type | C type | Notes |
|-----------|--------|-------|
| `f64` | `double` | |
| `f32` | `float` | |
| `i64` | `int64_t` | |
| `i32` | `int32_t` | |
| `bool` | `_Bool` | |
| `[f64]` | `double* restrict` | auto-vectorization |
| `[f32]` | `float* restrict` | |
| `[i32]` | `int32_t* restrict` | |
| `[i64]` | `int64_t* restrict` | |

The emitted C is clean and human-readable. Compiled `.so`/`.dll` files are cached by content hash in `.vola_cache/` — recompilation only happens when the function source changes.

## Safety & Resource Limits

**Trust model.** A `.vola` file is a *program*, not inert data. Interpreted code runs in the embedding process, and an `@jit` function causes the host's C compiler to be invoked and the resulting shared library to be `dlopen`'d. Treat input decks the way you would treat a Lua script or a shell snippet: **run only decks you trust.** There is no sandbox. If you accept decks from untrusted sources, vet them, and consider disabling `@jit` by simply not calling `vola_compile_jit()`.

**Execution budget.** To stop a runaway or malicious loop from hanging an unattended batch job, cap the number of interpreter instructions per run:

```c
vola_set_op_limit(S, 100000000);   /* 0 = unlimited (default) */
```

When the budget is exceeded, `vola_exec()` aborts and the message is available via `vola_get_error()`. The limit applies per `vola_exec()`/`vola_exec_file()` call and covers interpreted execution only — `@jit` kernels are native function pointers run by the host and are outside the VM.

**Memory ceiling.** Bound memory by supplying an allocator (see `vola_create`) that returns `NULL` once your ceiling is reached. The engine treats allocator failure as out-of-memory and aborts the run cleanly (no crash), with the error available via `vola_get_error()`. This also covers a single oversized allocation such as `f64buf(100000000)`.

## Parallel Launch & the JIT Cache (OpenMP / MPI)

`@jit` objects are cached by content hash in the cache directory and **published atomically** (temp file + `rename`/`MoveFileEx`). Many processes may therefore share one cache directory safely: a reader always sees either no file or a complete one — never a partial `.so`.

What you should still arrange is *who compiles*: with a cold cache, every process would otherwise fork its own compiler for the same kernel (a "compile storm"), and forking a compiler inside a live MPI rank is best avoided. The rule is **compile once in a single-threaded setup phase, then fan out.** Two patterns:

**1. One rank compiles, the rest load.** `vola_compile_jit()` is idempotent and cache-aware — if the object already exists it only loads it (no compiler fork):

```c
vola_exec_file(S, "sim.vola");
if (rank == 0) vola_jit_precompile(S);   // build the .so into the shared cache
MPI_Barrier(MPI_COMM_WORLD);
vola_compile_jit(S);                     // every rank: cache hit -> load only
```

**2. Warm the cache offline.** Compile on a login node before the job launches; every rank then just loads:

```bash
build/vola --precompile sim.vola        # self-contained scripts
```

For host-embedded scripts, give your host a precompile mode that calls `vola_jit_precompile()`.

**Shared filesystem.** Point the cache at a path visible to all ranks:

```c
vola_set_cache_dir(S, "/scratch/$USER/.vola_cache");
```

**No `cc` on compute nodes / non-GCC toolchains.** Override the compile command (the `{out}`/`{src}` tokens are substituted), or compile offline on the login node:

```c
vola_set_jit_compiler(S, "icx -O2 -shared -fPIC -o {out} {src} -lm");
```

The compiled kernel is just a function pointer, so calling it from `#pragma omp parallel for` needs no coordination at all — only the one-time *build* does.

## Building

```bash
make              # Build libvola.a + vola CLI
make test         # Run test suite (50+ tests)
make test_omp     # Run with OpenMP tests
make examples     # Run example scripts
make embed        # Build + run the C embedding example (with OpenMP)
make bench        # Performance benchmark: @jit vs pure C vs interpreted
make plasma       # Particle source sampler (ITER plasma, OpenMP)
make csg          # CSG geometry builder with operator overloading
make allocator    # Custom allocator with allocation tracking
make config       # Load simulation configuration from Vola
make host_object  # Vec3 host objects: methods, operators, finalizer
make multistate   # Multiple states + @jit with registered C externs
make bindings     # Host functions returning structured results + arg validation
make error_handling  # Error detection and recovery patterns
```

**Requirements:** C11 compiler (gcc or clang), `-ldl -lm`. No other dependencies.

## Performance

From `make bench` on a typical x86-64 machine:

```
Gaussian evaluation (1M points × 20 reps):
  Pure C:            442 ms
  Vola @jit:         445 ms     (1.01× C)
  Vola interpreted: ~15000 ms   (~34× C)

Dot product (100K elements × 500 reps):
  Pure C:            310 ms
  Vola @jit:         312 ms     (1.01× C)
```

The @jit path emits clean C, compiled with the same `-O2` as the host. The overhead is a one-time compilation — at runtime you get a bare function pointer indistinguishable from a hand-written C function.

## Project Structure

```
vola/
├── include/vola.h              Public C API (~200 lines)
├── src/vola.c                  Lexer, parser, compiler, VM, GC, API (~3200 lines)
├── src/vola_jit.c              @jit C codegen + compile + load (~850 lines)
├── cli/main.c                  CLI: REPL, file execution, disassembler (~100 lines)
├── tests/test_all.c            Test suite (50+ tests)
├── docs/
│   ├── TUTORIAL.md             Guided language introduction
│   ├── CONCEPTS.md             Design philosophy and key concepts
│   ├── ARCHITECTURE.md         Internals (VM, GC, @jit pipeline)
│   └── API.md                  C API reference
└── examples/
    ├── hello.vola              Basics
    ├── fibonacci.vola          Recursion and loops
    ├── gaussian_jit.vola       @jit example
    └── embed/                 Each host loads a .vola script (the user's input)
        ├── main.c              Full C embedding (OpenMP + @jit)
        ├── source.vola         Configuration + @jit source function
        ├── csg.c / csg.vola    Host objects with CSG operator overloading
        ├── bench.c             @jit vs C vs interpreted benchmark
        ├── plasma_host.c       Generic particle source sampler (OpenMP)
        ├── plasma.vola         ITER-like plasma neutron source
        ├── allocator.c / .vola Custom allocator with allocation tracking
        ├── error_handling.c    Error detection and recovery patterns
        ├── config.c / .vola    Loading simulation config from Vola scripts
        ├── host_object.c/.vola Vec3 type: methods, operators, finalizer
        ├── bindings.c / .vola  Host query returning maps/lists + vola_set_error
        └── multistate.c        Multiple independent states + @jit externs
```

## CLI

```bash
build/vola script.vola           # Run a script
build/vola                        # Interactive REPL
build/vola --disasm script.vola  # Show compiled bytecode
build/vola --version              # Print version
```

## Documentation

| Document | What it covers |
|----------|---------------|
| [`docs/TUTORIAL.md`](docs/TUTORIAL.md) | From first script to C embedding — a guided tutorial |
| [`docs/CONCEPTS.md`](docs/CONCEPTS.md) | Design philosophy, two-mode execution, host objects, GC |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | VM internals, bytecode, @jit pipeline, memory management |
| [`docs/API.md`](docs/API.md) | Complete C API reference |

## License

MPL-2.0 — see [`LICENSES/MPL-2.0.txt`](LICENSES/MPL-2.0.txt).
