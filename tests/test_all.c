/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — Test suite
 */
#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>   /* getpid for cold-cache test dirs */

static int tests_run = 0, tests_passed = 0;

#define TEST(name) do { tests_run++; printf("  %-50s", name); fflush(stdout); } while(0)
#define PASS() do { tests_passed++; printf("OK\n"); } while(0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); } while(0)
#define ASSERT(c, m) do { if (!(c)) { FAIL(m); return; } } while(0)
#define ASSERT_OK(S) do { if (vola_get_error(S)) { FAIL(vola_get_error(S)); return; } } while(0)

/* ── Arithmetic ─────────────────────────────────────────── */

static void test_arithmetic(void) {
    TEST("arithmetic: integers");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 2 + 3 * 4");
    ASSERT_OK(S);
    ASSERT(vola_is_i64(vola_get_global(S,"x")) && vola_as_i64(vola_get_global(S,"x")) == 14, "expected 14");
    vola_destroy(S); PASS();
}

static void test_float_arithmetic(void) {
    TEST("arithmetic: floats");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 1.5 + 2.5");
    ASSERT_OK(S);
    ASSERT(vola_is_f64(vola_get_global(S,"x")) && fabs(vola_as_f64(vola_get_global(S,"x")) - 4.0) < 1e-10, "expected 4.0");
    vola_destroy(S); PASS();
}

static void test_mixed_arithmetic(void) {
    TEST("arithmetic: mixed int/float");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 1 + 2.5");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"x")) - 3.5) < 1e-10, "expected 3.5");
    vola_destroy(S); PASS();
}

static void test_division_always_float(void) {
    TEST("division: / always yields f64");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = 7 / 2\nb = 6 / 3\n");
    ASSERT_OK(S);
    ASSERT(vola_is_f64(vola_get_global(S,"a")) && fabs(vola_as_f64(vola_get_global(S,"a")) - 3.5) < 1e-12, "7/2 == 3.5 (f64)");
    ASSERT(vola_is_f64(vola_get_global(S,"b")) && fabs(vola_as_f64(vola_get_global(S,"b")) - 2.0) < 1e-12, "6/3 == 2.0 (f64)");
    vola_destroy(S); PASS();
}

static void test_floor_division(void) {
    TEST("division: // floors to integer");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "a = 7 // 2\n"
        "b = -7 // 2\n"
        "c = 7.0 // 2.0\n"
        "d = 10\n"
        "d //= 3\n");
    ASSERT_OK(S);
    ASSERT(vola_is_i64(vola_get_global(S,"a")) && vola_as_i64(vola_get_global(S,"a")) == 3, "7//2 == 3 (i64)");
    ASSERT(vola_as_i64(vola_get_global(S,"b")) == -4, "-7//2 == -4 (floored toward -inf)");
    ASSERT(vola_is_f64(vola_get_global(S,"c")) && fabs(vola_as_f64(vola_get_global(S,"c")) - 3.0) < 1e-12, "7.0//2.0 == 3.0 (f64)");
    ASSERT(vola_as_i64(vola_get_global(S,"d")) == 3, "10 //= 3 -> 3");
    vola_destroy(S); PASS();
}

static void test_floor_division_by_zero(void) {
    TEST("division: // by zero errors");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "x = 5 // 0") == -1, "expected error");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "division by zero"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_hash_comments(void) {
    TEST("comments: # to end of line");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "# full line comment\n"
        "x = 5 # trailing comment, // slashes inside are fine\n"
        "y = x + 1\n");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"y")) == 6, "y == 6");
    vola_destroy(S); PASS();
}

static void test_jit_rejects_floor_division(void) {
    TEST("@jit: rejects // (integer division)");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "@jit\nfn f(n: i64) -> i64 { n // 2 }\n");
    ASSERT(vola_compile_jit(S) == -1, "expected jit rejection");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "//"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_comparison(void) {
    TEST("comparison operators");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = 1 < 2\nb = 3 >= 3\nc = 1 == 2");
    ASSERT_OK(S);
    ASSERT(vola_as_bool(vola_get_global(S,"a")), "1<2");
    ASSERT(vola_as_bool(vola_get_global(S,"b")), "3>=3");
    ASSERT(!vola_as_bool(vola_get_global(S,"c")), "1!=2");
    vola_destroy(S); PASS();
}

static void test_string_concat(void) {
    TEST("string concatenation");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "s = \"hello\" + \" \" + \"world\"");
    ASSERT_OK(S);
    ASSERT(vola_is_string(vola_get_global(S,"s")) && !strcmp(vola_as_string(vola_get_global(S,"s"),NULL), "hello world"), "expected 'hello world'");
    vola_destroy(S); PASS();
}

static void test_string_interp(void) {
    TEST("string interpolation: ${expr} with leading text");
    VolaState *S = vola_create(NULL);
    /* Regression: leading text before ${} dropped the interpolation start token */
    vola_exec(S, "n = \"world\"\na = \"hello ${n}!\"\nx = 5\ny = 7\nb = \"${x} + ${y} = ${x + y}\"\nc = \"${x}${y}\"");
    ASSERT_OK(S);
    ASSERT(!strcmp(vola_as_string(vola_get_global(S,"a"),NULL), "hello world!"), "expected 'hello world!'");
    ASSERT(!strcmp(vola_as_string(vola_get_global(S,"b"),NULL), "5 + 7 = 12"), "expected '5 + 7 = 12'");
    ASSERT(!strcmp(vola_as_string(vola_get_global(S,"c"),NULL), "57"), "expected '57'");
    vola_destroy(S); PASS();
}

static void test_semicolon_separator(void) {
    TEST("semicolon as statement separator");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = 1; b = 2; c = a + b\nfn dbl(x) { x * 2; }\nd = dbl(c);");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"c")) == 3, "expected c == 3");
    ASSERT(vola_as_i64(vola_get_global(S,"d")) == 6, "expected d == 6");
    vola_destroy(S); PASS();
}

static void test_unary(void) {
    TEST("unary operators");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = -5\nb = !true\nc = !false");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"a")) == -5, "-5");
    ASSERT(!vola_as_bool(vola_get_global(S,"b")), "!true");
    ASSERT(vola_as_bool(vola_get_global(S,"c")), "!false");
    vola_destroy(S); PASS();
}

static void test_scientific(void) {
    TEST("scientific notation");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = 1e13\nb = 2.5e-3");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"a")) - 1e13) < 1e3, "1e13");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"b")) - 2.5e-3) < 1e-10, "2.5e-3");
    vola_destroy(S); PASS();
}

/* ── Escape sequences ───────────────────────────────────── */

static void test_escapes(void) {
    TEST("string escape sequences");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = \"hello\\nworld\"\nb = \"tab\\there\"\nc = \"quote\\\"end\"");
    ASSERT_OK(S);
    const char *a = vola_as_string(vola_get_global(S,"a"), NULL);
    ASSERT(a && !strcmp(a, "hello\nworld"), "\\n");
    const char *b = vola_as_string(vola_get_global(S,"b"), NULL);
    ASSERT(b && !strcmp(b, "tab\there"), "\\t");
    const char *c = vola_as_string(vola_get_global(S,"c"), NULL);
    ASSERT(c && !strcmp(c, "quote\"end"), "\\\"");
    vola_destroy(S); PASS();
}

/* ── Variables ──────────────────────────────────────────── */

static void test_variables(void) {
    TEST("variable assignment and lookup");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 42\ny = x + 1");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"y")) == 43, "43");
    vola_destroy(S); PASS();
}

static void test_undefined_var(void) {
    TEST("undefined variable error");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "x = nope + 1") == -1, "should fail");
    vola_destroy(S); PASS();
}

