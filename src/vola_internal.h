/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — Internal shared types
 */
#ifndef VOLA_INTERNAL_H
#define VOLA_INTERNAL_H

#include "vola.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ── Runtime object layouts ─────────────────────────────── */

typedef enum { GC_STRING, GC_LIST, GC_MAP, GC_FN, GC_SCOPE, GC_OBJECT, GC_BUFFER } VolaGcKind;

struct VolaGcObj {
    VolaGcObj *gc_next;
    VolaGcKind gc_kind;
    bool      gc_mark;
};

struct VolaStringData {
    VolaGcObj gc;
    char    *data;
    uint32_t len;
    uint32_t hash;
};

struct VolaListData {
    VolaGcObj gc;
    VolaState *owner;
    VolaVal  *items;
    int      count;
    int      cap;
};

struct VolaMapEntry {
    VolaVal   key;
    VolaVal   value;
    uint32_t hash;
    bool     occupied;
};

struct VolaMapData {
    VolaGcObj     gc;
    VolaState     *owner;
    VolaMapEntry *entries;
    uint32_t     capacity;
    uint32_t     count;
};

struct VolaFnData {
    VolaGcObj   gc;
    VolaChunk  *chunk;
    VolaVal    *upvalues;
    int        n_upvalues;
    VolaNode   *decl;
    VolaScope  *closure;
};

struct VolaObjData {
    VolaGcObj     gc;
    VolaObjType  *type;
    void        *data;
};

struct VolaBufferData {
    VolaGcObj    gc;
    VolaState   *owner;
    VolaTypeTag  elem_type;   /* VOLA_TYPE_F64 / F32 / I32 / I64 */
    void        *data;        /* contiguous backing store, count*elem_size bytes */
    int          count;
};

/* ── Arena allocator ────────────────────────────────────── */

#define VOLA_ARENA_BLOCK_SIZE (64 * 1024)

typedef struct VolaArenaBlock {
    struct VolaArenaBlock *next;
    size_t                used;
    size_t                capacity;
    char                  data[];
} VolaArenaBlock;

typedef struct {
    VolaArenaBlock *head;
    VolaState      *owner;
} VolaArena;

void  vola_arena_init(VolaArena *a, VolaState *owner);
void *vola_arena_alloc(VolaArena *a, size_t size);
char *vola_arena_strdup(VolaArena *a, const char *s, size_t len);
void  vola_arena_free(VolaArena *a);

/* ── Token types ────────────────────────────────────────── */

typedef enum {
    TOK_INT, TOK_FLOAT, TOK_STRING,
    TOK_IDENT, TOK_FN, TOK_IF, TOK_ELSE, TOK_FOR, TOK_WHILE, TOK_IN,
    TOK_RETURN, TOK_TRUE, TOK_FALSE, TOK_NULL, TOK_BREAK, TOK_CONTINUE,
    TOK_AT_JIT,
    TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_SLASHSLASH, TOK_PERCENT,
    TOK_EQ, TOK_NEQ, TOK_LT, TOK_GT, TOK_LE, TOK_GE,
    TOK_AND, TOK_OR, TOK_BANG, TOK_TILDE,
    TOK_ASSIGN, TOK_PLUS_EQ, TOK_MINUS_EQ, TOK_STAR_EQ, TOK_SLASH_EQ, TOK_SLASHSLASH_EQ, TOK_PERCENT_EQ,
    TOK_LBRACE, TOK_RBRACE, TOK_LPAREN, TOK_RPAREN,
    TOK_LBRACKET, TOK_RBRACKET,
    TOK_COLON, TOK_COMMA, TOK_DOT, TOK_DOTDOT, TOK_ARROW,
    TOK_STRING_PART, TOK_INTERP_START, TOK_INTERP_END,
    TOK_NEWLINE, TOK_EOF, TOK_ERROR,
} VolaTokenKind;

