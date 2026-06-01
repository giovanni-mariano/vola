/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — @jit: type checking, C code generation, compile + load
 * Platform-portable: Unix (fork/execvp + dlopen) and Windows (CreateProcess + LoadLibrary).
 */
#include "vola_internal.h"
#include <errno.h>
#include <sys/stat.h>

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
  #include <direct.h>
  #define vola_mkdir(d) _mkdir(d)
  #define VOLA_LIB_EXT ".dll"
#else
  #include <dlfcn.h>
  #include <sys/wait.h>
  #include <unistd.h>
  #define vola_mkdir(d) mkdir((d), 0755)
  #define VOLA_LIB_EXT ".so"
#endif

/* ── C type strings ─────────────────────────────────────── */

static const char *c_type_str(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_VOID:    return "void";
    case VOLA_TYPE_I32:     return "int32_t";
    case VOLA_TYPE_I64:     return "int64_t";
    case VOLA_TYPE_F32:     return "float";
    case VOLA_TYPE_F64:     return "double";
    case VOLA_TYPE_PTR_F64: return "double* restrict";
    case VOLA_TYPE_PTR_F32: return "float* restrict";
    case VOLA_TYPE_PTR_I32: return "int32_t* restrict";
    case VOLA_TYPE_PTR_I64: return "int64_t* restrict";
    case VOLA_TYPE_PTR:     return "void*";
#ifdef _WIN32
    case VOLA_TYPE_BOOL:    return "int";
#else
    case VOLA_TYPE_BOOL:    return "_Bool";
#endif
    }
    return "void";
}

/* Bare type strings (no restrict) for function pointer types */
static const char *c_type_str_bare(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_PTR_F64: return "double*";
    case VOLA_TYPE_PTR_F32: return "float*";
    case VOLA_TYPE_PTR_I32: return "int32_t*";
    case VOLA_TYPE_PTR_I64: return "int64_t*";
    default: return c_type_str(t);
    }
}

/* For loop counter type — match the range bound type */
static const char *c_loop_type(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_I32: return "int32_t";
    case VOLA_TYPE_I64: return "int64_t";
    default:           return "int64_t";
    }
}

/* ── Type environment ───────────────────────────────────── */

typedef struct { char *name; VolaTypeTag type; } TypeEntry;
typedef struct { TypeEntry e[256]; int n; } TypeEnv;

static void te_set(TypeEnv *env, const char *name, VolaTypeTag t) {
    for (int i = 0; i < env->n; i++)
        if (!strcmp(env->e[i].name, name)) { env->e[i].type = t; return; }
    if (env->n < 256) { env->e[env->n].name = (char*)name; env->e[env->n].type = t; env->n++; }
}
static VolaTypeTag te_get(TypeEnv *env, const char *name) {
    for (int i = 0; i < env->n; i++)
        if (!strcmp(env->e[i].name, name)) return env->e[i].type;
    return VOLA_TYPE_VOID;
}

static const struct { const char *name; VolaTypeTag ret; int argc; } math_fns[] = {
    {"exp",VOLA_TYPE_F64,1},{"log",VOLA_TYPE_F64,1},{"log2",VOLA_TYPE_F64,1},
    {"log10",VOLA_TYPE_F64,1},{"sqrt",VOLA_TYPE_F64,1},{"cbrt",VOLA_TYPE_F64,1},
    {"sin",VOLA_TYPE_F64,1},{"cos",VOLA_TYPE_F64,1},{"tan",VOLA_TYPE_F64,1},
    {"asin",VOLA_TYPE_F64,1},{"acos",VOLA_TYPE_F64,1},{"atan",VOLA_TYPE_F64,1},
    {"atan2",VOLA_TYPE_F64,2},{"pow",VOLA_TYPE_F64,2},{"fabs",VOLA_TYPE_F64,1},
    {"fmin",VOLA_TYPE_F64,2},{"fmax",VOLA_TYPE_F64,2},{"floor",VOLA_TYPE_F64,1},
    {"ceil",VOLA_TYPE_F64,1},{"round",VOLA_TYPE_F64,1},{NULL,VOLA_TYPE_VOID,0},
};

static const char *type_name(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_VOID: return "void";
    case VOLA_TYPE_BOOL: return "bool";
    case VOLA_TYPE_I32: return "i32";
    case VOLA_TYPE_I64: return "i64";
    case VOLA_TYPE_F32: return "f32";
    case VOLA_TYPE_F64: return "f64";
    case VOLA_TYPE_PTR_F64: return "[f64]";
    case VOLA_TYPE_PTR_F32: return "[f32]";
    case VOLA_TYPE_PTR_I32: return "[i32]";
    case VOLA_TYPE_PTR_I64: return "[i64]";
    case VOLA_TYPE_PTR: return "ptr";
    }
    return "unknown";
}

static bool is_int_type(VolaTypeTag t) {
    return t == VOLA_TYPE_I32 || t == VOLA_TYPE_I64;
}

static bool is_float_type(VolaTypeTag t) {
    return t == VOLA_TYPE_F32 || t == VOLA_TYPE_F64;
}

static bool is_numeric_type(VolaTypeTag t) {
    return is_int_type(t) || is_float_type(t);
}

static bool is_scalar_type(VolaTypeTag t) {
    return is_numeric_type(t) || t == VOLA_TYPE_BOOL;
}

static bool is_array_type(VolaTypeTag t) {
    return t == VOLA_TYPE_PTR_F64 || t == VOLA_TYPE_PTR_F32 ||
           t == VOLA_TYPE_PTR_I32 || t == VOLA_TYPE_PTR_I64;
}

static VolaTypeTag array_elem_type(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_PTR_F64: return VOLA_TYPE_F64;
    case VOLA_TYPE_PTR_F32: return VOLA_TYPE_F32;
    case VOLA_TYPE_PTR_I32: return VOLA_TYPE_I32;
    case VOLA_TYPE_PTR_I64: return VOLA_TYPE_I64;
    default: return VOLA_TYPE_VOID;
    }
}

static bool type_assignable(VolaTypeTag dst, VolaTypeTag src) {
    if (dst == src) return true;
    if (is_int_type(dst) && is_int_type(src)) return true;
    if (is_float_type(dst) && is_numeric_type(src)) return true;
    return false;
}