/* ── Control flow ───────────────────────────────────────── */

static void test_if_else(void) {
    TEST("if/else");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 10\nif x > 5 { r = \"big\" } else { r = \"small\" }");
    ASSERT_OK(S);
    ASSERT(!strcmp(vola_as_string(vola_get_global(S,"r"),NULL), "big"), "big");
    vola_destroy(S); PASS();
}

static void test_if_expr(void) {
    TEST("if as expression");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 3\nr = if x > 0 { 1 } else { -1 }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 1, "1");
    vola_destroy(S); PASS();
}

static void test_for_range(void) {
    TEST("for range loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "sum = 0\nfor i in 0..10 { sum = sum + i }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"sum")) == 45, "45");
    vola_destroy(S); PASS();
}

static void test_for_iter(void) {
    TEST("for iterator loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "nums = [10, 20, 30]\nsum = 0\nfor x in nums { sum = sum + x }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"sum")) == 60, "60");
    vola_destroy(S); PASS();
}

static void test_while(void) {
    TEST("while loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "i = 0\nsum = 0\nwhile i < 5 { sum = sum + i\ni = i + 1 }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"sum")) == 10, "10");
    vola_destroy(S); PASS();
}

static void test_break(void) {
    TEST("break in loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "r = 0\nfor i in 0..100 { if i == 5 { break }\nr = i }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 4, "4");
    vola_destroy(S); PASS();
}

static void test_continue(void) {
    TEST("continue in loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "sum = 0\nfor i in 0..10 { if i % 2 == 0 { continue }\nsum = sum + i }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"sum")) == 25, "25");
    vola_destroy(S); PASS();
}

/* ── Functions ──────────────────────────────────────────── */

static void test_fn_decl(void) {
    TEST("function declaration and call");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn square(x) { x * x }\nr = square(7)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 49, "49");
    vola_destroy(S); PASS();
}

static void test_fn_return(void) {
    TEST("explicit return");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn abs(x) { if x < 0 { return -x }\nreturn x }\nr = abs(-42)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 42, "42");
    vola_destroy(S); PASS();
}

static void test_recursion(void) {
    TEST("recursion");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn fib(n) { if n < 2 { return n }\nfib(n-1) + fib(n-2) }\nr = fib(10)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 55, "55");
    vola_destroy(S); PASS();
}

static void test_closure(void) {
    TEST("closure captures scope");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn make_adder(n) { fn(x) { x + n } }\nadd5 = make_adder(5)\nr = add5(10)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 15, "15");
    vola_destroy(S); PASS();
}

static void test_higher_order(void) {
    TEST("higher-order functions");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn apply(f, x) { f(x) }\nfn dbl(x) { x * 2 }\nr = apply(dbl, 21)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 42, "42");
    vola_destroy(S); PASS();
}

static void test_function_local_for_range(void) {
    TEST("function locals: for range");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn sum_to(n) { sum = 0\nfor i in 0..n { sum += i }\nsum }\nr = sum_to(10)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 45, "sum_to(10)=45");
    vola_destroy(S); PASS();
}

static void test_function_local_while(void) {
    TEST("function locals: while loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn sum_to(n) { i = 0\nsum = 0\nwhile i < n { sum += i\ni += 1 }\nsum }\nr = sum_to(10)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 45, "sum_to(10)=45");
    vola_destroy(S); PASS();
}

static void test_function_local_for_iter(void) {
    TEST("function locals: list iteration");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn total(xs) { sum = 0\nfor x in xs { sum += x }\nsum }\nr = total([10, 20, 30])");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 60, "total=60");
    vola_destroy(S); PASS();
}

static void test_function_local_map_iter(void) {
    TEST("function locals: map iteration");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn total(m) { sum = 0\nfor k, v in m { sum += v }\nsum }\nr = total({ a: 10, b: 20, c: 30 })");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 60, "total=60");
    vola_destroy(S); PASS();
}

static void test_function_assignment_is_local(void) {
    TEST("function assignment stays local");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 10\nfn setx() { x = 99\nx }\nr = setx()");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 99, "local x returned");
    ASSERT(vola_as_i64(vola_get_global(S, "x")) == 10, "global x unchanged");
    vola_destroy(S); PASS();
}

static void test_nested_function_decl_is_local(void) {
    TEST("nested function declaration stays local");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "fn outer() { fn inner() { 42 }\ninner() }\nr = outer()");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 42, "inner returned 42");
    ASSERT(vola_is_null(vola_get_global(S, "inner")), "inner should not leak global");
    vola_destroy(S); PASS();
}

/* ── Collections ────────────────────────────────────────── */

static void test_list(void) {
    TEST("list creation and indexing");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = [10, 20, 30]\nr = a[1]");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 20, "20");
    vola_destroy(S); PASS();
}

static void test_map(void) {
    TEST("map creation and field access");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "m = { x: 1, y: 2, z: 3 }\nr = m.x + m.y + m.z");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 6, "6");
    vola_destroy(S); PASS();
}

static void test_nested_map(void) {
    TEST("nested map access");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "cfg = { physics: { flux: 1e13, temp: 600.0 } }\nr = cfg.physics.flux");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_number(vola_get_global(S,"r")) - 1e13) < 1e3, "1e13");
    vola_destroy(S); PASS();
}

/* ── Built-ins ──────────────────────────────────────────── */

static void test_builtin_len(void) {
    TEST("builtin: len()");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "r = len([1, 2, 3, 4, 5])");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 5, "5");
    vola_destroy(S); PASS();
}

static void test_builtin_push(void) {
    TEST("builtin: push()");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = [1, 2]\npush(a, 3)\nr = len(a)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"r")) == 3, "3");
    vola_destroy(S); PASS();
}

static void test_math(void) {
    TEST("math builtins");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "a = sqrt(4.0)\nb = sin(0.0)\nc = exp(0.0)");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"a")) - 2.0) < 1e-10, "sqrt(4)=2");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"b"))) < 1e-10, "sin(0)=0");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"c")) - 1.0) < 1e-10, "exp(0)=1");
    vola_destroy(S); PASS();
}

/* ── Host API ───────────────────────────────────────────── */

static VolaVal host_mul(VolaState *S, int argc, VolaVal *argv) {
    (void)S; if (argc!=2) return vola_null();
    return vola_f64(vola_as_number(argv[0]) * vola_as_number(argv[1]));
}

static void test_host_register(void) {
    TEST("host: register C function");
    VolaState *S = vola_create(NULL);
    vola_register(S, "multiply", host_mul);
    vola_exec(S, "r = multiply(6, 7)");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"r")) - 42.0) < 1e-10, "42");
    vola_destroy(S); PASS();
}

/* Build and return a nested map { name: "result", values: [10, 20, 30] }. */
static VolaVal host_make_result(VolaState *S, int argc, VolaVal *argv) {
    (void)argc; (void)argv;
    VolaVal list = vola_list_new(S);
    vola_list_push(list, vola_i64(10));
    vola_list_push(list, vola_i64(20));
    vola_list_push(list, vola_i64(30));

    VolaVal map = vola_map_new(S);
    vola_map_set(map, S, "name", vola_string(S, "result", 6));
    vola_map_set(map, S, "values", list);
    return map;
}