typedef struct {
    VolaTokenKind  kind;
    const char   *start;
    uint32_t      length;
    uint32_t      line;
    uint32_t      col;
} VolaToken;

/* ── JIT type tags (defined in vola.h) ──────────────────── */

typedef struct {
    char      *name;
    VolaTypeTag type;
} VolaTypedParam;

/* ── AST nodes ──────────────────────────────────────────── */

typedef enum {
    NODE_INT_LIT, NODE_FLOAT_LIT, NODE_BOOL_LIT, NODE_NULL_LIT,
    NODE_STRING_LIT, NODE_STR_INTERP,
    NODE_IDENT, NODE_ASSIGN, NODE_BINARY, NODE_UNARY,
    NODE_CALL, NODE_INDEX, NODE_INDEX_ASSIGN, NODE_FIELD,
    NODE_BLOCK, NODE_IF, NODE_FOR_RANGE, NODE_FOR_ITER,
    NODE_WHILE, NODE_BREAK, NODE_CONTINUE, NODE_RETURN,
    NODE_FN_DECL, NODE_LIST, NODE_MAP,
    NODE_METHOD_CALL,
} VolaNodeKind;

struct VolaNode {
    VolaNodeKind kind;
    uint32_t    line;
    uint32_t    col;
    union {
        int64_t ival;
        double  fval;
        bool    bval;
        char   *sval;

        struct { VolaNode **parts; int count; } str_interp;
        struct { char *name; VolaNode *value; } assign;
        struct { VolaTokenKind op; VolaNode *left; VolaNode *right; } binary;
        struct { VolaTokenKind op; VolaNode *operand; } unary;
        struct { VolaNode *callee; VolaNode **args; int argc; } call;
        struct { VolaNode *object; VolaNode *index; } index_access;
        struct { VolaNode *object; VolaNode *index; VolaNode *value; } index_assign;
        struct { VolaNode *object; char *name; } field;
        struct { VolaNode **stmts; int count; } block;
        struct { VolaNode *cond; VolaNode *then_b; VolaNode *else_b; } if_stmt;
        struct { char *var; VolaNode *start; VolaNode *end; VolaNode *body; } for_range;
        struct { char *var; char *var2; /* NULL or second var for map iter */ VolaNode *iter; VolaNode *body; } for_iter;
        struct { VolaNode *cond; VolaNode *body; } while_stmt;
        struct { VolaNode *expr; } ret;

        struct {
            char          *name;
            char         **params;
            int            param_count;
            VolaNode       *body;
            bool           is_jit;
            VolaTypedParam *typed_params;
            VolaTypeTag     return_type;
            const char    *source_start;
            uint32_t       source_len;
        } fn_decl;

        struct { VolaNode **elems; int count; } list;
        struct { char **keys; VolaNode **vals; int count; } map;
        struct { VolaNode *object; char *method; VolaNode **args; int argc; } method_call;
    } as;
};

/* ── Scope (hash table) ─────────────────────────────────── */

typedef struct {
    char    *name;
    uint32_t hash;
    VolaVal   value;
    bool     occupied;
} VolaBinding;

struct VolaScope {
    VolaGcObj     gc;
    VolaState    *owner;
    VolaBinding  *entries;
    uint32_t     capacity;
    uint32_t     count;
    VolaScope    *parent;
};

/* ── Bytecode opcodes ───────────────────────────────────── */