static bool require_assignable(VolaState *S, int line, VolaTypeTag dst, VolaTypeTag src, const char *what) {
    if (type_assignable(dst, src)) return true;
    vola_error(S, line, "@jit: %s expects %s, got %s", what, type_name(dst), type_name(src));
    return false;
}

static bool require_condition(VolaState *S, int line, VolaTypeTag t, const char *what) {
    if (is_scalar_type(t)) return true;
    vola_error(S, line, "@jit: %s condition must be scalar, got %s", what, type_name(t));
    return false;
}

static VolaTypeTag infer_type(VolaState *S, VolaNode *node, TypeEnv *env, VolaTypeTag return_type) {
    if (!node) return VOLA_TYPE_VOID;
    switch (node->kind) {
    case NODE_INT_LIT: return VOLA_TYPE_I64;
    case NODE_FLOAT_LIT: return VOLA_TYPE_F64;
    case NODE_BOOL_LIT: return VOLA_TYPE_BOOL;
    case NODE_IDENT: {
        VolaTypeTag t = te_get(env, node->as.sval);
        if (t == VOLA_TYPE_VOID) vola_error(S, node->line, "@jit: unknown var '%s'", node->as.sval);
        return t;
    }
    case NODE_ASSIGN: {
        VolaTypeTag r = infer_type(S, node->as.assign.value, env, return_type);
        VolaTypeTag old = te_get(env, node->as.assign.name);
        if (old != VOLA_TYPE_VOID && !require_assignable(S, node->line, old, r, "assignment"))
            return VOLA_TYPE_VOID;
        te_set(env, node->as.assign.name, old == VOLA_TYPE_VOID ? r : old);
        return r;
    }
    case NODE_BINARY: {
        VolaTypeTag lt = infer_type(S, node->as.binary.left, env, return_type);
        VolaTypeTag rt = infer_type(S, node->as.binary.right, env, return_type);
        VolaTokenKind op = node->as.binary.op;
        if (op == TOK_SLASHSLASH) {
            vola_error(S, node->line, "@jit: '//' (integer division) is not supported in @jit; use int(a / b)");
            return VOLA_TYPE_VOID;
        }
        if (op == TOK_AND || op == TOK_OR) {
            require_condition(S, node->line, lt, "logical");
            require_condition(S, node->line, rt, "logical");
            return VOLA_TYPE_BOOL;
        }
        if (op==TOK_LT||op==TOK_GT||op==TOK_LE||op==TOK_GE||op==TOK_EQ||op==TOK_NEQ) {
            if (!is_scalar_type(lt) || !is_scalar_type(rt))
                vola_error(S, node->line, "@jit: comparison needs scalar operands");
            return VOLA_TYPE_BOOL;
        }
        if (!is_numeric_type(lt) || !is_numeric_type(rt)) {
            vola_error(S, node->line, "@jit: arithmetic needs numeric operands");
            return VOLA_TYPE_VOID;
        }
        if (lt==VOLA_TYPE_F64 || rt==VOLA_TYPE_F64) return VOLA_TYPE_F64;
        if (lt==VOLA_TYPE_F32 || rt==VOLA_TYPE_F32) return VOLA_TYPE_F32;
        if (lt==VOLA_TYPE_I64 && rt==VOLA_TYPE_I64) return VOLA_TYPE_I64;
        if (lt==VOLA_TYPE_I32 && rt==VOLA_TYPE_I32) return VOLA_TYPE_I32;
        if ((lt==VOLA_TYPE_I32||lt==VOLA_TYPE_I64) && (rt==VOLA_TYPE_I32||rt==VOLA_TYPE_I64)) return VOLA_TYPE_I64;
        return lt;
    }
    case NODE_UNARY:
        if (node->as.unary.op == TOK_BANG) {
            VolaTypeTag t = infer_type(S, node->as.unary.operand, env, return_type);
            require_condition(S, node->line, t, "logical");
            return VOLA_TYPE_BOOL;
        } else {
            VolaTypeTag t = infer_type(S, node->as.unary.operand, env, return_type);
            if (!is_numeric_type(t))
                vola_error(S, node->line, "@jit: unary minus needs numeric operand");
            return t;
        }
    case NODE_CALL:
        if (node->as.call.callee->kind == NODE_IDENT) {
            const char *fn = node->as.call.callee->as.sval;
            if (!strcmp(fn, "int") || !strcmp(fn, "f64")) {
                if (node->as.call.argc != 1) {
                    vola_error(S, node->line, "@jit: %s expects 1 argument, got %d", fn, node->as.call.argc);
                    return VOLA_TYPE_VOID;
                }
                VolaTypeTag at = infer_type(S, node->as.call.args[0], env, return_type);
                if (!is_scalar_type(at))
                    vola_error(S, node->line, "@jit: %s argument must be scalar, got %s", fn, type_name(at));
                return !strcmp(fn, "int") ? VOLA_TYPE_I64 : VOLA_TYPE_F64;
            }
            for (int i = 0; math_fns[i].name; i++) {
                if (!strcmp(fn, math_fns[i].name)) {
                    if (node->as.call.argc != math_fns[i].argc) {
                        vola_error(S, node->line, "@jit: %s expects %d arguments, got %d",
                                   fn, math_fns[i].argc, node->as.call.argc);
                        return VOLA_TYPE_VOID;
                    }
                    for (int j = 0; j < node->as.call.argc; j++) {
                        VolaTypeTag at = infer_type(S, node->as.call.args[j], env, return_type);
                        if (!is_numeric_type(at))
                            vola_error(S, node->line, "@jit: %s argument %d must be numeric, got %s",
                                       fn, j + 1, type_name(at));
                    }
                    return math_fns[i].ret;
                }
            }
            /* Check extern registry */
            for (int i = 0; i < S->jit_extern_count; i++)
                if (!strcmp(fn, S->jit_externs[i].name)) {
                    VolaJitExternFn *ext = &S->jit_externs[i];
                    if (node->as.call.argc != ext->param_count) {
                        vola_error(S, node->line, "@jit: %s expects %d arguments, got %d",
                                   fn, ext->param_count, node->as.call.argc);
                        return VOLA_TYPE_VOID;
                    }
                    for (int j = 0; j < node->as.call.argc; j++) {
                        VolaTypeTag at = infer_type(S, node->as.call.args[j], env, return_type);
                        char what[128];
                        snprintf(what, sizeof(what), "argument %d to %s", j + 1, fn);
                        if (!require_assignable(S, node->line, ext->param_types[j], at, what))
                            return VOLA_TYPE_VOID;
                    }
                    return S->jit_externs[i].ret_type;
                }
        }
        vola_error(S, node->line, "@jit: unknown function call");
        return VOLA_TYPE_VOID;
    case NODE_INDEX: {
        VolaTypeTag ot = infer_type(S, node->as.index_access.object, env, return_type);
        VolaTypeTag it = infer_type(S, node->as.index_access.index, env, return_type);
        if (!is_int_type(it))
            vola_error(S, node->line, "@jit: array index must be integer, got %s", type_name(it));
        if (!is_array_type(ot)) {
            vola_error(S, node->line, "@jit: cannot index non-array %s", type_name(ot));
            return VOLA_TYPE_VOID;
        }
        return array_elem_type(ot);
    }
    case NODE_INDEX_ASSIGN: {
        VolaTypeTag ot = infer_type(S, node->as.index_assign.object, env, return_type);
        VolaTypeTag it = infer_type(S, node->as.index_assign.index, env, return_type);
        VolaTypeTag vt = infer_type(S, node->as.index_assign.value, env, return_type);
        if (!is_int_type(it))
            vola_error(S, node->line, "@jit: array index must be integer, got %s", type_name(it));
        if (!is_array_type(ot)) {
            vola_error(S, node->line, "@jit: cannot index assign non-array %s", type_name(ot));
            return VOLA_TYPE_VOID;
        }
        VolaTypeTag elem = array_elem_type(ot);
        require_assignable(S, node->line, elem, vt, "array element assignment");
        return elem;
    }
    case NODE_BLOCK: {
        VolaTypeTag l = VOLA_TYPE_VOID;
        for (int i = 0; i < node->as.block.count; i++)
            l = infer_type(S, node->as.block.stmts[i], env, return_type);
        return l;
    }
    case NODE_IF: {
        require_condition(S, node->line, infer_type(S, node->as.if_stmt.cond, env, return_type), "if");
        VolaTypeTag tt = infer_type(S, node->as.if_stmt.then_b, env, return_type);
        if (!node->as.if_stmt.else_b) return tt;
        VolaTypeTag et = infer_type(S, node->as.if_stmt.else_b, env, return_type);
        /* When the if is used as a value, the result type is the unification
           of the two branches. Numeric branches promote to the wider type so
           the boundary return-type check sees what C will actually produce.
           (Full incompatible-branch detection needs tail-position tracking,
           which the type pass does not yet thread; do not error here to avoid
           false positives on statement-position ifs.) */
        if (is_numeric_type(tt) && is_numeric_type(et)) {
            if (tt == VOLA_TYPE_F64 || et == VOLA_TYPE_F64) return VOLA_TYPE_F64;
            if (tt == VOLA_TYPE_F32 || et == VOLA_TYPE_F32) return VOLA_TYPE_F32;
            if (tt == VOLA_TYPE_I64 || et == VOLA_TYPE_I64) return VOLA_TYPE_I64;
            return VOLA_TYPE_I32;
        }
        return tt != VOLA_TYPE_VOID ? tt : et;
    }
    case NODE_FOR_RANGE: {
        /* Infer loop counter type from the range end expression */
        VolaTypeTag start_t = infer_type(S, node->as.for_range.start, env, return_type);
        VolaTypeTag end_t = infer_type(S, node->as.for_range.end, env, return_type);
        if (!is_int_type(start_t))
            vola_error(S, node->line, "@jit: range start must be integer, got %s", type_name(start_t));
        if (!is_int_type(end_t))
            vola_error(S, node->line, "@jit: range end must be integer, got %s", type_name(end_t));
        VolaTypeTag var_t = (end_t == VOLA_TYPE_I32) ? VOLA_TYPE_I32 : VOLA_TYPE_I64;
        te_set(env, node->as.for_range.var, var_t);
        infer_type(S, node->as.for_range.body, env, return_type);
        return VOLA_TYPE_VOID;
    }
    case NODE_WHILE:
        require_condition(S, node->line, infer_type(S, node->as.while_stmt.cond, env, return_type), "while");
        infer_type(S, node->as.while_stmt.body, env, return_type);
        return VOLA_TYPE_VOID;
    case NODE_RETURN: {
        VolaTypeTag rt = node->as.ret.expr ? infer_type(S, node->as.ret.expr, env, return_type) : VOLA_TYPE_VOID;
        require_assignable(S, node->line, return_type, rt, "return");
        return rt;
    }
    default: return VOLA_TYPE_VOID;
    }
}