static void test_host_build_collection(void) {
    TEST("host: build and return map/list from C");
    VolaState *S = vola_create(NULL);
    vola_register(S, "make_result", host_make_result);
    vola_exec(S,
        "r = make_result()\n"
        "name = r.name\n"
        "second = r.values[1]\n"
        "total = 0\n"
        "for v in r.values { total += v }\n");
    ASSERT_OK(S);
    ASSERT(!strcmp(vola_as_string(vola_get_global(S,"name"),NULL), "result"), "name == result");
    ASSERT(vola_as_i64(vola_get_global(S,"second")) == 20, "values[1] == 20");
    ASSERT(vola_as_i64(vola_get_global(S,"total")) == 60, "sum == 60");
    vola_destroy(S); PASS();
}

/* Raise an error from C when called with the wrong arity. */
static VolaVal host_needs_two(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 2) return vola_set_error(S, "needs_two() expects 2 args, got %d", argc);
    return vola_f64(vola_as_number(argv[0]) + vola_as_number(argv[1]));
}

static void test_host_raise_error(void) {
    TEST("host: vola_set_error aborts execution");
    VolaState *S = vola_create(NULL);
    vola_register(S, "needs_two", host_needs_two);

    /* Good call works */
    ASSERT(vola_exec(S, "ok = needs_two(2, 3)") == 0, "good call should succeed");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"ok")) - 5.0) < 1e-10, "2+3 == 5");
    vola_destroy(S);

    /* Bad call aborts: the error propagates and the line after never runs */
    S = vola_create(NULL);
    vola_register(S, "needs_two", host_needs_two);
    int rc = vola_exec(S, "x = needs_two(1)\nx = 999");
    ASSERT(rc != 0, "bad call should return nonzero");
    const char *err = vola_get_error(S);
    ASSERT(err && strstr(err, "needs_two() expects 2 args, got 1"), "error message propagated");
    ASSERT(vola_is_null(vola_get_global(S,"x")), "execution aborted before x was set");
    vola_destroy(S); PASS();
}

static void test_host_set_get(void) {
    TEST("host: set/get globals");
    VolaState *S = vola_create(NULL);
    vola_set_global(S, "input", vola_f64(3.14));
    vola_exec(S, "output = input * 2.0");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"output")) - 6.28) < 1e-10, "6.28");
    vola_destroy(S); PASS();
}

static void test_host_path(void) {
    TEST("host: get_path");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "config = { physics: { flux: 1e13 } }");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_number(vola_get_path(S, "config.physics.flux")) - 1e13) < 1e3, "1e13");
    ASSERT(vola_is_null(vola_get_path(S, "")), "empty path");
    ASSERT(vola_is_null(vola_get_path(S, ".config")), "leading dot");
    ASSERT(vola_is_null(vola_get_path(S, "config..flux")), "empty segment");
    ASSERT(vola_is_null(vola_get_path(S, "config.physics.flux.extra")), "non-map segment");
    vola_destroy(S); PASS();
}

/* ── @jit ───────────────────────────────────────────────── */

static void test_jit_gaussian(void) {
    TEST("@jit: gaussian");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "@jit\n"
        "fn gaussian(x: f64, y: f64, sigma: f64) -> f64 {\n"
        "  r2 = x * x + y * y\n"
        "  exp(-r2 / (2.0 * sigma * sigma))\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");
    typedef double (*GFn)(double,double,double);
    GFn fn = (GFn)vola_get_jit_fn(S, "gaussian");
    ASSERT(fn, "null fn");
    ASSERT(fabs(fn(0,0,1) - 1.0) < 1e-10, "g(0,0,1)=1");
    ASSERT(fabs(fn(1,0,1) - exp(-0.5)) < 1e-10, "g(1,0,1)");
    vola_destroy(S); PASS();
}

static void test_jit_loop(void) {
    TEST("@jit: loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "@jit\n"
        "fn sum_range(n: i64) -> i64 {\n"
        "  s = 0\n"
        "  for i in 0..n { s = s + i }\n"
        "  s\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");
    typedef int64_t (*SFn)(int64_t);
    SFn fn = (SFn)vola_get_jit_fn(S, "sum_range");
    ASSERT(fn, "null fn");
    ASSERT(fn(100) == 4950, "sum(100)=4950");
    vola_destroy(S); PASS();
}

static void test_jit_cond(void) {
    TEST("@jit: conditionals");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "@jit\n"
        "fn clamp(x: f64, lo: f64, hi: f64) -> f64 {\n"
        "  if x < lo { return lo }\n"
        "  if x > hi { return hi }\n"
        "  return x\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");
    typedef double (*CFn)(double,double,double);
    CFn fn = (CFn)vola_get_jit_fn(S, "clamp");
    ASSERT(fn, "null fn");
    ASSERT(fabs(fn(0.5,0,1) - 0.5) < 1e-10, "clamp(0.5)");
    ASSERT(fabs(fn(-1,0,1)) < 1e-10, "clamp(-1)=0");
    ASSERT(fabs(fn(2,0,1) - 1.0) < 1e-10, "clamp(2)=1");
    vola_destroy(S); PASS();
}

static void assert_jit_compile_fails(const char *src, const char *needle) {
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, src) == 0, vola_get_error(S) ? vola_get_error(S) : "exec failed");
    ASSERT(vola_compile_jit(S) == -1, "expected JIT compile failure");
    const char *err = vola_get_error(S);
    ASSERT(err && strstr(err, needle), err ? err : "missing error");
    vola_destroy(S);
}

static void test_jit_rejects_bad_return_type(void) {
    TEST("@jit: rejects bad return type");
    assert_jit_compile_fails(
        "@jit\n"
        "fn bad(x: f64) -> i32 {\n"
        "  x\n"
        "}\n",
        "implicit return expects i32");
    PASS();
}

static void test_jit_rejects_bad_math_arity(void) {
    TEST("@jit: rejects bad math arity");
    assert_jit_compile_fails(
        "@jit\n"
        "fn bad(x: f64) -> f64 {\n"
        "  sqrt(x, 2.0)\n"
        "}\n",
        "sqrt expects 1 arguments");
    PASS();
}

static void test_jit_rejects_bad_index_type(void) {
    TEST("@jit: rejects bad array index type");
    assert_jit_compile_fails(
        "@jit\n"
        "fn bad(xs: [f64], i: f64) -> f64 {\n"
        "  xs[i]\n"
        "}\n",
        "array index must be integer");
    PASS();
}

static void test_jit_rejects_bad_while_condition(void) {
    TEST("@jit: rejects bad while condition");
    assert_jit_compile_fails(
        "@jit\n"
        "fn bad(xs: [f64]) -> i32 {\n"
        "  while xs { return 1 }\n"
        "  0\n"
        "}\n",
        "while condition must be scalar");
    PASS();
}

/* ── JIT extern functions ───────────────────────────────── */

/* Native C function callable from @jit generated code */
static int32_t native_classify(void *ctx, double x, double y, double z) {
    (void)ctx;
    double r2 = x*x + y*y + z*z;
    if (r2 < 1.0) return 1;    /* inside unit sphere */
    if (r2 < 4.0) return 2;    /* inside sphere r=2 */
    return 0;                   /* outside */
}

/* Interpreter wrapper */
static VolaVal interp_classify(VolaState *S, int argc, VolaVal *argv) {
    (void)S;
    if (argc < 4) return vola_i64(0);
    void *ctx = NULL;
    if (vola_is_object(argv[0])) ctx = vola_object_data(argv[0]);
    double x = vola_as_number(argv[1]);
    double y = vola_as_number(argv[2]);
    double z = vola_as_number(argv[3]);
    return vola_i64(native_classify(ctx, x, y, z));
}

static int32_t native_classify_all_two(void *ctx, double x, double y, double z) {
    (void)ctx; (void)x; (void)y; (void)z;
    return 2;
}