typedef enum {
    OP_CONST,        /* u16: constant pool index */
    OP_NULL, OP_TRUE, OP_FALSE,
    OP_POP,
    OP_GET_LOCAL,    /* u8: stack slot */
    OP_SET_LOCAL,    /* u8: stack slot */
    OP_GET_UPVALUE,  /* u8: upvalue index */
    OP_GET_GLOBAL,   /* u16: name constant index */
    OP_SET_GLOBAL,   /* u16: name constant index */
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD,
    OP_EQ, OP_NEQ, OP_LT, OP_GT, OP_LE, OP_GE,
    OP_NEGATE, OP_NOT, OP_BIT_NOT,
    OP_JUMP,         /* i16: forward offset */
    OP_JUMP_IF_FALSE,/* i16: forward offset (pops condition) */
    OP_LOOP,         /* u16: backward offset */
    OP_CALL,         /* u8: argc */
    OP_METHOD_CALL,  /* u16: name idx, then u8: argc */
    OP_RETURN,
    OP_GET_FIELD,    /* u16: name constant index */
    OP_GET_INDEX,
    OP_SET_INDEX,
    OP_LIST,         /* u16: element count */
    OP_MAP,          /* u16: pair count */
    OP_CONCAT,       /* u8: part count */
    OP_CLOSURE,      /* u16: chunk constant idx, then N*(is_local:u8, index:u8) */
} OpCode;

/* ── Bytecode chunk ─────────────────────────────────────── */

typedef struct VolaChunk {
    VolaState  *owner;
    uint8_t    *code;
    int         code_count, code_cap;
    VolaVal     *constants;
    int         const_count, const_cap;
    uint16_t   *lines;
    int         arity;
    int         n_upvalues;
    char       *name;
} VolaChunk;

/* ── Call frame ─────────────────────────────────────────── */

typedef struct {
    VolaFnData  *closure;
    VolaChunk   *chunk;
    uint8_t    *ip;
    VolaVal     *slots;
} CallFrame;

#define VOLA_STACK_MAX  2048
#define VOLA_FRAMES_MAX 64

/* ── Flow control ───────────────────────────────────────── */

typedef enum { FLOW_NORMAL, FLOW_BREAK, FLOW_CONTINUE, FLOW_RETURN } VolaFlow;

/* ── JIT extern (host C function callable from @jit) ───── */

typedef struct {
    char       *name;
    void       *fn_ptr;       /* native C function pointer */
    VolaTypeTag  ret_type;
    int         param_count;
    VolaTypeTag  param_types[16];
} VolaJitExternFn;

/* ── JIT entry ──────────────────────────────────────────── */

typedef struct {
    char     *name;
    char     *source_text;
    void     *dl_handle;
    void     *fn_ptr;
    uint64_t  hash;
    /* Signature, captured at compile time (valid once fn_ptr is set). */
    VolaTypeTag ret_type;
    int         param_count;
    VolaTypeTag param_types[16];
} VolaJitEntry;

/* ── VolaState ───────────────────────────────────────────── */

struct VolaState {
    VolaAllocator allocator;
    VolaScope    *global;
    VolaArena     arena;
    char         error_buf[1024];
    bool         has_error;

    /* Execution budget (interpreter instructions). 0 = unlimited. */
    uint64_t     op_limit;
    uint64_t     op_count;

    /* VM */
    VolaVal       vm_stack[VOLA_STACK_MAX];
    VolaVal      *vm_sp;
    CallFrame    frames[VOLA_FRAMES_MAX];
    int          frame_count;

    /* Global variable fast-access table */
    VolaVal      *gvals;       /* indexed by global slot */
    char       **gnames;      /* parallel array: name for each slot */
    int          gval_count;
    int          gval_cap;

    /* GC */
    VolaGcObj    *gc_all;
    size_t       gc_count;
    size_t       gc_threshold;
    VolaVal      *gc_temps;
    int          gc_temp_count;
    int          gc_temp_cap;

    /* String intern table (open addressing). Holds weak pointers to live
       GC_STRING objects for O(1) dedup; rebuilt from survivors after each
       sweep, so it never roots strings and never dangles. */
    VolaStringData **intern;
    uint32_t        intern_cap;
    uint32_t        intern_count;

    /* @jit */
    VolaJitEntry *jit_entries;
    int          jit_count;
    int          jit_cap;
    char        *cache_dir;
    char        *jit_compiler;   /* compile command template; NULL = built-in default */