/* ── Emitter ────────────────────────────────────────────── */

typedef struct {
    VolaState *S;
    char *buf; size_t len, cap; int indent;
    TypeEnv env;
    char *declared[256]; int ndecl;
    bool error;
} Emitter;

static bool is_decl(Emitter *e, const char *n) {
    for (int i = 0; i < e->ndecl; i++) if (!strcmp(e->declared[i], n)) return true;
    return false;
}
static void mk_decl(Emitter *e, const char *n) {
    if (e->ndecl < 256) e->declared[e->ndecl++] = (char*)n;
}

static void emit(Emitter *e, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt); int n = vsnprintf(NULL, 0, fmt, ap); va_end(ap);
    while (e->len + n + 1 > e->cap) {
        e->cap *= 2;
        char *buf = vola_realloc_mem(e->S, e->buf, e->cap);
        if (!buf) { e->error = true; return; }
        e->buf = buf;
    }
    va_start(ap, fmt); e->len += vsnprintf(e->buf + e->len, e->cap - e->len, fmt, ap); va_end(ap);
}
static void emit_ind(Emitter *e) { for (int i = 0; i < e->indent; i++) emit(e, "    "); }

/* Operator precedence for minimal parenthesization */
static int op_prec(VolaTokenKind op) {
    switch (op) {
    case TOK_OR:      return 1;
    case TOK_AND:     return 2;
    case TOK_EQ: case TOK_NEQ: return 3;
    case TOK_LT: case TOK_GT: case TOK_LE: case TOK_GE: return 4;
    case TOK_PLUS: case TOK_MINUS: return 5;
    case TOK_STAR: case TOK_SLASH: case TOK_PERCENT: return 6;
    default: return 10;
    }
}