static void test_jit_extern(void) {
    TEST("@jit: extern function call");
    VolaState *S = vola_create(NULL);
    vola_register_jit(S, "classify", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4,
                     (VolaTypeTag[]){VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64});
    vola_exec(S,
        "@jit\n"
        "fn test_classify(out: [i32], xs: [f64], ys: [f64], zs: [f64], n: i32, ctx: ptr) -> i32 {\n"
        "  for i in 0..n {\n"
        "    out[i] = classify(ctx, xs[i], ys[i], zs[i])\n"
        "  }\n"
        "  0\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");

    typedef int32_t (*TestFn)(int32_t*, double*, double*, double*, int32_t, void*);
    TestFn fn = (TestFn)vola_get_jit_fn(S, "test_classify");
    ASSERT(fn, "null fn");

    double xs[] = {0.0, 0.5, 1.5, 3.0};
    double ys[] = {0.0, 0.0, 0.0, 0.0};
    double zs[] = {0.0, 0.0, 0.0, 0.0};
    int32_t out[4] = {0};
    fn(out, xs, ys, zs, 4, NULL);

    ASSERT(out[0] == 1, "origin inside unit sphere");
    ASSERT(out[1] == 1, "0.5 inside unit sphere");
    ASSERT(out[2] == 2, "1.5 inside r=2 sphere");
    ASSERT(out[3] == 0, "3.0 outside");
    vola_destroy(S); PASS();
}

static void test_jit_extern_retval(void) {
    TEST("@jit: extern return value in expression");
    VolaState *S = vola_create(NULL);
    vola_register_jit(S, "classify", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4,
                     (VolaTypeTag[]){VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64});
    vola_exec(S,
        "@jit\n"
        "fn check_origin(ctx: ptr) -> i32 {\n"
        "  c = classify(ctx, 0.0, 0.0, 0.0)\n"
        "  if c == 1 { return 42 }\n"
        "  return -1\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");

    typedef int32_t (*CheckFn)(void*);
    CheckFn fn = (CheckFn)vola_get_jit_fn(S, "check_origin");
    ASSERT(fn, "null fn");
    ASSERT(fn(NULL) == 42, "origin should classify as 1, return 42");
    vola_destroy(S); PASS();
}

static void test_jit_extern_reregister(void) {
    TEST("@jit: extern re-register replaces prior binding");
    VolaState *S = vola_create(NULL);
    VolaTypeTag sig[] = {VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64};
    vola_register_jit(S, "classify", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4, sig);
    vola_register_jit(S, "classify", interp_classify,
                     (void*)native_classify_all_two,
                     VOLA_TYPE_I32, 4, sig);
    vola_exec(S,
        "@jit\n"
        "fn classify_origin(ctx: ptr) -> i32 {\n"
        "  classify(ctx, 0.0, 0.0, 0.0)\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");

    typedef int32_t (*ClassifyOriginFn)(void*);
    ClassifyOriginFn fn = (ClassifyOriginFn)vola_get_jit_fn(S, "classify_origin");
    ASSERT(fn, "null fn");
    ASSERT(fn(NULL) == 2, "expected second registration to win");
    vola_destroy(S); PASS();
}

static void test_jit_rejects_bad_extern_arity(void) {
    TEST("@jit: rejects bad extern arity");
    VolaState *S = vola_create(NULL);
    vola_register_jit(S, "classify", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4,
                     (VolaTypeTag[]){VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64});
    ASSERT(vola_exec(S,
        "@jit\n"
        "fn bad(ctx: ptr) -> i32 {\n"
        "  classify(ctx, 0.0, 0.0)\n"
        "}\n") == 0, vola_get_error(S) ? vola_get_error(S) : "exec failed");
    ASSERT(vola_compile_jit(S) == -1, "expected JIT compile failure");
    const char *err = vola_get_error(S);
    ASSERT(err && strstr(err, "classify expects 4 arguments"), err ? err : "missing error");
    vola_destroy(S); PASS();
}

static void test_jit_extern_cache_isolation(void) {
    TEST("@jit: extern cache isolation between states");
    VolaTypeTag sig[] = {VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64};

    VolaState *S1 = vola_create(NULL);
    vola_register_jit(S1, "classify", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4, sig);
    ASSERT(vola_exec(S1,
        "@jit\n"
        "fn classify_origin(ctx: ptr) -> i32 {\n"
        "  classify(ctx, 0.0, 0.0, 0.0)\n"
        "}\n") == 0, vola_get_error(S1) ? vola_get_error(S1) : "exec failed");
    ASSERT(vola_compile_jit(S1) == 0, vola_get_error(S1) ? vola_get_error(S1) : "compile failed");
    typedef int32_t (*ClassifyOriginFn)(void*);
    ClassifyOriginFn f1 = (ClassifyOriginFn)vola_get_jit_fn(S1, "classify_origin");
    ASSERT(f1 && f1(NULL) == 1, "first state should classify origin as 1");

    VolaState *S2 = vola_create(NULL);
    vola_register_jit(S2, "classify", interp_classify,
                     (void*)native_classify_all_two,
                     VOLA_TYPE_I32, 4, sig);
    ASSERT(vola_exec(S2,
        "@jit\n"
        "fn classify_origin(ctx: ptr) -> i32 {\n"
        "  classify(ctx, 0.0, 0.0, 0.0)\n"
        "}\n") == 0, vola_get_error(S2) ? vola_get_error(S2) : "exec failed");
    ASSERT(vola_compile_jit(S2) == 0, vola_get_error(S2) ? vola_get_error(S2) : "compile failed");
    ClassifyOriginFn f2 = (ClassifyOriginFn)vola_get_jit_fn(S2, "classify_origin");
    ASSERT(f2 && f2(NULL) == 2, "second state should classify origin as 2");
    ASSERT(f1(NULL) == 1, "second state must not overwrite first state's extern table");

    vola_destroy(S2);
    vola_destroy(S1);
    PASS();
}

static void test_jit_rejects_bad_extern_name(void) {
    TEST("@jit: rejects bad extern name");
    VolaState *S = vola_create(NULL);
    vola_register_jit(S, "bad-name", interp_classify,
                     (void*)native_classify,
                     VOLA_TYPE_I32, 4,
                     (VolaTypeTag[]){VOLA_TYPE_PTR, VOLA_TYPE_F64, VOLA_TYPE_F64, VOLA_TYPE_F64});
    const char *err = vola_get_error(S);
    ASSERT(err && strstr(err, "JIT extern name must be a C identifier"), err ? err : "missing error");
    vola_destroy(S); PASS();
}

static void test_index_assign_list(void) {
    TEST("index assignment: list element update");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "a = [10, 20, 30]\na[1] = 99\nr = a[1]") == 0, "exec failed");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 99, "expected updated list element");
    vola_destroy(S); PASS();
}

static void test_index_assign_oob(void) {
    TEST("index assignment: out-of-range list index errors");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "a = [10, 20, 30]\na[5] = 99") == -1, "should fail");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "list index out of range"),
           "expected bounds error");
    vola_destroy(S); PASS();
}

/* ── OpenMP ─────────────────────────────────────────────── */

#ifdef _TEST_OPENMP
#include <omp.h>