    /* @jit extern functions (host C functions callable from generated code) */
    VolaJitExternFn *jit_externs;
    int             jit_extern_count;
    int             jit_extern_cap;
};

/* ── Public internal API ────────────────────────────────── */

VolaNode *vola_node_new(VolaArena *a, VolaNodeKind kind, uint32_t line, uint32_t col);
VolaNode *vola_parse(VolaState *S, const char *source);
int      vola_jit_register(VolaState *S, const char *name, const char *src, uint32_t len);
int      vola_jit_compile_one(VolaState *S, const char *name, bool load);

void     vola_error(VolaState *S, uint32_t line, const char *fmt, ...);
uint64_t vola_hash_bytes(const char *data, size_t len);
void    *vola_alloc(VolaState *S, size_t size);
void    *vola_calloc(VolaState *S, size_t count, size_t size);
void    *vola_realloc_mem(VolaState *S, void *ptr, size_t size);
char    *vola_strdup_mem(VolaState *S, const char *s);
void     vola_free(VolaState *S, void *ptr);

/* GC */
void     vola_gc_maybe_collect(VolaState *S);
void     vola_gc_push_temp(VolaState *S, VolaVal v);
void     vola_gc_pop_temps(VolaState *S, int n);

/* Scope */
VolaScope *vola_scope_new(VolaState *S, VolaScope *parent, uint32_t init_cap);
void      vola_scope_define(VolaScope *scope, const char *name, VolaVal val);
void      vola_scope_set(VolaScope *scope, const char *name, VolaVal val);
bool      vola_scope_get(VolaScope *scope, const char *name, VolaVal *out);

/* Values */
VolaVal  vola_val_null(void);
VolaVal  vola_val_bool(bool b);
VolaVal  vola_val_i64(int64_t v);
VolaVal  vola_val_f64(double v);
VolaVal  vola_val_string_new(VolaState *S, const char *s, size_t len);
VolaVal  vola_val_list_new(VolaState *S);
VolaVal  vola_val_map_new(VolaState *S);
VolaVal  vola_val_fn_new(VolaState *S, VolaNode *decl, VolaScope *closure);
VolaVal  vola_val_object_new(VolaState *S, VolaObjType *type, void *data);
VolaVal  vola_val_buffer_new(VolaState *S, VolaTypeTag elem_type, int count);
VolaVal  vola_buffer_get_idx(VolaVal buf, int index);
bool     vola_buffer_set_idx(VolaVal buf, int index, VolaVal val);

bool    vola_val_truthy(VolaVal v);
void    vola_val_print(VolaVal v, FILE *out);
char   *vola_val_to_string(VolaState *S, VolaVal v, size_t *len_out);
double  vola_val_as_number(VolaVal v);

void    vola_list_push(VolaVal list, VolaVal item);
VolaVal  vola_list_get(VolaVal list, int index);
bool    vola_list_set(VolaVal list, int index, VolaVal val);
int     vola_list_len(VolaVal list);
void    vola_map_set(VolaVal map, VolaState *S, const char *key, VolaVal val);
VolaVal  vola_map_get(VolaVal map, const char *key);

/* Bytecode */
VolaChunk *vola_chunk_new(VolaState *S, const char *name, int arity);
void      vola_chunk_free(VolaChunk *c);
void      vola_chunk_emit_byte(VolaChunk *c, uint8_t byte, uint16_t line);
void      vola_chunk_emit_u16(VolaChunk *c, uint16_t val, uint16_t line);
int       vola_chunk_add_const(VolaChunk *c, VolaVal val);
VolaChunk *vola_compile(VolaState *S, VolaNode *ast, const char *source);
int       vola_vm_run(VolaState *S);
void      vola_chunk_disasm(VolaChunk *c, const char *label);

#endif /* VOLA_INTERNAL_H */
