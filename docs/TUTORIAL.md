<!--
SPDX-FileCopyrightText: 2026 Giovanni MARIANO

SPDX-License-Identifier: MPL-2.0
-->

# Tutorial

This tutorial covers Vola from first script to embedding in a C project. Run scripts with:

```bash
build/vola script.vola
```

## 1. Basics

### Variables and Types

```vola
x = 42              # i64 (integer)
pi = 3.14159        # f64 (float)
name = "vola"        # string
ok = true           # bool
nothing = null      # null
```

No `local` or `var` keyword. Assignment creates or updates a variable.

### Arithmetic

```vola
a = 2 + 3 * 4       # 14 (standard precedence)
b = 10 / 3           # 3.333... (/ is always true division -> f64)
c = 10 // 3          # 3 (// is floor division -> i64)
d = 1 + 2.5          # 3.5 (mixed promotes to float)
e = 17 % 5           # 2 (modulo)
```

### Strings

```vola
s = "hello" + " " + "world"    # concatenation
n = 42
s = "answer is " + n           # auto-coerce to string

# Escape sequences
tab = "col1\tcol2"
nl = "line1\nline2"

# String interpolation
name = "Vola"
print("hello ${name}")         # hello Vola
```

### Lists and Maps

```vola
nums = [1, 2, 3, 4, 5]
print(nums[0])          # 1
print(len(nums))        # 5
push(nums, 6)           # [1, 2, 3, 4, 5, 6]

config = { width: 512, height: 256, name: "test" }
print(config.width)     # 512
print(config["name"])   # test
```

## 2. Control Flow

### If / Else

```vola
if x > 0 {
  print("positive")
} else if x == 0 {
  print("zero")
} else {
  print("negative")
}

# If as expression
sign = if x > 0 { 1 } else { -1 }
```

### For Loops

```vola
# Range (exclusive end)
for i in 0..10 {
  print(i)       # 0, 1, 2, ... 9
}

# List iteration
for item in [10, 20, 30] {
  print(item)
}

# Map iteration
config = { a: 1, b: 2, c: 3 }
for key, value in config {
  print(key + " = " + value)
}
```

### While Loops

```vola
i = 0
while i < 10 {
  if i == 5 { break }
  if i % 2 == 0 { i += 1; continue }
  print(i)
  i += 1
}
```

### Compound Assignment

```vola
x = 0
x += 10     # x = x + 10
x -= 3      # x = x - 3
x *= 2      # x = x * 2
x /= 7      # x = x / 7
x %= 3      # x = x % 3
```

## 3. Functions

### Declaration and Calling

```vola
fn square(x) { x * x }           # implicit return (last expression)

fn factorial(n) {
  if n <= 1 { return 1 }         # explicit return
  n * factorial(n - 1)            # implicit return
}

print(square(5))       # 25
print(factorial(10))   # 3628800
```

### First-Class Functions

```vola
fn apply(f, x) { f(x) }
fn double(x) { x * 2 }

print(apply(double, 21))   # 42
```

### Closures

```vola
fn make_adder(n) {
  fn(x) { x + n }
}

add5 = make_adder(5)
print(add5(10))    # 15
```

### Named Arguments

When calling functions (especially host API functions), you can pass named arguments:

```vola
# Named args are packed into a map and passed as the last argument
sys.cell(region = fuel, material = 1, density = 10.97)
sys.render(width = 512, height = 512, eye = [25, 25, 15])

# Mix positional and named
f(42, width = 100, height = 200)
# f receives: argv[0] = 42, argv[1] = {width: 100, height: 200}
```

## 4. @jit — Compiled Functions

Functions annotated with `@jit` are compiled to native code via C codegen. They require explicit types and can be called from OpenMP parallel regions.

```vola
@jit
fn gaussian(x: f64, y: f64, sigma: f64) -> f64 {
  r2 = x * x + y * y
  exp(-r2 / (2.0 * sigma * sigma))
}

@jit
fn dot(a: [f64], b: [f64], n: i32) -> f64 {
  s = 0.0
  for i in 0..n {
    s += a[i] * b[i]
  }
  s
}
```

Available types: `f64`, `f32`, `i64`, `i32`, `bool`, `[f64]`, `[f32]`, `[i32]`, `[i64]`.

Available math functions in `@jit`: `exp`, `log`, `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `pow`, `fabs`, `fmin`, `fmax`, `floor`, `ceil`, `round`, `cbrt`, `log2`, `log10`.

The emitted C is cached in `.vola_cache/`. Recompilation only happens when the function source changes.

`@jit` uses true division only (`/`); the `//` floor-division operator is not available inside `@jit` — use `int(a / b)` for a truncated quotient.

## 5. Typed Buffers

A **buffer** is a flat, contiguous array of one numeric type (`f64`, `f32`, `i32`, `i64`). Unlike a list — which holds boxed, dynamically-typed values — a buffer's storage is a real C array, so it can be handed to a `@jit` kernel (and to host C code) with no copying or conversion. Buffers are the bridge between interpreted input data and compiled kernels.

Construct one with `f64buf(n)` / `f32buf(n)` / `i32buf(n)` / `i64buf(n)`, then index it like a list:

```vola
xs = f64buf(5)
for i in 0..5 { xs[i] = (i + 1) * 0.5 }

print(xs)            # f64[0.5, 1, 1.5, 2, 2.5]
print(len(xs))       # 5   (also xs.length)
print(type(xs))      # "f64buf"
```

Elements read back as `f64` (for `f64`/`f32` buffers) or `i64` (for `i32`/`i64` buffers); stores convert to the element type. Buffers are fixed-size and garbage-collected like any other value.

### bmap — run a kernel over a buffer in parallel