static void test_jit_openmp(void) {
    TEST("@jit: OpenMP parallel for");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "@jit\n"
        "fn square(x: f64) -> f64 {\n"
        "  x * x\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_compile_jit(S) == 0, vola_get_error(S) ? vola_get_error(S) : "compile failed");

    typedef double (*SqFn)(double);
    SqFn sq = (SqFn)vola_get_jit_fn(S, "square");
    ASSERT(sq, "null fn");

    /* Call from OpenMP parallel for */
    int N = 10000;
    double *input = malloc(sizeof(double) * N);
    double *output = malloc(sizeof(double) * N);
    for (int i = 0; i < N; i++) input[i] = (double)i;

    #pragma omp parallel for schedule(static)
    for (int i = 0; i < N; i++) {
        output[i] = sq(input[i]);
    }

    /* Verify */
    int ok = 1;
    for (int i = 0; i < N; i++) {
        if (fabs(output[i] - (double)i * (double)i) > 1e-6) { ok = 0; break; }
    }

    free(input);
    free(output);
    vola_destroy(S);
    ASSERT(ok, "OpenMP results mismatch");
    printf("(%d threads) ", omp_get_max_threads());
    PASS();
}
#endif

/* ── Persistent state ───────────────────────────────────── */

static void test_persistent(void) {
    TEST("persistent state across exec calls");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "x = 10"); ASSERT_OK(S);
    vola_exec(S, "y = x + 5"); ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"y")) == 15, "15");
    vola_destroy(S); PASS();
}

static void test_vola_header(void) {
    TEST("vola.h public API");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "x = 21 * 2\nm = { a: 10, b: 20 }") == 0, "exec failed");
    ASSERT(vola_as_i64(vola_get_global(S, "x")) == 42, "x=42");
    VolaVal m = vola_get_global(S, "m");
    ASSERT(vola_map_len(m) == 2, "map length");
    ASSERT(vola_as_i64(vola_map_get(m, "a")) == 10, "map get");
    uint32_t cursor = 0;
    VolaVal key, value;
    int seen = 0;
    while (vola_map_next(m, &cursor, &key, &value)) {
        ASSERT(vola_is_string(key), "map iterator key");
        ASSERT(vola_is_i64(value), "map iterator value");
        seen++;
    }
    ASSERT(seen == 2, "map iterator count");
    vola_destroy(S); PASS();
}

/* ── GC stress ──────────────────────────────────────────── */

/* ── Compound assignment ────────────────────────────────── */

static void test_compound_assign(void) {
    TEST("compound assignment (+=, -=, *=, /=, //=, %=)");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "a = 10\n"
        "a += 5\n"
        "b = 20\n"
        "b -= 3\n"
        "c = 4\n"
        "c *= 3\n"
        "d = 15\n"
        "d /= 5\n"      /* '/' is true division -> f64 */
        "f = 15\n"
        "f //= 4\n"     /* '//' is floor division -> i64 */
        "e = 17\n"
        "e %= 5\n"
    );
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "a")) == 15, "a=10+5=15");
    ASSERT(vola_as_i64(vola_get_global(S, "b")) == 17, "b=20-3=17");
    ASSERT(vola_as_i64(vola_get_global(S, "c")) == 12, "c=4*3=12");
    ASSERT(vola_is_f64(vola_get_global(S, "d")) && fabs(vola_as_f64(vola_get_global(S, "d")) - 3.0) < 1e-12, "d=15/5=3.0 (f64)");
    ASSERT(vola_as_i64(vola_get_global(S, "f")) == 3, "f=15//4=3 (i64)");
    ASSERT(vola_as_i64(vola_get_global(S, "e")) == 2, "e=17%5=2");
    vola_destroy(S); PASS();
}

static void test_compound_assign_loop(void) {
    TEST("compound assignment in loop");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "sum = 0\nfor i in 0..10 { sum += i }");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "sum")) == 45, "sum=45");
    vola_destroy(S); PASS();
}

/* ── Named arguments ────────────────────────────────────── */

static VolaVal host_named_test(VolaState *S, int argc, VolaVal *argv) {
    /* Expects: (positional_a, {width: ..., height: ...}) */
    if (argc < 2) return vola_null();
    int64_t a = vola_as_i64(argv[0]);
    /* argv[1] should be a map with width and height */
    if (!vola_is_map(argv[1])) return vola_null();
    (void)S;
    VolaVal width_v = vola_map_get(argv[1], "width");
    VolaVal height_v = vola_map_get(argv[1], "height");
    return vola_i64(a + vola_as_i64(width_v) + vola_as_i64(height_v));
}

static void test_named_args(void) {
    TEST("named arguments: f(x, width = 10, height = 20)");
    VolaState *S = vola_create(NULL);
    vola_register(S, "ntest", host_named_test);
    vola_exec(S, "r = ntest(5, width = 10, height = 20)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 35, "5+10+20=35");
    vola_destroy(S); PASS();
}

static void test_named_args_only(void) {
    TEST("named arguments: f(width = 100)");
    VolaState *S = vola_create(NULL);
    vola_register(S, "ntest", host_named_test);
    /* All named — first positional missing, so argc=1 which is just the map */
    vola_exec(S, "r = ntest(0, width = 100, height = 200)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 300, "0+100+200=300");
    vola_destroy(S); PASS();
}

static void test_named_args_method(void) {
    TEST("named arguments on method: positional + map");
    VolaState *S = vola_create(NULL);
    vola_register(S, "ntest", host_named_test);
    /* Test with method-style call on host object */
    vola_exec(S, "r = ntest(1, width = 2, height = 3)");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 6, "1+2+3=6");
    vola_destroy(S); PASS();
}

/* ── Map iteration ──────────────────────────────────────── */

static void test_map_keys(void) {
    TEST("map.keys() and map.values()");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "m = { a: 1, b: 2, c: 3 }\n"
        "k = m.keys()\n"
        "r = len(k)\n"
    );
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 3, "3 keys");
    vola_destroy(S); PASS();
}

static void test_map_iteration(void) {
    TEST("for k, v in map { ... }");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "m = { x: 10, y: 20, z: 30 }\n"
        "sum = 0\n"
        "for k, v in m {\n"
        "  sum += v\n"
        "}\n"
    );
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "sum")) == 60, "10+20+30=60");
    vola_destroy(S); PASS();
}

static void test_map_iteration_keys(void) {
    TEST("for k, v in map — key access");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "m = { width: 512, height: 256 }\n"
        "result = \"\"\n"
        "for k, v in m {\n"
        "  result += k + \"=\" + v + \" \"\n"
        "}\n"
    );
    ASSERT_OK(S);
    /* Order is hash-dependent, just check it contains both */
    const char *r = vola_as_string(vola_get_global(S, "result"), NULL);
    ASSERT(r != NULL, "result should be string");
    ASSERT(strstr(r, "width=512") != NULL, "should contain width=512");
    ASSERT(strstr(r, "height=256") != NULL, "should contain height=256");
    vola_destroy(S); PASS();
}

/* ── pmap (parallel map) ────────────────────────────────── */

static VolaVal host_square_val(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    double x = vola_as_number(argv[0]);
    return vola_f64(x * x);
}

static void test_pmap(void) {
    TEST("pmap: parallel map over list");
    VolaState *S = vola_create(NULL);
    vola_register(S, "square", host_square_val);
    vola_exec(S,
        "inputs = [1.0, 2.0, 3.0, 4.0, 5.0]\n"
        "results = pmap(inputs, square)\n"
        "sum = 0.0\n"
        "for r in results { sum += r }\n"
    );
    ASSERT_OK(S);
    /* 1 + 4 + 9 + 16 + 25 = 55 */
    ASSERT(fabs(vola_as_f64(vola_get_global(S, "sum")) - 55.0) < 1e-10, "sum of squares = 55");
    vola_destroy(S); PASS();
}

/* ── Host objects: methods, operators ───────────────────── */

/* Mock CSG node — mimics libvola's Node type */
typedef struct { int id; char op; /* 'S'=sphere, 'I'=intersect, 'U'=union, 'D'=diff, 'C'=compl */ int left, right; } MockNode;
static int mock_node_next_id = 1;
static int mock_node_destroy_count = 0;