static void emit_node(Emitter *e, VolaState *S, VolaNode *node, bool is_expr);

/* Emit a binary operand, adding parens only when needed */
static void emit_binop_child(Emitter *e, VolaState *S, VolaNode *child, int parent_prec, bool is_right) {
    bool need_parens = false;
    if (child->kind == NODE_BINARY) {
        int child_prec = op_prec(child->as.binary.op);
        /* Need parens if child has lower precedence, or same precedence on right side */
        if (child_prec < parent_prec) need_parens = true;
        if (child_prec == parent_prec && is_right) need_parens = true;
    }
    if (need_parens) emit(e, "(");
    emit_node(e, S, child, true);
    if (need_parens) emit(e, ")");
}

static void emit_node(Emitter *e, VolaState *S, VolaNode *node, bool is_expr) {
    if (!node || e->error) return;
    switch (node->kind) {
    case NODE_INT_LIT:
        emit(e, "%ld", (long)node->as.ival);
        break;
    case NODE_FLOAT_LIT: {
        size_t b = e->len;
        emit(e, "%.17g", node->as.fval);
        bool hd = false, he = false;
        for (size_t k = b; k < e->len; k++) {
            if (e->buf[k] == '.') hd = true;
            if (e->buf[k] == 'e' || e->buf[k] == 'E') he = true;
        }
        if (!hd && !he) emit(e, ".0");
        break;
    }
    case NODE_BOOL_LIT: emit(e, node->as.bval ? "1" : "0"); break;
    case NODE_IDENT: emit(e, "%s", node->as.sval); break;
    case NODE_ASSIGN: {
        VolaTypeTag t = te_get(&e->env, node->as.assign.name);
        if (t == VOLA_TYPE_VOID) t = VOLA_TYPE_F64;
        if (!is_decl(e, node->as.assign.name)) {
            mk_decl(e, node->as.assign.name);
            if (!is_expr) emit_ind(e);
            emit(e, "%s %s = ", c_type_str(t), node->as.assign.name);
            emit_node(e, S, node->as.assign.value, true);
        } else {
            if (!is_expr) emit_ind(e);
            emit(e, "%s = ", node->as.assign.name);
            emit_node(e, S, node->as.assign.value, true);
        }
        if (!is_expr) emit(e, ";\n");
        break;
    }
    case NODE_BINARY: {
        int prec = op_prec(node->as.binary.op);
        emit_binop_child(e, S, node->as.binary.left, prec, false);
        switch (node->as.binary.op) {
        case TOK_PLUS: emit(e, " + "); break; case TOK_MINUS: emit(e, " - "); break;
        case TOK_STAR: emit(e, " * "); break; case TOK_SLASH: emit(e, " / "); break;
        case TOK_PERCENT: emit(e, " %% "); break; case TOK_EQ: emit(e, " == "); break;
        case TOK_NEQ: emit(e, " != "); break; case TOK_LT: emit(e, " < "); break;
        case TOK_GT: emit(e, " > "); break; case TOK_LE: emit(e, " <= "); break;
        case TOK_GE: emit(e, " >= "); break; case TOK_AND: emit(e, " && "); break;
        case TOK_OR: emit(e, " || "); break; default: break;
        }
        emit_binop_child(e, S, node->as.binary.right, prec, true);
        break;
    }
    case NODE_UNARY:
        emit(e, node->as.unary.op == TOK_MINUS ? "-" : "!");
        /* Parens needed if operand is binary */
        if (node->as.unary.operand->kind == NODE_BINARY) {
            emit(e, "("); emit_node(e, S, node->as.unary.operand, true); emit(e, ")");
        } else {
            emit_node(e, S, node->as.unary.operand, true);
        }
        break;
    case NODE_CALL:
        if (node->as.call.callee->kind == NODE_IDENT) {
            const char *fn = node->as.call.callee->as.sval;
            if (!strcmp(fn, "int") && node->as.call.argc == 1) {
                emit(e, "(int64_t)("); emit_node(e, S, node->as.call.args[0], true); emit(e, ")");
                break;
            }
            if (!strcmp(fn, "f64") && node->as.call.argc == 1) {
                emit(e, "(double)("); emit_node(e, S, node->as.call.args[0], true); emit(e, ")");
                break;
            }
            /* Check extern registry — emit __ext_<name>(...) */
            {
                int ext_idx = -1;
                for (int ei = 0; ei < S->jit_extern_count; ei++)
                    if (!strcmp(fn, S->jit_externs[ei].name)) { ext_idx = ei; break; }
                if (ext_idx >= 0) {
                    emit(e, "__ext_%s(", fn);
                    for (int ai = 0; ai < node->as.call.argc; ai++) {
                        if (ai) emit(e, ", ");
                        emit_node(e, S, node->as.call.args[ai], true);
                    }
                    emit(e, ")");
                    break;
                }
            }
        }
        emit_node(e, S, node->as.call.callee, true); emit(e, "(");
        for (int i = 0; i < node->as.call.argc; i++) {
            if (i) emit(e, ", ");
            emit_node(e, S, node->as.call.args[i], true);
        }
        emit(e, ")"); break;
    case NODE_INDEX:
        emit_node(e, S, node->as.index_access.object, true); emit(e, "[");
        emit_node(e, S, node->as.index_access.index, true); emit(e, "]"); break;
    case NODE_INDEX_ASSIGN:
        if (!is_expr) emit_ind(e);
        emit_node(e, S, node->as.index_assign.object, true); emit(e, "[");
        emit_node(e, S, node->as.index_assign.index, true); emit(e, "] = ");
        emit_node(e, S, node->as.index_assign.value, true);
        if (!is_expr) emit(e, ";\n");
        break;
    case NODE_BLOCK: {
        int last = node->as.block.count - 1;
        for (int i = 0; i < node->as.block.count; i++) {
            VolaNode *st = node->as.block.stmts[i];
            if (i == last && is_expr && st->kind != NODE_RETURN && st->kind != NODE_ASSIGN &&
                st->kind != NODE_FOR_RANGE && st->kind != NODE_WHILE && st->kind != NODE_IF) {
                emit_ind(e); emit(e, "return "); emit_node(e, S, st, true); emit(e, ";\n");
            } else {
                emit_node(e, S, st, false);
            }
        }
        break;
    }
    case NODE_IF:
        if (!is_expr) emit_ind(e);
        emit(e, "if ("); emit_node(e, S, node->as.if_stmt.cond, true); emit(e, ") {\n");
        e->indent++; emit_node(e, S, node->as.if_stmt.then_b, is_expr); e->indent--;
        emit_ind(e);
        if (node->as.if_stmt.else_b) {
            emit(e, "} else ");
            if (node->as.if_stmt.else_b->kind == NODE_IF)
                emit_node(e, S, node->as.if_stmt.else_b, is_expr);
            else {
                emit(e, "{\n"); e->indent++;
                emit_node(e, S, node->as.if_stmt.else_b, is_expr);
                e->indent--; emit_ind(e); emit(e, "}\n");
            }
        } else emit(e, "}\n");
        break;
    case NODE_FOR_RANGE: {
        /* Use loop counter type that matches the range bound */
        VolaTypeTag end_t = te_get(&e->env, node->as.for_range.var);
        const char *lt = c_loop_type(end_t);
        emit_ind(e); emit(e, "for (%s %s = ", lt, node->as.for_range.var);
        emit_node(e, S, node->as.for_range.start, true);
        emit(e, "; %s < ", node->as.for_range.var);
        emit_node(e, S, node->as.for_range.end, true);
        emit(e, "; %s++) {\n", node->as.for_range.var);
        e->indent++; emit_node(e, S, node->as.for_range.body, false); e->indent--;
        emit_ind(e); emit(e, "}\n"); break;
    }
    case NODE_WHILE:
        emit_ind(e); emit(e, "while ("); emit_node(e, S, node->as.while_stmt.cond, true); emit(e, ") {\n");
        e->indent++; emit_node(e, S, node->as.while_stmt.body, false); e->indent--;
        emit_ind(e); emit(e, "}\n"); break;
    case NODE_RETURN:
        emit_ind(e);
        if (node->as.ret.expr) { emit(e, "return "); emit_node(e, S, node->as.ret.expr, true); emit(e, ";\n"); }
        else emit(e, "return;\n");
        break;
    case NODE_BREAK: emit_ind(e); emit(e, "break;\n"); break;
    case NODE_CONTINUE: emit_ind(e); emit(e, "continue;\n"); break;
    default:
        if (!is_expr) { emit_ind(e); emit_node(e, S, node, true); emit(e, ";\n"); }
        break;
    }
}