`bmap(buffer, "kernel")` applies a `@jit` kernel with signature `(f64) -> f64` to every element of an `f64` buffer, returning a new `f64` buffer:

```vola
@jit
fn attenuate(x: f64) -> f64 { exp(-x * x) }

samples = f64buf(1000)
for i in 0..1000 { samples[i] = -3.0 + 6.0 * i / 1000 }

weights = bmap(samples, "attenuate")   # out[i] = attenuate(samples[i])
```

The kernel is named by string and compiled on demand. Inside the loop there is no VM and no GC — just a bare function pointer over two flat arrays — so it runs at native speed across threads when the library is built with OpenMP (`make USE_OPENMP=1`).

### Buffers and the host

The point of buffers is the zero-copy hand-off to C: the deck builds and fills a buffer, and the host reads its backing store directly — no marshaling loop.

```c
VolaVal sv = vola_get_global(S, "samples");
double *p  = vola_buffer_ptr(sv);   // the actual double[] — no copy
int     n  = vola_buffer_len(sv);
my_jit_kernel(p, n);                 // pass straight to a [f64] kernel
```

The kernel and the deck share the same memory, so writes from a compiled kernel are visible to the script afterward. See [`docs/API.md`](API.md#typed-buffers) for the full host API.

## 6. Embedding in C

### Minimal Example

```c
#include "vola.h"

int main(void) {
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 2 + 3");
    printf("x = %ld\n", vola_as_i64(vola_get_global(S, "x")));
    vola_destroy(S);
}
```

### Registering C Functions

```c
static VolaVal my_add(VolaState *S, int argc, VolaVal *argv) {
    return vola_f64(vola_as_number(argv[0]) + vola_as_number(argv[1]));
}

vola_register(S, "my_add", my_add);
vola_exec(S, "r = my_add(1.5, 2.5)");  // r = 4.0
```

### Reading Configuration

```vola
# config.vola
config = {
  flux: 1e13,
  temperature: 600.0,
  steps: [
    { time: 3.15e7, flux: 1e13 },
    { time: 3.15e7, flux: 0 },
  ]
}
```

```c
vola_exec_file(S, "config.vola");
double flux = vola_as_number(vola_get_path(S, "config.flux"));
double temp = vola_as_number(vola_get_path(S, "config.temperature"));
```

### Host Objects

Register C types with methods and operator overloading:

```c
static VolaVal sys_sphere(VolaState *S, int argc, VolaVal *argv) {
    System *sys = vola_object_data(argv[0]);  // argv[0] is the object
    double r = vola_as_number(argv[1]);
    Region *reg = create_sphere(sys, r);
    return vola_object(S, &region_type, reg);
}

static VolaObjMethod system_methods[] = {
    { "sphere", sys_sphere },
    { "cell",   sys_cell },
    { "render", sys_render },
};

static VolaObjType system_type = {
    .name = "System",
    .methods = system_methods,
    .n_methods = 3,
};

// Regions with operator overloading
static VolaObjType region_type = {
    .name = "Region",
    .op_mul = region_intersect,   // a * b
    .op_add = region_union,       // a + b
    .op_sub = region_difference,  // a - b
    .op_not = region_complement,  // ~a
};
```

Usage in Vola:

```vola
sys = create_system()
s1 = sys.sphere(5.0)
s2 = sys.sphere(10.0)

fuel = s1
shell = ~s1 * s2         # complement + intersection
outside = ~s2

sys.cell(region = fuel, material = 1, density = 10.97)
sys.cell(region = shell, material = 2, density = 1.0)
sys.cell(region = outside, material = 0)
```

### Using @jit from C

```c
vola_exec(S, "@jit\nfn source(x: f64, y: f64) -> f64 { exp(-(x*x + y*y)) }");
vola_compile_jit(S);

typedef double (*SourceFn)(double, double);
SourceFn fn = (SourceFn)vola_get_jit_fn(S, "source");

#pragma omp parallel for
for (int i = 0; i < N; i++)
    weight[i] = fn(x[i], y[i]);
```

### Parallel Map

```c
// Register a thread-safe C function
vola_register(S, "solve_one", my_solve_function);
```

```vola
# Run solve_one in parallel over all configs
configs = [config1, config2, config3, config4]
results = pmap(configs, solve_one)
```

## 7. Disassembler

View the generated bytecode:

```bash
build/vola --disasm script.vola
```

Output:

```
== script.vola (arity=0, upvalues=0) ==
0000  CONST        0 (10)
0003  SET_GLOBAL   26 ("x")
0006  POP
0007  GET_GLOBAL   26 ("x")
0010  CONST        1 (20)
0013  ADD
0014  SET_GLOBAL   27 ("y")
0017  POP
...
```

## 8. Built-in Functions

| Function | Description |
|----------|-------------|
| `print(args...)` | Print values separated by spaces, followed by newline |
| `len(x)` | Length of a list, string, or buffer |
| `push(list, item)` | Append item to list, returns list |
| `type(x)` | Type name as string: `"i64"`, `"f64"`, `"string"`, `"list"`, `"map"`, `"f64buf"`, `"fn"`, etc. |
| `f64buf(n)` / `f32buf(n)` / `i32buf(n)` / `i64buf(n)` | Create a typed numeric buffer of length `n` |
| `pmap(list, fn)` | Parallel map: call C function `fn` for each list element using OpenMP |
| `bmap(buffer, "kernel")` | Parallel map: apply a `(f64) -> f64` `@jit` kernel over an `f64` buffer |

### Math Functions

All standard C math functions are available: `exp`, `log`, `log2`, `log10`, `sqrt`, `cbrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `pow`, `fabs`, `fmin`, `fmax`, `floor`, `ceil`, `round`.

Constants: `PI` (3.14159...), `E` (2.71828...).