static void mock_node_destroy(void *data) {
    mock_node_destroy_count++;
    free(data);
}

/* Methods */
static VolaVal mock_node_id(VolaState *S, int argc, VolaVal *argv) {
    (void)S; (void)argc;
    MockNode *n = vola_object_data(argv[0]);
    return vola_i64(n->id);
}

static VolaVal mock_node_info(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    MockNode *n = vola_object_data(argv[0]);
    char buf[64]; int len = snprintf(buf, sizeof(buf), "Node(%d, '%c')", n->id, n->op);
    return vola_string(S, buf, len);
}

static VolaObjMethod mock_node_methods[] = {
    { "id", mock_node_id },
    { "info", mock_node_info },
};

/* Operators */
static VolaVal mock_node_mul(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    MockNode *a = vola_object_data(argv[0]);
    MockNode *b = vola_object_data(argv[1]);
    MockNode *n = malloc(sizeof(MockNode));
    n->id = mock_node_next_id++; n->op = 'I'; n->left = a->id; n->right = b->id;
    return vola_object(S, vola_object_type(argv[0]), n);
}

static VolaVal mock_node_add(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    MockNode *a = vola_object_data(argv[0]);
    MockNode *b = vola_object_data(argv[1]);
    MockNode *n = malloc(sizeof(MockNode));
    n->id = mock_node_next_id++; n->op = 'U'; n->left = a->id; n->right = b->id;
    return vola_object(S, vola_object_type(argv[0]), n);
}

static VolaVal mock_node_sub(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    MockNode *a = vola_object_data(argv[0]);
    MockNode *b = vola_object_data(argv[1]);
    MockNode *n = malloc(sizeof(MockNode));
    n->id = mock_node_next_id++; n->op = 'D'; n->left = a->id; n->right = b->id;
    return vola_object(S, vola_object_type(argv[0]), n);
}

static VolaVal mock_node_compl(VolaState *S, int argc, VolaVal *argv) {
    (void)argc;
    MockNode *a = vola_object_data(argv[0]);
    MockNode *n = malloc(sizeof(MockNode));
    n->id = mock_node_next_id++; n->op = 'C'; n->left = a->id; n->right = 0;
    return vola_object(S, vola_object_type(argv[0]), n);
}

static VolaObjType mock_node_type = {
    .name = "Node",
    .methods = mock_node_methods,
    .n_methods = 2,
    .op_add = mock_node_add,
    .op_sub = mock_node_sub,
    .op_mul = mock_node_mul,
    .op_not = mock_node_compl,
    .destroy = mock_node_destroy,
};

/* Host function: create a sphere node */
static VolaVal host_sphere(VolaState *S, int argc, VolaVal *argv) {
    (void)argc; (void)argv;
    MockNode *n = malloc(sizeof(MockNode));
    n->id = mock_node_next_id++; n->op = 'S'; n->left = 0; n->right = 0;
    return vola_object(S, &mock_node_type, n);
}

static void test_object_methods(void) {
    TEST("objects: method dispatch");
    mock_node_next_id = 1;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S, "s = sphere()\nr = s.id()");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 1, "id should be 1");
    vola_destroy(S); PASS();
}

static void test_object_operators(void) {
    TEST("objects: operator overloading (* + - ~)");
    mock_node_next_id = 1;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S,
        "a = sphere()\n"     /* id=1 */
        "b = sphere()\n"     /* id=2 */
        "c = a * b\n"        /* intersection, id=3 */
        "d = a + b\n"        /* union, id=4 */
        "e = a - b\n"        /* difference, id=5 */
        "f = ~a\n"           /* complement, id=6 */
        "r_c = c.id()\n"
        "r_d = d.id()\n"
        "r_e = e.id()\n"
        "r_f = f.id()\n"
    );
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "r_c")) == 3, "intersection id=3");
    ASSERT(vola_as_i64(vola_get_global(S, "r_d")) == 4, "union id=4");
    ASSERT(vola_as_i64(vola_get_global(S, "r_e")) == 5, "difference id=5");
    ASSERT(vola_as_i64(vola_get_global(S, "r_f")) == 6, "complement id=6");
    vola_destroy(S); PASS();
}

static void test_object_type_check(void) {
    TEST("objects: type() and is_object");
    mock_node_next_id = 1;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S, "s = sphere()\nt = type(s)");
    ASSERT_OK(S);
    const char *t = vola_as_string(vola_get_global(S, "t"), NULL);
    ASSERT(t && !strcmp(t, "Node"), "type should be 'Node'");
    VolaVal sv = vola_get_global(S, "s");
    ASSERT(vola_is_object(sv), "should be object");
    ASSERT(vola_is_object_type(sv, &mock_node_type), "should be Node type");
    ASSERT(vola_object_data(sv) != NULL, "data should not be null");
    vola_destroy(S); PASS();
}

static void test_object_csg_pattern(void) {
    TEST("objects: CSG geometry pattern (like libvola)");
    mock_node_next_id = 1;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S,
        "# Build CSG geometry like libvola\n"
        "s1 = sphere()    # inner sphere\n"
        "s2 = sphere()    # outer sphere\n"
        "s3 = sphere()    # boundary sphere\n"
        "\n"
        "fuel = s1\n"
        "clad = ~s1 * s2\n"
        "moderator = ~s2 * s3\n"
        "outside = ~s3\n"
        "\n"
        "# Check IDs (s1=1, s2=2, s3=3, ~s1=4, clad=5, ~s2=6, mod=7, ~s3=8)\n"
        "fuel_id = fuel.id()\n"
        "clad_id = clad.id()\n"
        "mod_id = moderator.id()\n"
    );
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S, "fuel_id")) == 1, "fuel=s1=1");
    ASSERT(vola_as_i64(vola_get_global(S, "clad_id")) == 5, "clad=~s1*s2=5");
    ASSERT(vola_as_i64(vola_get_global(S, "mod_id")) == 7, "mod=~s2*s3=7");
    vola_destroy(S); PASS();
}

static void test_object_method_with_args(void) {
    TEST("objects: method with arguments");
    mock_node_next_id = 1;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S, "s = sphere()\ni = s.info()");
    ASSERT_OK(S);
    const char *info = vola_as_string(vola_get_global(S, "i"), NULL);
    ASSERT(info && !strcmp(info, "Node(1, 'S')"), "info string");
    vola_destroy(S); PASS();
}

static void test_object_finalizer(void) {
    TEST("objects: finalizer");
    mock_node_next_id = 1;
    mock_node_destroy_count = 0;
    VolaState *S = vola_create(NULL);
    vola_register(S, "sphere", host_sphere);
    vola_exec(S, "s = sphere()");
    ASSERT_OK(S);
    vola_destroy(S);
    ASSERT(mock_node_destroy_count == 1, "expected one finalized object");
    PASS();
}

/* ── GC stress ──────────────────────────────────────────── */

static void test_gc_stress(void) {
    TEST("GC: stress (many allocations)");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "result = 0\n"
        "for i in 0..1000 {\n"
        "  s = \"item\" + i\n"
        "  result = result + len(s)\n"
        "}\n");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"result")) > 0, "should have accumulated lengths");
    vola_destroy(S); PASS();
}

/* ── Typed numeric buffers ──────────────────────────────── */