/*
 * Pre-declare every assigned local at the top of the generated function.
 *
 * The emitter would otherwise declare a variable inline at its first
 * assignment (NODE_ASSIGN). When that first assignment sits inside an `if`
 * or loop block, the C declaration is scoped to that block, and any later
 * use — in a sibling branch or after the block — fails to compile. Vola's
 * model is that assignment creates a function-local, so we hoist all of
 * them up front (matching how the interpreter slots locals per function).
 *
 * Loop counters (for-range vars) are NOT NODE_ASSIGN nodes, so they are
 * naturally excluded here and remain declared by the `for` statement. The
 * function parameters are pre-marked as declared before this runs, so they
 * are skipped too. Types come from the env populated during type checking.
 */
static void emit_hoist_decls(Emitter *e, VolaState *S, VolaNode *node) {
    if (!node || e->error) return;
    switch (node->kind) {
    case NODE_ASSIGN: {
        const char *name = node->as.assign.name;
        if (!is_decl(e, name)) {
            mk_decl(e, name);
            VolaTypeTag t = te_get(&e->env, name);
            if (t == VOLA_TYPE_VOID) t = VOLA_TYPE_F64;
            emit_ind(e);
            emit(e, "%s %s = 0;\n", c_type_str(t), name);
        }
        emit_hoist_decls(e, S, node->as.assign.value);
        break;
    }
    case NODE_BINARY:
        emit_hoist_decls(e, S, node->as.binary.left);
        emit_hoist_decls(e, S, node->as.binary.right);
        break;
    case NODE_UNARY:
        emit_hoist_decls(e, S, node->as.unary.operand);
        break;
    case NODE_CALL:
        for (int i = 0; i < node->as.call.argc; i++)
            emit_hoist_decls(e, S, node->as.call.args[i]);
        break;
    case NODE_INDEX:
        emit_hoist_decls(e, S, node->as.index_access.object);
        emit_hoist_decls(e, S, node->as.index_access.index);
        break;
    case NODE_INDEX_ASSIGN:
        emit_hoist_decls(e, S, node->as.index_assign.object);
        emit_hoist_decls(e, S, node->as.index_assign.index);
        emit_hoist_decls(e, S, node->as.index_assign.value);
        break;
    case NODE_BLOCK:
        for (int i = 0; i < node->as.block.count; i++)
            emit_hoist_decls(e, S, node->as.block.stmts[i]);
        break;
    case NODE_IF:
        emit_hoist_decls(e, S, node->as.if_stmt.cond);
        emit_hoist_decls(e, S, node->as.if_stmt.then_b);
        emit_hoist_decls(e, S, node->as.if_stmt.else_b);
        break;
    case NODE_FOR_RANGE:
        emit_hoist_decls(e, S, node->as.for_range.start);
        emit_hoist_decls(e, S, node->as.for_range.end);
        emit_hoist_decls(e, S, node->as.for_range.body);
        break;
    case NODE_WHILE:
        emit_hoist_decls(e, S, node->as.while_stmt.cond);
        emit_hoist_decls(e, S, node->as.while_stmt.body);
        break;
    case NODE_RETURN:
        emit_hoist_decls(e, S, node->as.ret.expr);
        break;
    default:
        break;
    }
}

/* ================================================================
 * Platform-specific: compile shared library + load symbol
 * ================================================================ */