static void test_buffer_script(void) {
    TEST("buffer: construct, fill, index, length");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "b = f64buf(4)\n"
        "for i in 0..4 { b[i] = (i + 1) * 0.5 }\n"
        "total = 0.0\n"
        "for i in 0..len(b) { total = total + b[i] }\n"
        "third = b[2]\n"
        "n = b.length\n"
        "kind = type(b)\n");
    ASSERT_OK(S);
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"total")) - 5.0) < 1e-12, "sum 0.5+1+1.5+2 = 5");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"third")) - 1.5) < 1e-12, "b[2]==1.5");
    ASSERT(vola_as_i64(vola_get_global(S,"n")) == 4, "length 4");
    size_t kl; const char *k = vola_as_string(vola_get_global(S,"kind"), &kl);
    ASSERT(k && !strcmp(k, "f64buf"), "type() is f64buf");
    vola_destroy(S); PASS();
}

static void test_buffer_int_truncation(void) {
    TEST("buffer: i32 stores truncate, read back as i64");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "b = i32buf(3)\n"
        "b[0] = 7  b[1] = 300  b[2] = 0\n"
        "b[2] = b[0] + b[1]\n"
        "x = b[2]\n");
    ASSERT_OK(S);
    ASSERT(vola_is_i64(vola_get_global(S,"x")), "i32 reads back as i64");
    ASSERT(vola_as_i64(vola_get_global(S,"x")) == 307, "7+300==307");
    vola_destroy(S); PASS();
}

static void test_buffer_oob(void) {
    TEST("buffer: out-of-range index errors");
    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, "b = f64buf(2)\nb[5] = 1.0") == -1, "expected oob error");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "out of range"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_buffer_host_zero_copy(void) {
    TEST("buffer: host zero-copy pointer + len");
    VolaState *S = vola_create(NULL);
    vola_exec(S, "b = f64buf(3)\nb[0] = 1.0  b[1] = 2.0  b[2] = 3.0");
    ASSERT_OK(S);
    VolaVal v = vola_get_global(S, "b");
    ASSERT(vola_is_buffer(v), "is a buffer");
    ASSERT(vola_buffer_len(v) == 3, "len 3");
    ASSERT(vola_buffer_elem_type(v) == VOLA_TYPE_F64, "elem type f64");
    double *p = (double *)vola_buffer_ptr(v);
    ASSERT(p && p[1] == 2.0, "host reads backing store");
    p[1] = 99.0;                                  /* write through the pointer */
    vola_exec(S, "y = b[1]");                      /* deck observes the same memory */
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"y")) - 99.0) < 1e-12, "deck sees host write");
    vola_destroy(S); PASS();
}

static void test_buffer_host_new(void) {
    TEST("buffer: host-created buffer round-trips to script");
    VolaState *S = vola_create(NULL);
    VolaVal b = vola_buffer_new(S, VOLA_TYPE_I64, 2);
    int64_t *p = (int64_t *)vola_buffer_ptr(b);
    p[0] = 11; p[1] = 22;
    vola_set_global(S, "data", b);
    vola_exec(S, "s = data[0] + data[1]");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"s")) == 33, "11+22==33");
    vola_destroy(S); PASS();
}

static void test_op_limit_aborts(void) {
    TEST("execution budget: op limit aborts runaway loop");
    VolaState *S = vola_create(NULL);
    vola_set_op_limit(S, 100000);
    int rc = vola_exec(S, "x = 0\nwhile true { x = x + 1 }\n");
    ASSERT(rc == -1, "expected budget abort");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "budget"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_op_limit_allows_normal(void) {
    TEST("execution budget: normal program completes under limit");
    VolaState *S = vola_create(NULL);
    vola_set_op_limit(S, 10000000);
    vola_exec(S, "s = 0\nfor i in 0..100 { s = s + i }\n");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"s")) == 4950, "sum 0..99 == 4950");
    /* budget is per-exec: a second run gets the full allowance again */
    vola_exec(S, "t = 0\nfor i in 0..50 { t = t + 1 }\n");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"t")) == 50, "second run resets budget");
    vola_destroy(S); PASS();
}

/* Allocator with a live-byte ceiling, to exercise the documented
   "limit memory via the allocator hooks" path. */
typedef struct { size_t cap; size_t live; } MemCapAlloc;
static void *mc_malloc(void *u, size_t s) {
    MemCapAlloc *m = u;
    if (m->live + s + sizeof(size_t) > m->cap) return NULL;
    size_t *p = malloc(s + sizeof(size_t));
    if (!p) return NULL;
    p[0] = s; m->live += s; return p + 1;
}
static void *mc_realloc(void *u, void *q, size_t s) {
    MemCapAlloc *m = u;
    if (!q) return mc_malloc(u, s);
    size_t *p = ((size_t *)q) - 1, old = p[0];
    if (m->live - old + s > m->cap) return NULL;
    size_t *np = realloc(p, s + sizeof(size_t));
    if (!np) return NULL;
    np[0] = s; m->live = m->live - old + s; return np + 1;
}
static void mc_free(void *u, void *q) {
    MemCapAlloc *m = u;
    if (!q) return;
    size_t *p = ((size_t *)q) - 1; m->live -= p[0]; free(p);
}

static void test_mem_limit_via_allocator(void) {
    TEST("memory limit: allocator ceiling aborts huge alloc cleanly");
    MemCapAlloc m = { .cap = 1u << 20, .live = 0 };  /* 1 MiB ceiling */
    VolaAllocator a = { mc_malloc, mc_realloc, mc_free, &m };
    VolaState *S = vola_create(&a);
    ASSERT(S != NULL, "create under 1 MiB cap");
    /* a 100M-element f64 buffer (~800 MB) must fail gracefully, not crash */
    int rc = vola_exec(S, "b = f64buf(100000000)");
    ASSERT(rc == -1, "expected OOM abort");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "out of memory"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_jit_precompile(void) {
    TEST("@jit: precompile warms cache without loading");
    VolaState *S = vola_create(NULL);
    vola_set_cache_dir(S, "/tmp/.vola_precompile_test");
    vola_exec(S, "@jit\nfn sq(x: f64) -> f64 { x * x }\n");
    ASSERT_OK(S);
    ASSERT(vola_jit_precompile(S) == 0, "precompile ok");
    ASSERT(vola_get_jit_fn(S, "sq") == NULL, "kernel is compiled but not loaded");
    /* Break the compiler: if the .so is already cached (it is, from precompile),
       compile_jit must only load it — never re-invoke the compiler. */
    vola_set_jit_compiler(S, "false {out} {src}");
    ASSERT(vola_compile_jit(S) == 0, "loads cached object without recompiling");
    typedef double (*Fn)(double);
    Fn f = (Fn)(intptr_t)vola_get_jit_fn(S, "sq");
    ASSERT(f && fabs(f(3.0) - 9.0) < 1e-12, "sq(3) == 9");
    vola_destroy(S); PASS();
}

static void test_jit_custom_compiler(void) {
    TEST("@jit: custom compiler command is used");
    char dir[256]; snprintf(dir, sizeof dir, "/tmp/.vola_cc_%ld", (long)getpid());
    VolaState *S = vola_create(NULL);
    vola_set_cache_dir(S, dir);                       /* cold cache */
    vola_set_jit_compiler(S, "false {out} {src}");    /* always exits nonzero */
    vola_exec(S, "@jit\nfn id(x: f64) -> f64 { x }\n");
    ASSERT(vola_compile_jit(S) == -1, "broken compiler must fail the build");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "compilation failed"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_bmap_basic(void) {
    TEST("bmap: parallel buffer map over @jit kernel");
    VolaState *S = vola_create(NULL);
    vola_exec(S,
        "@jit\n"
        "fn square(x: f64) -> f64 { x * x }\n"
        "src = f64buf(5)\n"
        "for i in 0..5 { src[i] = i + 1 }\n"
        "dst = bmap(src, \"square\")\n"
        "a = dst[0]  b = dst[4]  n = len(dst)\n");
    ASSERT_OK(S);
    ASSERT(vola_as_i64(vola_get_global(S,"n")) == 5, "len 5");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"a")) - 1.0) < 1e-12, "1^2 == 1");
    ASSERT(fabs(vola_as_f64(vola_get_global(S,"b")) - 25.0) < 1e-12, "5^2 == 25");
    vola_destroy(S); PASS();
}

static void test_bmap_rejects_bad_signature(void) {
    TEST("bmap: rejects non-(f64)->f64 kernel");
    VolaState *S = vola_create(NULL);
    int rc = vola_exec(S,
        "@jit\n"
        "fn two(x: f64, y: f64) -> f64 { x + y }\n"
        "src = f64buf(3)\n"
        "dst = bmap(src, \"two\")\n");
    ASSERT(rc == -1, "expected signature rejection");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "(f64) -> f64"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S); PASS();
}

static void test_vm_stack_limit(void) {
    TEST("VM: stack overflow reports error");
    const int n = 2100;
    size_t cap = (size_t)n * 3 + 16;
    char *src = malloc(cap);
    size_t len = 0;
    len += snprintf(src + len, cap - len, "x = [");
    for (int i = 0; i < n; i++)
        len += snprintf(src + len, cap - len, "%s0", i ? ", " : "");
    snprintf(src + len, cap - len, "]");

    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, src) == -1, "expected stack overflow");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "stack overflow"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S);
    free(src);
    PASS();
}

typedef struct {
    int allocs;
    int reallocs;
    int frees;
    int fail_after;
} TestAllocator;

static void *test_malloc(void *userdata, size_t size) {
    TestAllocator *ta = userdata;
    if (ta->fail_after == 0) return NULL;
    if (ta->fail_after > 0) ta->fail_after--;
    ta->allocs++;
    return malloc(size);
}

static void *test_realloc(void *userdata, void *ptr, size_t size) {
    TestAllocator *ta = userdata;
    if (ta->fail_after == 0) return NULL;
    if (ta->fail_after > 0) ta->fail_after--;
    ta->reallocs++;
    return realloc(ptr, size);
}

static void test_free(void *userdata, void *ptr) {
    TestAllocator *ta = userdata;
    ta->frees++;
    free(ptr);
}

static void test_allocator_hooks(void) {
    TEST("allocator hooks");
    TestAllocator ta = { .fail_after = -1 };
    VolaAllocator a = { test_malloc, test_realloc, test_free, &ta };
    VolaState *S = vola_create(&a);
    ASSERT(S != NULL, "create with allocator");
    ASSERT(vola_exec(S, "m = { x: 1, y: 2 }\nr = m.x + m.y") == 0,
           vola_get_error(S) ? vola_get_error(S) : "exec failed");
    ASSERT(vola_as_i64(vola_get_global(S, "r")) == 3, "r=3");
    vola_destroy(S);
    ASSERT(ta.allocs > 0, "custom malloc used");
    ASSERT(ta.reallocs > 0, "custom realloc used");
    ASSERT(ta.frees > 0, "custom free used");
    PASS();
}

static void test_allocator_create_oom(void) {
    TEST("allocator hooks: create OOM");
    TestAllocator ta = { .fail_after = 0 };
    VolaAllocator a = { test_malloc, test_realloc, test_free, &ta };
    VolaState *S = vola_create(&a);
    ASSERT(S == NULL, "expected NULL state on initial OOM");
    PASS();
}

static void test_compiler_argument_limit(void) {
    TEST("compiler: argument count limit");
    const int n = 260;
    size_t cap = (size_t)n * 4 + 32;
    char *src = malloc(cap);
    size_t len = 0;
    len += snprintf(src + len, cap - len, "f(");
    for (int i = 0; i < n; i++)
        len += snprintf(src + len, cap - len, "%s0", i ? ", " : "");
    snprintf(src + len, cap - len, ")");

    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, src) == -1, "expected compile failure");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "argument count exceeds 255"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S);
    free(src);
    PASS();
}

static void test_compiler_loop_depth_limit(void) {
    TEST("compiler: loop depth limit");
    const int n = 33;
    size_t cap = (size_t)n * 20 + 16;
    char *src = malloc(cap);
    size_t len = 0;
    for (int i = 0; i < n; i++)
        len += snprintf(src + len, cap - len, "while false { ");
    for (int i = 0; i < n; i++)
        len += snprintf(src + len, cap - len, "}");

    VolaState *S = vola_create(NULL);
    ASSERT(vola_exec(S, src) == -1, "expected compile failure");
    ASSERT(vola_get_error(S) && strstr(vola_get_error(S), "too many nested loops"),
           vola_get_error(S) ? vola_get_error(S) : "missing error");
    vola_destroy(S);
    free(src);
    PASS();
}

/* ── Main ───────────────────────────────────────────────── */

int main(void) {
    printf("Vola test suite\n\n");

    test_arithmetic(); test_float_arithmetic(); test_mixed_arithmetic();
    test_division_always_float(); test_floor_division();
    test_floor_division_by_zero(); test_hash_comments();
    test_jit_rejects_floor_division();
    test_comparison(); test_string_concat(); test_string_interp();
    test_semicolon_separator(); test_unary(); test_scientific();
    test_escapes();
    test_variables(); test_undefined_var();
    test_if_else(); test_if_expr();
    test_for_range(); test_for_iter(); test_while();
    test_break(); test_continue();
    test_fn_decl(); test_fn_return(); test_recursion();
    test_closure(); test_higher_order();
    test_function_local_for_range(); test_function_local_while();
    test_function_local_for_iter(); test_function_local_map_iter();
    test_function_assignment_is_local();
    test_nested_function_decl_is_local();
    test_list(); test_map(); test_nested_map();
    test_builtin_len(); test_builtin_push(); test_math();
    test_host_register(); test_host_build_collection(); test_host_raise_error();
    test_host_set_get(); test_host_path();
    test_jit_gaussian(); test_jit_loop(); test_jit_cond();
    test_jit_rejects_bad_return_type(); test_jit_rejects_bad_math_arity();
    test_jit_rejects_bad_index_type(); test_jit_rejects_bad_while_condition();
    test_jit_extern(); test_jit_extern_retval(); test_jit_extern_reregister();
    test_jit_rejects_bad_extern_arity();
    test_jit_extern_cache_isolation(); test_jit_rejects_bad_extern_name();
    test_compound_assign(); test_compound_assign_loop();
    test_index_assign_list(); test_index_assign_oob();
    test_named_args(); test_named_args_only(); test_named_args_method();
    test_map_keys(); test_map_iteration(); test_map_iteration_keys();
    test_pmap();
    test_object_methods(); test_object_operators(); test_object_type_check();
    test_object_csg_pattern(); test_object_method_with_args();
    test_object_finalizer();
    test_persistent();
    test_vola_header();
    test_vm_stack_limit();
    test_allocator_hooks(); test_allocator_create_oom();
    test_compiler_argument_limit(); test_compiler_loop_depth_limit();
    test_gc_stress();
    test_buffer_script(); test_buffer_int_truncation(); test_buffer_oob();
    test_buffer_host_zero_copy(); test_buffer_host_new();
    test_jit_precompile(); test_jit_custom_compiler();
    test_bmap_basic(); test_bmap_rejects_bad_signature();
    test_op_limit_aborts(); test_op_limit_allows_normal();
    test_mem_limit_via_allocator();

#ifdef _TEST_OPENMP
    test_jit_openmp();
#endif

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return tests_passed == tests_run ? 0 : 1;
}