static uint64_t hash_mix_bytes(uint64_t h, const void *data, size_t len) {
    const unsigned char *p = data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static uint64_t jit_cache_hash(VolaState *S, const char *c_src, size_t c_len) {
    uint64_t h = vola_hash_bytes(c_src, c_len) ^ (uint64_t)0x56454C4105ULL; /* "VOLA\x05" */
    h = hash_mix_bytes(h, &S->jit_extern_count, sizeof(S->jit_extern_count));
    for (int i = 0; i < S->jit_extern_count; i++) {
        VolaJitExternFn *ext = &S->jit_externs[i];
        uintptr_t ptr = (uintptr_t)ext->fn_ptr;
        size_t name_len = strlen(ext->name);
        h = hash_mix_bytes(h, ext->name, name_len + 1);
        h = hash_mix_bytes(h, &ptr, sizeof(ptr));
        h = hash_mix_bytes(h, &ext->ret_type, sizeof(ext->ret_type));
        h = hash_mix_bytes(h, &ext->param_count, sizeof(ext->param_count));
        h = hash_mix_bytes(h, ext->param_types, sizeof(ext->param_types[0]) * (size_t)ext->param_count);
    }
    return h;
}

#ifdef _WIN32

/* Substitute {out}/{src} (quoted) into a compile-command template. */
static void subst_template(char *dst, size_t dstsz, const char *tmpl,
                           const char *out_path, const char *src_path) {
    size_t di = 0;
    for (size_t i = 0; tmpl[i] && di + 1 < dstsz; ) {
        const char *rep = NULL;
        if (!strncmp(tmpl + i, "{out}", 5)) { rep = out_path; i += 5; }
        else if (!strncmp(tmpl + i, "{src}", 5)) { rep = src_path; i += 5; }
        if (rep) di += snprintf(dst + di, dstsz - di, "\"%s\"", rep);
        else dst[di++] = tmpl[i++];
    }
    dst[di < dstsz ? di : dstsz - 1] = '\0';
}

static int platform_compile_and_load(VolaState *S, VolaJitEntry *entry,
                                     const char *c_src, size_t c_len,
                                     const char *name, bool load) {
    uint64_t hash = jit_cache_hash(S, c_src, c_len);
    entry->hash = hash;
    const char *cache = S->cache_dir ? S->cache_dir : ".vola_cache";
    vola_mkdir(cache);

    char dll_path[512], c_path[512];
    char tmp_dll[600], tmp_c[600];
    snprintf(dll_path, sizeof(dll_path), "%s\\%016llx.dll", cache, (unsigned long long)hash);
    snprintf(c_path, sizeof(c_path), "%s\\%016llx.c", cache, (unsigned long long)hash);

    struct _stat st;
    if (_stat(dll_path, &st) != 0) {
        /* Compile to per-process temp files, then atomically replace the final
         * cache paths via MoveFileEx, so concurrent readers never see a
         * partially written .dll (see the Unix rename() path for rationale). */
        unsigned long uniq = (unsigned long)GetCurrentProcessId();
        snprintf(tmp_dll, sizeof(tmp_dll), "%s\\%016llx.%lu.tmp.dll", cache, (unsigned long long)hash, uniq);
        snprintf(tmp_c, sizeof(tmp_c), "%s\\%016llx.%lu.tmp.c", cache, (unsigned long long)hash, uniq);

        FILE *fp = fopen(tmp_c, "w");
        if (!fp) { vola_error(S, 0, "cannot write %s", tmp_c); return -1; }
        fwrite(c_src, 1, c_len, fp);
        fclose(fp);

        char cmd[2048];
        if (S->jit_compiler) {
            subst_template(cmd, sizeof(cmd), S->jit_compiler, tmp_dll, tmp_c);
        } else {
            /* Try cl.exe first, fall back to gcc */
            int use_msvc = 0;
            STARTUPINFOA si_test; PROCESS_INFORMATION pi_test;
            memset(&si_test, 0, sizeof(si_test)); si_test.cb = sizeof(si_test);
            if (CreateProcessA(NULL, "cl.exe /?", NULL, NULL, FALSE,
                               CREATE_NO_WINDOW, NULL, NULL, &si_test, &pi_test)) {
                WaitForSingleObject(pi_test.hProcess, 1000);
                CloseHandle(pi_test.hProcess); CloseHandle(pi_test.hThread);
                use_msvc = 1;
            }
            if (use_msvc)
                snprintf(cmd, sizeof(cmd), "cl.exe /nologo /O2 /LD /Fe\"%s\" \"%s\" /link /DLL", tmp_dll, tmp_c);
            else
                snprintf(cmd, sizeof(cmd), "gcc -O2 -shared -o \"%s\" \"%s\" -lm", tmp_dll, tmp_c);
        }

        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        HANDLE hReadPipe, hWritePipe;
        CreatePipe(&hReadPipe, &hWritePipe, &sa, 0);
        SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOA si; PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
        si.hStdError = hWritePipe; si.hStdOutput = hWritePipe;
        si.dwFlags = STARTF_USESTDHANDLES;

        BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
        CloseHandle(hWritePipe);
        if (!ok) { vola_error(S, 0, "failed to run compiler"); CloseHandle(hReadPipe); remove(tmp_c); return -1; }

        char compiler_out[2048] = {0}; DWORD nread;
        ReadFile(hReadPipe, compiler_out, sizeof(compiler_out) - 1, &nread, NULL);
        compiler_out[nread] = '\0'; CloseHandle(hReadPipe);

        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD exit_code; GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        if (exit_code != 0) {
            remove(tmp_c); remove(tmp_dll);
            vola_error(S, 0, "compilation failed:\n%s", compiler_out); return -1;
        }

        /* Publish atomically (replace if another process won the race). */
        if (!MoveFileExA(tmp_dll, dll_path, MOVEFILE_REPLACE_EXISTING) && _stat(dll_path, &st) != 0) {
            vola_error(S, 0, "cannot publish %s (error %lu)", dll_path, GetLastError());
            remove(tmp_c); remove(tmp_dll); return -1;
        }
        remove(tmp_dll); /* no-op if the move already consumed it */
        if (!MoveFileExA(tmp_c, c_path, MOVEFILE_REPLACE_EXISTING)) remove(tmp_c);
    }

    if (!load) return 0;   /* precompile: cache is warm, don't load */

    HMODULE hmod = LoadLibraryA(dll_path);
    if (!hmod) { vola_error(S, 0, "LoadLibrary failed for %s (error %lu)", dll_path, GetLastError()); return -1; }

    char sym[256]; snprintf(sym, sizeof(sym), "vola_%s", name);
    FARPROC fn_ptr = GetProcAddress(hmod, sym);
    if (!fn_ptr) { vola_error(S, 0, "GetProcAddress '%s' failed", sym); FreeLibrary(hmod); return -1; }

    entry->dl_handle = (void*)hmod;
    entry->fn_ptr = (void*)fn_ptr;

    /* Wire up extern function pointers */
    if (S->jit_extern_count > 0) {
        typedef void (*VolaInitExternsFn)(void**);
        VolaInitExternsFn init_fn = (VolaInitExternsFn)GetProcAddress(hmod, "__vola_init_externs");
        if (init_fn) {
            void **tbl = vola_alloc(S, sizeof(void*) * S->jit_extern_count);
            if (!tbl) return -1;
            for (int i = 0; i < S->jit_extern_count; i++)
                tbl[i] = S->jit_externs[i].fn_ptr;
            init_fn(tbl);
            vola_free(S, tbl);
        }
    }

    return 0;
}

#else /* Unix */

/* Tokenize the compile-command template into argv, substituting {out}/{src}.
   Whitespace-separated; tokens are not unquoted (cache paths are hash-named).
   Returns false on overflow or an empty command. */
static bool build_compile_argv(VolaState *S, char *buf, size_t bufsz,
                               const char *out_path, const char *src_path,
                               char **argv, int max_argv) {
    const char *tmpl = S->jit_compiler ? S->jit_compiler
                                       : "cc -O2 -shared -fPIC -o {out} {src} -lm";
    size_t n = strlen(tmpl);
    if (n + 1 > bufsz) return false;
    memcpy(buf, tmpl, n + 1);
    int argc = 0;
    char *p = buf;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
        if (argc >= max_argv - 1) return false;
        if (!strcmp(start, "{out}")) argv[argc++] = (char *)out_path;
        else if (!strcmp(start, "{src}")) argv[argc++] = (char *)src_path;
        else argv[argc++] = start;
    }
    argv[argc] = NULL;
    return argc > 0;
}

static int platform_compile_and_load(VolaState *S, VolaJitEntry *entry,
                                     const char *c_src, size_t c_len,
                                     const char *name, bool load) {
    uint64_t hash = jit_cache_hash(S, c_src, c_len);
    entry->hash = hash;
    const char *cache = S->cache_dir ? S->cache_dir : ".vola_cache";
    vola_mkdir(cache);

    char so_path[512], c_path[512];
    char tmp_so[600], tmp_c[600];
    snprintf(so_path, sizeof(so_path), "%s/%016lx" VOLA_LIB_EXT, cache, (unsigned long)hash);
    snprintf(c_path, sizeof(c_path), "%s/%016lx.c", cache, (unsigned long)hash);

    struct stat st;
    if (stat(so_path, &st) != 0) {
        /* Compile to per-process temp files, then atomically rename onto the
         * final cache paths. rename() is atomic within a filesystem on POSIX,
         * so a concurrent reader (e.g. another MPI rank sharing the cache dir)
         * sees either no file or a fully written one — never a partial .so. */
        long uniq = (long)getpid();
        snprintf(tmp_c, sizeof(tmp_c), "%s/%016lx.%ld.tmp.c", cache, (unsigned long)hash, uniq);
        snprintf(tmp_so, sizeof(tmp_so), "%s/%016lx.%ld.tmp" VOLA_LIB_EXT, cache, (unsigned long)hash, uniq);

        FILE *fp = fopen(tmp_c, "w");
        if (!fp) { vola_error(S, 0, "cannot write %s: %s", tmp_c, strerror(errno)); return -1; }
        fwrite(c_src, 1, c_len, fp);
        fclose(fp);

        char cc_tmpl[1024]; char *cc_argv[64];
        if (!build_compile_argv(S, cc_tmpl, sizeof cc_tmpl, tmp_so, tmp_c, cc_argv, 64)) {
            vola_error(S, 0, "invalid @jit compiler command"); remove(tmp_c); return -1;
        }

        int pipefd[2];
        if (pipe(pipefd) != 0) { vola_error(S, 0, "pipe failed"); remove(tmp_c); return -1; }
        pid_t pid = fork();
        if (pid < 0) { vola_error(S, 0, "fork failed"); close(pipefd[0]); close(pipefd[1]); remove(tmp_c); return -1; }
        if (pid == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            dup2(pipefd[1], STDERR_FILENO);
            close(pipefd[1]);
            execvp(cc_argv[0], cc_argv);
            _exit(127);
        }
        close(pipefd[1]);
        char compiler_out[2048] = {0};
        ssize_t nr = read(pipefd[0], compiler_out, sizeof(compiler_out) - 1);
        if (nr > 0) compiler_out[nr] = '\0';
        close(pipefd[0]);
        int status; waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            remove(tmp_c); remove(tmp_so);
            vola_error(S, 0, "compilation failed:\n%s", compiler_out); return -1;
        }

        /* Publish the shared object atomically. If another process won the
         * race and already published it (identical content, same hash), that
         * is fine — just drop our temp copy. */
        if (rename(tmp_so, so_path) != 0 && stat(so_path, &st) != 0) {
            vola_error(S, 0, "cannot publish %s: %s", so_path, strerror(errno));
            remove(tmp_c); remove(tmp_so); return -1;
        }
        remove(tmp_so); /* no-op if the rename already moved it */
        /* Keep the generated C next to the .so for debugging (best effort). */
        if (rename(tmp_c, c_path) != 0) remove(tmp_c);
    }

    if (!load) return 0;   /* precompile: cache is warm, don't dlopen */

    void *handle = dlopen(so_path, RTLD_NOW);
    if (!handle) { vola_error(S, 0, "dlopen failed: %s", dlerror()); return -1; }
    char sym[256]; snprintf(sym, sizeof(sym), "vola_%s", name);
    void *fn_ptr = dlsym(handle, sym);
    if (!fn_ptr) { vola_error(S, 0, "dlsym '%s' failed: %s", sym, dlerror()); dlclose(handle); return -1; }
    entry->dl_handle = handle;
    entry->fn_ptr = fn_ptr;

    /* Wire up extern function pointers */
    if (S->jit_extern_count > 0) {
        void (*init_fn)(void**);
        *(void**)&init_fn = dlsym(handle, "__vola_init_externs");
        if (init_fn) {
            void **tbl = vola_alloc(S, sizeof(void*) * S->jit_extern_count);
            if (!tbl) return -1;
            for (int i = 0; i < S->jit_extern_count; i++)
                tbl[i] = S->jit_externs[i].fn_ptr;
            init_fn(tbl);
            vola_free(S, tbl);
        }
    }

    return 0;
}

#endif /* _WIN32 */

/* ── Compile one @jit function ──────────────────────────── */

int vola_jit_compile_one(VolaState *S, const char *name, bool load) {
    VolaJitEntry *entry = NULL;
    for (int i = 0; i < S->jit_count; i++)
        if (!strcmp(S->jit_entries[i].name, name)) { entry = &S->jit_entries[i]; break; }
    if (!entry) { vola_error(S, 0, "@jit '%s' not found", name); return -1; }
    if (entry->fn_ptr) return 0;   /* already compiled and loaded */

    /* Re-parse from stored source text using a temporary parse state.
       This avoids swapping S->arena which is unsafe if GC triggers. */
    size_t src_len = strlen(entry->source_text);
    char *jit_src = vola_alloc(S, 5 + src_len + 1);
    if (!jit_src) return -1;
    memcpy(jit_src, "@jit\n", 5);
    memcpy(jit_src + 5, entry->source_text, src_len + 1);

    /* Use a minimal temporary state for parsing only */
    VolaState tmp_state;
    memset(&tmp_state, 0, sizeof(tmp_state));
    tmp_state.allocator = S->allocator;
    vola_arena_init(&tmp_state.arena, &tmp_state);

    VolaNode *ast = vola_parse(&tmp_state, jit_src);
    vola_free(S, jit_src);

    if (!ast || tmp_state.has_error) {
        /* Copy error to the real state */
        if (tmp_state.has_error) {
            S->has_error = true;
            memcpy(S->error_buf, tmp_state.error_buf, sizeof(S->error_buf));
        }
        vola_arena_free(&tmp_state.arena);
        return -1;
    }

    VolaNode *decl = NULL;
    if (ast->kind == NODE_BLOCK && ast->as.block.count > 0)
        decl = ast->as.block.stmts[0];
    if (!decl || decl->kind != NODE_FN_DECL) {
        vola_error(S, 0, "@jit: failed to re-parse '%s'", name);
        vola_arena_free(&tmp_state.arena);
        return -1;
    }

    /* Type check */
    TypeEnv env = { .n = 0 };
    for (int i = 0; i < decl->as.fn_decl.param_count; i++)
        te_set(&env, decl->as.fn_decl.typed_params[i].name, decl->as.fn_decl.typed_params[i].type);
    VolaTypeTag body_type = infer_type(S, decl->as.fn_decl.body, &env, decl->as.fn_decl.return_type);
    if (!S->has_error)
        require_assignable(S, decl->line, decl->as.fn_decl.return_type, body_type, "implicit return");
    if (S->has_error) { vola_arena_free(&tmp_state.arena); return -1; }

    /* Record the kernel signature so callers (e.g. bmap) can validate it
       before casting the bare function pointer to a concrete prototype. */
    entry->ret_type = decl->as.fn_decl.return_type;
    entry->param_count = decl->as.fn_decl.param_count;
    for (int i = 0; i < decl->as.fn_decl.param_count && i < 16; i++)
        entry->param_types[i] = decl->as.fn_decl.typed_params[i].type;

    /* Emit C */
    Emitter e = {0};
    e.S = S;
    e.cap = 4096; e.buf = vola_alloc(S, e.cap); e.len = 0; e.indent = 1;
    if (!e.buf) { vola_arena_free(&tmp_state.arena); return -1; }
    e.env = env; e.ndecl = 0; e.error = false;
    for (int i = 0; i < decl->as.fn_decl.param_count; i++)
        mk_decl(&e, decl->as.fn_decl.params[i]);

    emit(&e, "#include <math.h>\n#include <stdint.h>\n#include <stdbool.h>\n");
    emit(&e, "#ifdef _WIN32\n");
    emit(&e, "#define VOLA_EXPORT __declspec(dllexport)\n");
    emit(&e, "#else\n");
    emit(&e, "#define VOLA_EXPORT\n");
    emit(&e, "#endif\n\n");

    /* Emit extern function pointer globals + init function */
    if (S->jit_extern_count > 0) {
        for (int i = 0; i < S->jit_extern_count; i++) {
            VolaJitExternFn *ext = &S->jit_externs[i];
            emit(&e, "static %s (*__ext_%s)(", c_type_str_bare(ext->ret_type), ext->name);
            for (int j = 0; j < ext->param_count; j++) {
                if (j) emit(&e, ", ");
                emit(&e, "%s", c_type_str_bare(ext->param_types[j]));
            }
            emit(&e, ") = 0;\n");
        }
        emit(&e, "\nVOLA_EXPORT void __vola_init_externs(void** __tbl) {\n");
        for (int i = 0; i < S->jit_extern_count; i++) {
            VolaJitExternFn *ext = &S->jit_externs[i];
            emit(&e, "    __ext_%s = (%s(*)(", ext->name, c_type_str_bare(ext->ret_type));
            for (int j = 0; j < ext->param_count; j++) {
                if (j) emit(&e, ", ");
                emit(&e, "%s", c_type_str_bare(ext->param_types[j]));
            }
            emit(&e, "))__tbl[%d];\n", i);
        }
        emit(&e, "}\n\n");
    }

    /* Function signature */
    emit(&e, "VOLA_EXPORT %s vola_%s(", c_type_str(decl->as.fn_decl.return_type), name);
    for (int i = 0; i < decl->as.fn_decl.param_count; i++) {
        if (i) emit(&e, ", ");
        VolaTypeTag pt = decl->as.fn_decl.typed_params[i].type;
        emit(&e, "%s %s", c_type_str(pt), decl->as.fn_decl.params[i]);
    }
    emit(&e, ") {\n");
    emit_hoist_decls(&e, S, decl->as.fn_decl.body);
    emit_node(&e, S, decl->as.fn_decl.body, true);
    emit(&e, "}\n");

    vola_arena_free(&tmp_state.arena);
    if (S->has_error) { vola_free(S, e.buf); return -1; }

    int result = platform_compile_and_load(S, entry, e.buf, e.len, name, load);
    vola_free(S, e.buf);
    return result;
}
