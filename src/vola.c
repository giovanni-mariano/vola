/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — Small Fast Embeddable Programming Language
 * Single-file implementation: arena, GC, values, scopes, lexer, parser, interpreter, API
 */
#include "vola_internal.h"
#include <math.h>
#include <ctype.h>
#include <inttypes.h>
#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#else
  #include <dlfcn.h>
#endif

/* ================================================================
 * Arena allocator
 * ================================================================ */

void vola_arena_init(VolaArena *a, VolaState *owner) { a->head = NULL; a->owner = owner; }

void *vola_arena_alloc(VolaArena *a, size_t size) {
    size = (size + 7) & ~(size_t)7;
    VolaArenaBlock *b = a->head;
    if (!b || b->used + size > b->capacity) {
        size_t cap = VOLA_ARENA_BLOCK_SIZE;
        if (size > cap) cap = size;
        b = a->owner ? vola_alloc(a->owner, sizeof(VolaArenaBlock) + cap) : malloc(sizeof(VolaArenaBlock) + cap);
        if (!b) return NULL;
        b->next = a->head;
        b->used = 0;
        b->capacity = cap;
        a->head = b;
    }
    void *ptr = b->data + b->used;
    b->used += size;
    return ptr;
}

char *vola_arena_strdup(VolaArena *a, const char *s, size_t len) {
    char *c = vola_arena_alloc(a, len + 1);
    if (!c) return NULL;
    memcpy(c, s, len);
    c[len] = '\0';
    return c;
}

void vola_arena_free(VolaArena *a) {
    VolaArenaBlock *b = a->head;
    while (b) {
        VolaArenaBlock *n = b->next;
        if (a->owner) vola_free(a->owner, b);
        else free(b);
        b = n;
    }
    a->head = NULL;
}

/* ================================================================
 * Utilities
 * ================================================================ */

static void *sys_malloc(void *userdata, size_t size) {
    (void)userdata;
    return malloc(size);
}

static void *sys_realloc(void *userdata, void *ptr, size_t size) {
    (void)userdata;
    return realloc(ptr, size);
}

static void sys_free(void *userdata, void *ptr) {
    (void)userdata;
    free(ptr);
}

static VolaAllocator default_allocator(void) {
    VolaAllocator a = { sys_malloc, sys_realloc, sys_free, NULL };
    return a;
}

void vola_error(VolaState *S, uint32_t line, const char *fmt, ...) {
    if (S->has_error) return;
    S->has_error = true;
    int off = 0;
    if (line > 0) off = snprintf(S->error_buf, sizeof(S->error_buf), "line %u: ", line);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(S->error_buf + off, sizeof(S->error_buf) - off, fmt, ap);
    va_end(ap);
}

void *vola_alloc(VolaState *S, size_t size) {
    if (size == 0) size = 1;
    void *ptr = S->allocator.malloc_fn(S->allocator.userdata, size);
    if (!ptr) vola_error(S, 0, "out of memory");
    return ptr;
}

void *vola_calloc(VolaState *S, size_t count, size_t size) {
    if (size && count > SIZE_MAX / size) {
        vola_error(S, 0, "out of memory");
        return NULL;
    }
    size_t total = count * size;
    void *ptr = vola_alloc(S, total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

void *vola_realloc_mem(VolaState *S, void *ptr, size_t size) {
    if (size == 0) size = 1;
    void *new_ptr = S->allocator.realloc_fn(S->allocator.userdata, ptr, size);
    if (!new_ptr) vola_error(S, 0, "out of memory");
    return new_ptr;
}

char *vola_strdup_mem(VolaState *S, const char *s) {
    size_t len = strlen(s);
    char *copy = vola_alloc(S, len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len + 1);
    return copy;
}

void vola_free(VolaState *S, void *ptr) {
    if (!ptr) return;
    S->allocator.free_fn(S->allocator.userdata, ptr);
}

uint64_t vola_hash_bytes(const char *data, size_t len) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)(unsigned char)data[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint32_t)(unsigned char)*s; h *= 16777619u; }
    return h;
}

static uint32_t hash_bytes32(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint32_t)(unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

/* ================================================================
 * GC — mark and sweep
 * ================================================================ */

static void gc_register(VolaState *S, VolaGcObj *obj, VolaGcKind kind) {
    obj->gc_next = S->gc_all;
    obj->gc_kind = kind;
    obj->gc_mark = false;
    S->gc_all = obj;
    S->gc_count++;
}

void vola_gc_push_temp(VolaState *S, VolaVal v) {
    if (S->gc_temp_count >= S->gc_temp_cap) {
        S->gc_temp_cap = S->gc_temp_cap < 16 ? 16 : S->gc_temp_cap * 2;
        VolaVal *temps = vola_realloc_mem(S, S->gc_temps, sizeof(VolaVal) * S->gc_temp_cap);
        if (!temps) return;
        S->gc_temps = temps;
    }
    S->gc_temps[S->gc_temp_count++] = v;
}

void vola_gc_pop_temps(VolaState *S, int n) {
    S->gc_temp_count -= n;
    if (S->gc_temp_count < 0) S->gc_temp_count = 0;
}

static void gc_mark_val(VolaVal v);
static void gc_mark_scope(VolaScope *s);
static void intern_rebuild(VolaState *S);

static void gc_mark_obj(VolaGcObj *obj) {
    if (!obj || obj->gc_mark) return;
    obj->gc_mark = true;
    switch (obj->gc_kind) {
    case GC_STRING: break;
    case GC_LIST: {
        VolaListData *ld = (VolaListData *)obj;
        for (int i = 0; i < ld->count; i++) gc_mark_val(ld->items[i]);
        break;
    }
    case GC_MAP: {
        VolaMapData *md = (VolaMapData *)obj;
        for (uint32_t i = 0; i < md->capacity; i++) {
            if (!md->entries[i].occupied) continue;
            gc_mark_val(md->entries[i].key);
            gc_mark_val(md->entries[i].value);
        }
        break;
    }
    case GC_FN: {
        VolaFnData *fd = (VolaFnData *)obj;
        if (fd->closure) gc_mark_scope(fd->closure);
        for (int i = 0; i < fd->n_upvalues; i++) gc_mark_val(fd->upvalues[i]);
        break;
    }
    case GC_SCOPE:
        gc_mark_scope((VolaScope *)obj);
        break;
    case GC_OBJECT:
        break; /* opaque host data — no Vola values to trace */
    case GC_BUFFER:
        break; /* flat numeric data — no Vola values to trace */
    }
}

static void gc_mark_val(VolaVal v) {
    switch (v.kind) {
    case VAL_STRING: gc_mark_obj(&v.as.str->gc); break;
    case VAL_LIST:   gc_mark_obj(&v.as.list->gc); break;
    case VAL_MAP:    gc_mark_obj(&v.as.map->gc); break;
    case VAL_FN:     gc_mark_obj(&v.as.fn->gc); break;
    case VAL_OBJECT: gc_mark_obj(&v.as.obj->gc); break;
    default: break;
    }
}

static void gc_mark_scope(VolaScope *s) {
    if (!s || s->gc.gc_mark) return;
    s->gc.gc_mark = true;
    for (uint32_t i = 0; i < s->capacity; i++) {
        if (s->entries[i].occupied) gc_mark_val(s->entries[i].value);
    }
    if (s->parent) gc_mark_scope(s->parent);
}

static void gc_free_obj(VolaState *S, VolaGcObj *obj) {
    switch (obj->gc_kind) {
    case GC_STRING: vola_free(S, ((VolaStringData *)obj)->data); break;
    case GC_LIST:   vola_free(S, ((VolaListData *)obj)->items); break;
    case GC_MAP:    vola_free(S, ((VolaMapData *)obj)->entries); break;
    case GC_FN:     vola_free(S, ((VolaFnData *)obj)->upvalues); break;
    case GC_OBJECT: {
        VolaObjData *o = (VolaObjData *)obj;
        if (o->type && o->type->destroy) o->type->destroy(o->data);
        break;
    }
    case GC_BUFFER: vola_free(S, ((VolaBufferData *)obj)->data); break;
    case GC_SCOPE: {
        VolaScope *s = (VolaScope *)obj;
        for (uint32_t i = 0; i < s->capacity; i++)
            if (s->entries[i].occupied) vola_free(S, s->entries[i].name);
        vola_free(S, s->entries);
        break;
    }
    }
    vola_free(S, obj);
}

static void gc_collect(VolaState *S) {
    /* Mark */
    gc_mark_scope(S->global);
    for (int i = 0; i < S->gc_temp_count; i++) gc_mark_val(S->gc_temps[i]);
    /* Mark global variable table */
    for (int i = 0; i < S->gval_count; i++) gc_mark_val(S->gvals[i]);
    /* Mark VM stack */
    for (VolaVal *v = S->vm_stack; v < S->vm_sp; v++) gc_mark_val(*v);
    /* Mark call frame closures and chunk constants */
    for (int i = 0; i < S->frame_count; i++) {
        if (S->frames[i].closure) gc_mark_obj(&S->frames[i].closure->gc);
        /* Mark all constants in active chunks (string names used by OP_GET_GLOBAL etc.) */
        VolaChunk *ch = S->frames[i].chunk;
        if (ch) {
            for (int j = 0; j < ch->const_count; j++) gc_mark_val(ch->constants[j]);
        }
    }

    /* Sweep */
    VolaGcObj **p = &S->gc_all;
    size_t freed = 0;
    while (*p) {
        if (!(*p)->gc_mark) {
            VolaGcObj *dead = *p;
            *p = dead->gc_next;
            gc_free_obj(S, dead);
            freed++;
        } else {
            (*p)->gc_mark = false;
            p = &(*p)->gc_next;
        }
    }
    S->gc_count -= freed;
    S->gc_threshold = S->gc_count < 128 ? 256 : S->gc_count * 2;

    /* Resync the intern table to the surviving strings. */
    intern_rebuild(S);
}

void vola_gc_maybe_collect(VolaState *S) {
    if (S->gc_count >= S->gc_threshold) gc_collect(S);
}

/* ================================================================
 * Values
 * ================================================================ */

VolaVal vola_val_null(void) { return (VolaVal){ .kind = VAL_NULL, .as.ival = 0 }; }
VolaVal vola_val_bool(bool b) { return (VolaVal){ .kind = VAL_BOOL, .as.bval = b }; }
VolaVal vola_val_i64(int64_t v) { return (VolaVal){ .kind = VAL_I64, .as.ival = v }; }
VolaVal vola_val_f64(double v) { return (VolaVal){ .kind = VAL_F64, .as.fval = v }; }

/* String interning: short strings (identifiers, map keys) are deduplicated
   via an open-addressing hash table keyed on (hash, content). The table holds
   weak pointers to live GC_STRING objects; it is rebuilt from the survivors
   after every sweep (intern_rebuild), so there are no tombstones and no
   dangling entries, and interning never keeps a string alive. Only short
   strings (<= 64 bytes) are interned. */
#define INTERN_MAX_LEN 64

static bool intern_grow(VolaState *S) {
    uint32_t new_cap = S->intern_cap < 64 ? 64 : S->intern_cap * 2;
    VolaStringData **nt = vola_calloc(S, new_cap, sizeof(VolaStringData *));
    if (!nt) return false;
    for (uint32_t i = 0; i < S->intern_cap; i++) {
        VolaStringData *sd = S->intern[i];
        if (!sd) continue;
        uint32_t idx = sd->hash & (new_cap - 1);
        while (nt[idx]) idx = (idx + 1) & (new_cap - 1);
        nt[idx] = sd;
    }
    vola_free(S, S->intern);
    S->intern = nt;
    S->intern_cap = new_cap;
    return true;
}

/* Best effort: on OOM the string simply isn't interned (a future duplicate
   may be allocated — wasteful but never incorrect). */
static void intern_insert(VolaState *S, VolaStringData *sd) {
    if (sd->len > INTERN_MAX_LEN) return;
    if ((S->intern_count + 1) * 4 >= S->intern_cap * 3)
        if (!intern_grow(S)) return;
    uint32_t mask = S->intern_cap - 1;
    uint32_t idx = sd->hash & mask;
    while (S->intern[idx]) {
        if (S->intern[idx] == sd) return; /* already present */
        idx = (idx + 1) & mask;
    }
    S->intern[idx] = sd;
    S->intern_count++;
}

static VolaStringData *intern_find(VolaState *S, const char *s, size_t len, uint32_t h) {
    if (len > INTERN_MAX_LEN || S->intern_cap == 0) return NULL;
    uint32_t mask = S->intern_cap - 1;
    uint32_t idx = h & mask;
    while (S->intern[idx]) {
        VolaStringData *sd = S->intern[idx];
        if (sd->hash == h && sd->len == len && memcmp(sd->data, s, len) == 0) return sd;
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static void intern_rebuild(VolaState *S) {
    if (S->intern_cap) memset(S->intern, 0, sizeof(VolaStringData *) * S->intern_cap);
    S->intern_count = 0;
    for (VolaGcObj *obj = S->gc_all; obj; obj = obj->gc_next)
        if (obj->gc_kind == GC_STRING) intern_insert(S, (VolaStringData *)obj);
}

VolaVal vola_val_string_new(VolaState *S, const char *s, size_t len) {
    uint32_t h = hash_str(s);
    /* Check for existing interned string */
    VolaStringData *existing = intern_find(S, s, len, h);
    if (existing) return (VolaVal){ .kind = VAL_STRING, .as.str = existing };

    vola_gc_maybe_collect(S);
    VolaStringData *sd = vola_alloc(S, sizeof(VolaStringData));
    if (!sd) return vola_val_null();
    sd->data = vola_alloc(S, len + 1);
    if (!sd->data) { vola_free(S, sd); return vola_val_null(); }
    memcpy(sd->data, s, len);
    sd->data[len] = '\0';
    sd->len = (uint32_t)len;
    sd->hash = h;
    gc_register(S, &sd->gc, GC_STRING);
    intern_insert(S, sd);
    return (VolaVal){ .kind = VAL_STRING, .as.str = sd };
}

VolaVal vola_val_list_new(VolaState *S) {
    vola_gc_maybe_collect(S);
    VolaListData *ld = vola_alloc(S, sizeof(VolaListData));
    if (!ld) return vola_val_null();
    ld->owner = S; ld->items = NULL; ld->count = 0; ld->cap = 0;
    gc_register(S, &ld->gc, GC_LIST);
    return (VolaVal){ .kind = VAL_LIST, .as.list = ld };
}

VolaVal vola_val_map_new(VolaState *S) {
    vola_gc_maybe_collect(S);
    VolaMapData *md = vola_alloc(S, sizeof(VolaMapData));
    if (!md) return vola_val_null();
    md->owner = S; md->capacity = 16; md->count = 0;
    md->entries = vola_calloc(S, md->capacity, sizeof(VolaMapEntry));
    if (!md->entries) { vola_free(S, md); return vola_val_null(); }
    gc_register(S, &md->gc, GC_MAP);
    return (VolaVal){ .kind = VAL_MAP, .as.map = md };
}

VolaVal vola_val_fn_new(VolaState *S, VolaNode *decl, VolaScope *closure) {
    vola_gc_maybe_collect(S);
    VolaFnData *fd = vola_alloc(S, sizeof(VolaFnData));
    if (!fd) return vola_val_null();
    fd->decl = decl; fd->closure = closure;
    gc_register(S, &fd->gc, GC_FN);
    return (VolaVal){ .kind = VAL_FN, .as.fn = fd };
}

VolaVal vola_val_object_new(VolaState *S, VolaObjType *type, void *data) {
    vola_gc_maybe_collect(S);
    VolaObjData *od = vola_alloc(S, sizeof(VolaObjData));
    if (!od) return vola_val_null();
    od->type = type; od->data = data;
    gc_register(S, &od->gc, GC_OBJECT);
    return (VolaVal){ .kind = VAL_OBJECT, .as.obj = od };
}

static size_t buffer_elem_size(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_F64: case VOLA_TYPE_I64: return 8;
    case VOLA_TYPE_F32: case VOLA_TYPE_I32: return 4;
    default: return 0;
    }
}

static const char *buffer_type_name(VolaTypeTag t) {
    switch (t) {
    case VOLA_TYPE_F64: return "f64";
    case VOLA_TYPE_F32: return "f32";
    case VOLA_TYPE_I32: return "i32";
    case VOLA_TYPE_I64: return "i64";
    default: return "?";
    }
}

VolaVal vola_val_buffer_new(VolaState *S, VolaTypeTag elem_type, int count) {
    size_t esz = buffer_elem_size(elem_type);
    if (esz == 0) { vola_error(S, 0, "buffer: element type must be f64, f32, i32 or i64"); return vola_val_null(); }
    if (count < 0) count = 0;
    vola_gc_maybe_collect(S);
    VolaBufferData *bd = vola_alloc(S, sizeof(VolaBufferData));
    if (!bd) return vola_val_null();
    bd->owner = S; bd->elem_type = elem_type; bd->count = count;
    bd->data = count > 0 ? vola_calloc(S, (size_t)count, esz) : NULL;
    if (count > 0 && !bd->data) { vola_free(S, bd); return vola_val_null(); }
    gc_register(S, &bd->gc, GC_BUFFER);
    return (VolaVal){ .kind = VAL_BUFFER, .as.buf = bd };
}

VolaVal vola_buffer_get_idx(VolaVal buf, int index) {
    VolaBufferData *bd = buf.as.buf;
    if (index < 0 || index >= bd->count) return vola_val_null();
    switch (bd->elem_type) {
    case VOLA_TYPE_F64: return vola_val_f64(((double *)bd->data)[index]);
    case VOLA_TYPE_F32: return vola_val_f64((double)((float *)bd->data)[index]);
    case VOLA_TYPE_I32: return vola_val_i64((int64_t)((int32_t *)bd->data)[index]);
    case VOLA_TYPE_I64: return vola_val_i64(((int64_t *)bd->data)[index]);
    default: return vola_val_null();
    }
}

bool vola_buffer_set_idx(VolaVal buf, int index, VolaVal val) {
    VolaBufferData *bd = buf.as.buf;
    if (index < 0 || index >= bd->count) return false;
    double d = vola_val_as_number(val);
    int64_t iv = (val.kind == VAL_I64) ? val.as.ival : (int64_t)d;
    switch (bd->elem_type) {
    case VOLA_TYPE_F64: ((double *)bd->data)[index]  = d; break;
    case VOLA_TYPE_F32: ((float *)bd->data)[index]   = (float)d; break;
    case VOLA_TYPE_I32: ((int32_t *)bd->data)[index] = (int32_t)iv; break;
    case VOLA_TYPE_I64: ((int64_t *)bd->data)[index] = iv; break;
    default: return false;
    }
    return true;
}

bool vola_val_truthy(VolaVal v) {
    switch (v.kind) {
    case VAL_NULL: return false;
    case VAL_BOOL: return v.as.bval;
    case VAL_I64:  return v.as.ival != 0;
    case VAL_F64:  return v.as.fval != 0.0;
    default: return true;
    }
}

double vola_val_as_number(VolaVal v) {
    if (v.kind == VAL_I64) return (double)v.as.ival;
    if (v.kind == VAL_F64) return v.as.fval;
    return 0.0;
}

void vola_val_print(VolaVal v, FILE *out) {
    switch (v.kind) {
    case VAL_NULL:   fprintf(out, "null"); break;
    case VAL_BOOL:   fprintf(out, "%s", v.as.bval ? "true" : "false"); break;
    case VAL_I64:    fprintf(out, "%" PRId64, v.as.ival); break;
    case VAL_F64:    fprintf(out, "%g", v.as.fval); break;
    case VAL_STRING: fprintf(out, "%s", v.as.str->data); break;
    case VAL_LIST:
        fprintf(out, "[");
        for (int i = 0; i < v.as.list->count; i++) {
            if (i) fprintf(out, ", ");
            vola_val_print(v.as.list->items[i], out);
        }
        fprintf(out, "]");
        break;
    case VAL_MAP: {
        fprintf(out, "{");
        int first = 1;
        for (uint32_t i = 0; i < v.as.map->capacity; i++) {
            if (!v.as.map->entries[i].occupied) continue;
            if (!first) fprintf(out, ", ");
            first = 0;
            vola_val_print(v.as.map->entries[i].key, out);
            fprintf(out, ": ");
            vola_val_print(v.as.map->entries[i].value, out);
        }
        fprintf(out, "}");
        break;
    }
    case VAL_FN:    fprintf(out, "<fn>"); break;
    case VAL_CFUNC: fprintf(out, "<cfunc>"); break;
    case VAL_OBJECT:
        fprintf(out, "<%s@%p>", v.as.obj->type->name, v.as.obj->data);
        break;
    case VAL_BUFFER: {
        VolaBufferData *bd = v.as.buf;
        fprintf(out, "%s[", buffer_type_name(bd->elem_type));
        for (int i = 0; i < bd->count; i++) {
            if (i) fprintf(out, ", ");
            vola_val_print(vola_buffer_get_idx(v, i), out);
        }
        fprintf(out, "]");
        break;
    }
    }
}

/* Render a value as a freshly allocated C string. The returned buffer is
 * owned by the caller and must be released with vola_free(S, ...). Uses the
 * state's allocator so host-supplied allocators see these temporaries too. */
char *vola_val_to_string(VolaState *S, VolaVal v, size_t *len_out) {
    char buf[256];
    size_t len;
    switch (v.kind) {
    case VAL_NULL:   len = snprintf(buf, sizeof(buf), "null"); break;
    case VAL_BOOL:   len = snprintf(buf, sizeof(buf), "%s", v.as.bval ? "true" : "false"); break;
    case VAL_I64:    len = snprintf(buf, sizeof(buf), "%" PRId64, v.as.ival); break;
    case VAL_F64:    len = snprintf(buf, sizeof(buf), "%g", v.as.fval); break;
    case VAL_STRING:
        if (len_out) *len_out = v.as.str->len;
        { char *s = vola_alloc(S, v.as.str->len + 1); if (!s) return NULL; memcpy(s, v.as.str->data, v.as.str->len + 1); return s; }
    case VAL_OBJECT:
        if (v.as.obj->type->tostring) {
            VolaVal r = v.as.obj->type->tostring(S, 1, (VolaVal[]){v});
            if (r.kind == VAL_STRING) {
                if (len_out) *len_out = r.as.str->len;
                char *s = vola_alloc(S, r.as.str->len + 1);
                if (!s) return NULL;
                memcpy(s, r.as.str->data, r.as.str->len + 1);
                return s;
            }
        }
        len = snprintf(buf, sizeof(buf), "<%s@%p>", v.as.obj->type->name, v.as.obj->data);
        break;
    case VAL_BUFFER:
        len = snprintf(buf, sizeof(buf), "<%sbuf[%d]>", buffer_type_name(v.as.buf->elem_type), v.as.buf->count);
        break;
    default: len = snprintf(buf, sizeof(buf), "<%s>", v.kind == VAL_FN ? "fn" : "cfunc"); break;
    }
    if (len_out) *len_out = len;
    char *s = vola_alloc(S, len + 1);
    if (!s) return NULL;
    memcpy(s, buf, len + 1);
    return s;
}

/* List operations */
void vola_list_push(VolaVal list, VolaVal item) {
    VolaListData *ld = list.as.list;
    if (ld->count >= ld->cap) {
        ld->cap = ld->cap < 8 ? 8 : ld->cap * 2;
        VolaVal *items = vola_realloc_mem(ld->owner, ld->items, sizeof(VolaVal) * ld->cap);
        if (!items) return;
        ld->items = items;
    }
    ld->items[ld->count++] = item;
}

VolaVal vola_list_get(VolaVal list, int index) {
    if (index < 0 || index >= list.as.list->count) return vola_val_null();
    return list.as.list->items[index];
}

bool vola_list_set(VolaVal list, int index, VolaVal val) {
    if (index < 0 || index >= list.as.list->count) return false;
    list.as.list->items[index] = val;
    return true;
}

int vola_list_len(VolaVal list) { return list.as.list->count; }

/* Map operations (open addressing, linear probing) */
static void map_grow(VolaMapData *md) {
    uint32_t new_cap = md->capacity * 2;
    VolaMapEntry *ne = vola_calloc(md->owner, new_cap, sizeof(VolaMapEntry));
    if (!ne) return;
    for (uint32_t i = 0; i < md->capacity; i++) {
        if (!md->entries[i].occupied) continue;
        uint32_t idx = md->entries[i].hash & (new_cap - 1);
        while (ne[idx].occupied) idx = (idx + 1) & (new_cap - 1);
        ne[idx] = md->entries[i];
    }
    vola_free(md->owner, md->entries);
    md->entries = ne;
    md->capacity = new_cap;
}

void vola_map_set(VolaVal map, VolaState *S, const char *key, VolaVal val) {
    VolaMapData *md = map.as.map;
    if (md->count * 4 >= md->capacity * 3) {
        map_grow(md);
        if (S->has_error) return;
    }
    size_t klen = strlen(key);
    uint32_t h = hash_str(key);
    uint32_t idx = h & (md->capacity - 1);
    while (md->entries[idx].occupied) {
        VolaMapEntry *e = &md->entries[idx];
        if (e->hash == h && e->key.kind == VAL_STRING &&
            e->key.as.str->len == klen && memcmp(e->key.as.str->data, key, klen) == 0) {
            e->value = val;
            return;
        }
        idx = (idx + 1) & (md->capacity - 1);
    }
    md->entries[idx].key = vola_val_string_new(S, key, klen);
    md->entries[idx].value = val;
    md->entries[idx].hash = h;
    md->entries[idx].occupied = true;
    md->count++;
}

static VolaVal vola_map_get_len(VolaVal map, const char *key, size_t klen) {
    VolaMapData *md = map.as.map;
    uint32_t h = hash_bytes32(key, klen);
    uint32_t idx = h & (md->capacity - 1);
    while (md->entries[idx].occupied) {
        VolaMapEntry *e = &md->entries[idx];
        if (e->hash == h && e->key.kind == VAL_STRING &&
            e->key.as.str->len == klen && memcmp(e->key.as.str->data, key, klen) == 0)
            return e->value;
        idx = (idx + 1) & (md->capacity - 1);
    }
    return vola_val_null();
}

VolaVal vola_map_get(VolaVal map, const char *key) {
    if (map.kind != VAL_MAP || !key) return vola_val_null();
    return vola_map_get_len(map, key, strlen(key));
}

int vola_map_len(VolaVal map) {
    return map.kind == VAL_MAP ? (int)map.as.map->count : 0;
}

bool vola_map_next(VolaVal map, uint32_t *cursor, VolaVal *key_out, VolaVal *value_out) {
    if (map.kind != VAL_MAP || !cursor) return false;
    VolaMapData *md = map.as.map;
    while (*cursor < md->capacity) {
        VolaMapEntry *e = &md->entries[(*cursor)++];
        if (!e->occupied) continue;
        if (key_out) *key_out = e->key;
        if (value_out) *value_out = e->value;
        return true;
    }
    return false;
}

/* ================================================================
 * Global variable table (flat array, O(1) access by index)
 * ================================================================ */

static int gval_find(VolaState *S, const char *name) {
    for (int i = 0; i < S->gval_count; i++)
        if (strcmp(S->gnames[i], name) == 0) return i;
    return -1;
}

static int gval_find_len(VolaState *S, const char *name, size_t len) {
    for (int i = 0; i < S->gval_count; i++)
        if (strlen(S->gnames[i]) == len && memcmp(S->gnames[i], name, len) == 0) return i;
    return -1;
}

static int gval_ensure(VolaState *S, const char *name) {
    int idx = gval_find(S, name);
    if (idx >= 0) return idx;
    if (S->gval_count >= S->gval_cap) {
        S->gval_cap = S->gval_cap < 32 ? 32 : S->gval_cap * 2;
        VolaVal *gvals = vola_realloc_mem(S, S->gvals, sizeof(VolaVal) * S->gval_cap);
        char **gnames = vola_realloc_mem(S, S->gnames, sizeof(char*) * S->gval_cap);
        if (!gvals || !gnames) return -1;
        S->gvals = gvals;
        S->gnames = gnames;
    }
    idx = S->gval_count++;
    S->gnames[idx] = vola_strdup_mem(S, name);
    if (!S->gnames[idx]) return -1;
    S->gvals[idx] = vola_val_null();
    return idx;
}

/* ================================================================
 * Scope (hash table — still used for nested scopes in closures)
 * ================================================================ */

VolaScope *vola_scope_new(VolaState *S, VolaScope *parent, uint32_t init_cap) {
    if (init_cap < 8) init_cap = 8;
    vola_gc_maybe_collect(S);
    VolaScope *s = vola_alloc(S, sizeof(VolaScope));
    if (!s) return NULL;
    s->owner = S;
    s->entries = vola_calloc(S, init_cap, sizeof(VolaBinding));
    if (!s->entries) { vola_free(S, s); return NULL; }
    s->capacity = init_cap;
    s->count = 0;
    s->parent = parent;
    gc_register(S, &s->gc, GC_SCOPE);
    return s;
}

static int scope_find(VolaScope *s, const char *name, uint32_t h) {
    uint32_t idx = h & (s->capacity - 1);
    while (s->entries[idx].occupied) {
        if (s->entries[idx].hash == h && strcmp(s->entries[idx].name, name) == 0)
            return (int)idx;
        idx = (idx + 1) & (s->capacity - 1);
    }
    return -1;
}

static void scope_grow(VolaScope *s) {
    uint32_t new_cap = s->capacity * 2;
    VolaBinding *ne = vola_calloc(s->owner, new_cap, sizeof(VolaBinding));
    if (!ne) return;
    for (uint32_t i = 0; i < s->capacity; i++) {
        if (!s->entries[i].occupied) continue;
        uint32_t idx = s->entries[i].hash & (new_cap - 1);
        while (ne[idx].occupied) idx = (idx + 1) & (new_cap - 1);
        ne[idx] = s->entries[i];
    }
    vola_free(s->owner, s->entries);
    s->entries = ne;
    s->capacity = new_cap;
}

void vola_scope_define(VolaScope *s, const char *name, VolaVal val) {
    uint32_t h = hash_str(name);
    int idx = scope_find(s, name, h);
    if (idx >= 0) { s->entries[idx].value = val; return; }
    if (s->count * 4 >= s->capacity * 3) { scope_grow(s); if (s->owner->has_error) return; }
    uint32_t i = h & (s->capacity - 1);
    while (s->entries[i].occupied) i = (i + 1) & (s->capacity - 1);
    s->entries[i].name = vola_strdup_mem(s->owner, name);
    if (!s->entries[i].name) return;
    s->entries[i].hash = h;
    s->entries[i].value = val;
    s->entries[i].occupied = true;
    s->count++;
}

void vola_scope_set(VolaScope *s, const char *name, VolaVal val) {
    uint32_t h = hash_str(name);
    for (VolaScope *cur = s; cur; cur = cur->parent) {
        int idx = scope_find(cur, name, h);
        if (idx >= 0) { cur->entries[idx].value = val; return; }
    }
    vola_scope_define(s, name, val);
}

bool vola_scope_get(VolaScope *s, const char *name, VolaVal *out) {
    uint32_t h = hash_str(name);
    for (VolaScope *cur = s; cur; cur = cur->parent) {
        int idx = scope_find(cur, name, h);
        if (idx >= 0) { *out = cur->entries[idx].value; return true; }
    }
    return false;
}

/* ================================================================
 * AST helpers
 * ================================================================ */

VolaNode *vola_node_new(VolaArena *a, VolaNodeKind kind, uint32_t line, uint32_t col) {
    VolaNode *n = vola_arena_alloc(a, sizeof(VolaNode));
    if (!n) return NULL;
    memset(n, 0, sizeof(VolaNode));
    n->kind = kind; n->line = line; n->col = col;
    return n;
}

/* ================================================================
 * Lexer
 * ================================================================ */

typedef struct {
    const char *source;
    const char *current;
    uint32_t    line, col;
    int         interp_depth;
    bool        in_string;
} Lexer;

static void lex_init(Lexer *l, const char *src) {
    l->source = src; l->current = src; l->line = 1; l->col = 1;
    l->interp_depth = 0; l->in_string = false;
}

static VolaToken mktok(VolaTokenKind kind, const char *s, uint32_t len, uint32_t ln, uint32_t c) {
    return (VolaToken){ kind, s, len, ln, c };
}

static VolaToken errtok(Lexer *l, const char *msg) {
    return mktok(TOK_ERROR, msg, (uint32_t)strlen(msg), l->line, l->col);
}

static char adv(Lexer *l) {
    char c = *l->current++;
    if (c == '\n') { l->line++; l->col = 1; } else { l->col++; }
    return c;
}
static char pk(Lexer *l) { return *l->current; }
static char pk2(Lexer *l) { return *l->current ? l->current[1] : '\0'; }
static bool mtch(Lexer *l, char e) { if (*l->current != e) return false; adv(l); return true; }

static void skip_ws(Lexer *l) {
    for (;;) {
        char c = pk(l);
        if (c == ' ' || c == '\t' || c == '\r') { adv(l); }
        else if (c == '#') { while (pk(l) != '\n' && pk(l)) adv(l); }
        else break;
    }
}

static bool isalpha_(char c) { return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'; }
static bool isdigit_(char c) { return c>='0'&&c<='9'; }
static bool isalnum_(char c) { return isalpha_(c)||isdigit_(c); }

static VolaTokenKind check_kw(const char *s, uint32_t len) {
    static const struct { const char *kw; VolaTokenKind k; } kws[] = {
        {"fn",TOK_FN},{"if",TOK_IF},{"else",TOK_ELSE},{"for",TOK_FOR},
        {"while",TOK_WHILE},{"in",TOK_IN},{"return",TOK_RETURN},
        {"true",TOK_TRUE},{"false",TOK_FALSE},{"null",TOK_NULL},
        {"break",TOK_BREAK},{"continue",TOK_CONTINUE},
    };
    for (size_t i = 0; i < sizeof(kws)/sizeof(kws[0]); i++)
        if (strlen(kws[i].kw) == len && memcmp(s, kws[i].kw, len) == 0) return kws[i].k;
    return TOK_IDENT;
}

static VolaToken scan_num(Lexer *l) {
    const char *s = l->current - 1;
    uint32_t sc = l->col - 1, sl = l->line;
    bool fl = false;
    while (isdigit_(pk(l))) adv(l);
    if (pk(l) == '.' && pk2(l) != '.') { fl = true; adv(l); while (isdigit_(pk(l))) adv(l); }
    if (pk(l) == 'e' || pk(l) == 'E') { fl = true; adv(l); if (pk(l)=='+' || pk(l)=='-') adv(l); while (isdigit_(pk(l))) adv(l); }
    return mktok(fl ? TOK_FLOAT : TOK_INT, s, (uint32_t)(l->current - s), sl, sc);
}

static VolaToken scan_ident(Lexer *l) {
    const char *s = l->current - 1;
    uint32_t sc = l->col - 1, sl = l->line;
    while (isalnum_(pk(l))) adv(l);
    uint32_t len = (uint32_t)(l->current - s);
    return mktok(check_kw(s, len), s, len, sl, sc);
}

static VolaToken scan_str(Lexer *l) {
    uint32_t sl = l->line, sc = l->col - 1;
    const char *s = l->current;
    while (pk(l) != '"' && pk(l)) {
        if (pk(l) == '$' && pk2(l) == '{') {
            uint32_t len = (uint32_t)(l->current - s);
            l->in_string = true;
            /* Emit the leading text first; '${' is consumed on the next call
             * (via scan_str_cont) so TOK_INTERP_START is not skipped. */
            if (len > 0) return mktok(TOK_STRING_PART, s, len, sl, sc);
            adv(l); adv(l); l->interp_depth++;
            return mktok(TOK_INTERP_START, l->current - 2, 2, sl, sc);
        }
        if (pk(l) == '\\') adv(l);
        adv(l);
    }
    if (!pk(l)) return errtok(l, "unterminated string");
    uint32_t len = (uint32_t)(l->current - s);
    adv(l);
    l->in_string = false;
    return mktok(TOK_STRING, s, len, sl, sc);
}

static VolaToken lex_next(Lexer *l);

static VolaToken scan_str_cont(Lexer *l) {
    uint32_t sl = l->line, sc = l->col;
    const char *s = l->current;
    while (pk(l) != '"' && pk(l)) {
        if (pk(l) == '$' && pk2(l) == '{') {
            uint32_t len = (uint32_t)(l->current - s);
            /* Emit the leading text first; '${' is consumed on the next call
             * (re-entering scan_str_cont) so TOK_INTERP_START is not skipped. */
            if (len > 0) return mktok(TOK_STRING_PART, s, len, sl, sc);
            adv(l); adv(l); l->interp_depth++;
            return mktok(TOK_INTERP_START, l->current - 2, 2, sl, sc);
        }
        if (pk(l) == '\\') adv(l);
        adv(l);
    }
    if (!pk(l)) return errtok(l, "unterminated string");
    uint32_t len = (uint32_t)(l->current - s);
    adv(l);
    l->in_string = false;
    if (len > 0) return mktok(TOK_STRING_PART, s, len, sl, sc);
    return lex_next(l);
}

static VolaToken lex_next(Lexer *l) {
    if (l->in_string && l->interp_depth == 0) return scan_str_cont(l);
    skip_ws(l);
    if (!*l->current) return mktok(TOK_EOF, l->current, 0, l->line, l->col);
    uint32_t ln = l->line, c = l->col;
    char ch = adv(l);
    if (ch == '\n') return mktok(TOK_NEWLINE, l->current-1, 1, ln, c);
    if (isdigit_(ch)) return scan_num(l);
    if (isalpha_(ch)) return scan_ident(l);
    if (ch == '"') return scan_str(l);
    if (ch == '@') {
        if (strncmp(l->current, "jit", 3) == 0 && !isalnum_(l->current[3])) {
            const char *s = l->current - 1; l->current += 3; l->col += 3;
            return mktok(TOK_AT_JIT, s, 4, ln, c);
        }
        return errtok(l, "unknown annotation");
    }
    switch (ch) {
    case '+': if (mtch(l,'=')) return mktok(TOK_PLUS_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_PLUS, l->current-1, 1, ln, c);
    case '*': if (mtch(l,'=')) return mktok(TOK_STAR_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_STAR, l->current-1, 1, ln, c);
    case '%': if (mtch(l,'=')) return mktok(TOK_PERCENT_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_PERCENT, l->current-1, 1, ln, c);
    case '(': return mktok(TOK_LPAREN, l->current-1, 1, ln, c);
    case ')': return mktok(TOK_RPAREN, l->current-1, 1, ln, c);
    case '[': return mktok(TOK_LBRACKET, l->current-1, 1, ln, c);
    case ']': return mktok(TOK_RBRACKET, l->current-1, 1, ln, c);
    case '{': return mktok(TOK_LBRACE, l->current-1, 1, ln, c);
    case '}':
        if (l->interp_depth > 0) { l->interp_depth--; return mktok(TOK_INTERP_END, l->current-1, 1, ln, c); }
        return mktok(TOK_RBRACE, l->current-1, 1, ln, c);
    case ':': return mktok(TOK_COLON, l->current-1, 1, ln, c);
    case ';': return mktok(TOK_NEWLINE, l->current-1, 1, ln, c); /* statement separator, treated like a newline */
    case ',': return mktok(TOK_COMMA, l->current-1, 1, ln, c);
    case '-': if (mtch(l,'>')) return mktok(TOK_ARROW, l->current-2, 2, ln, c);
              if (mtch(l,'=')) return mktok(TOK_MINUS_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_MINUS, l->current-1, 1, ln, c);
    case '/': if (mtch(l,'/')) {
                  if (mtch(l,'=')) return mktok(TOK_SLASHSLASH_EQ, l->current-3, 3, ln, c);
                  return mktok(TOK_SLASHSLASH, l->current-2, 2, ln, c);
              }
              if (mtch(l,'=')) return mktok(TOK_SLASH_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_SLASH, l->current-1, 1, ln, c);
    case '.': if (mtch(l,'.')) return mktok(TOK_DOTDOT, l->current-2, 2, ln, c);
              return mktok(TOK_DOT, l->current-1, 1, ln, c);
    case '=': if (mtch(l,'=')) return mktok(TOK_EQ, l->current-2, 2, ln, c);
              return mktok(TOK_ASSIGN, l->current-1, 1, ln, c);
    case '!': if (mtch(l,'=')) return mktok(TOK_NEQ, l->current-2, 2, ln, c);
              return mktok(TOK_BANG, l->current-1, 1, ln, c);
    case '<': if (mtch(l,'=')) return mktok(TOK_LE, l->current-2, 2, ln, c);
              return mktok(TOK_LT, l->current-1, 1, ln, c);
    case '>': if (mtch(l,'=')) return mktok(TOK_GE, l->current-2, 2, ln, c);
              return mktok(TOK_GT, l->current-1, 1, ln, c);
    case '&': if (mtch(l,'&')) return mktok(TOK_AND, l->current-2, 2, ln, c);
              return errtok(l, "unexpected '&', did you mean '&&'?");
    case '|': if (mtch(l,'|')) return mktok(TOK_OR, l->current-2, 2, ln, c);
              return errtok(l, "unexpected '|', did you mean '||'?");
    case '~': return mktok(TOK_TILDE, l->current-1, 1, ln, c);
    }
    return errtok(l, "unexpected character");
}

/* ================================================================
 * Parser (recursive descent, no backtracking)
 * ================================================================ */

typedef struct {
    VolaState *S;
    VolaArena *arena;
    Lexer     lex;
    VolaToken  cur, prev;
    bool      had_error;
} Parser;

static void P_adv(Parser *p) {
    p->prev = p->cur;
    for (;;) {
        p->cur = lex_next(&p->lex);
        if (p->cur.kind != TOK_ERROR) break;
        if (!p->had_error) { p->had_error = true; vola_error(p->S, p->cur.line, "%.*s", p->cur.length, p->cur.start); }
    }
}
static bool P_check(Parser *p, VolaTokenKind k) { return p->cur.kind == k; }
static bool P_match(Parser *p, VolaTokenKind k) { if (!P_check(p,k)) return false; P_adv(p); return true; }
static void P_consume(Parser *p, VolaTokenKind k, const char *msg) {
    if (P_check(p,k)) { P_adv(p); return; }
    if (!p->had_error) { p->had_error = true; vola_error(p->S, p->cur.line, "%s (got '%.*s')", msg, p->cur.length, p->cur.start); }
}
static void P_skip_nl(Parser *p) { while (P_check(p, TOK_NEWLINE)) P_adv(p); }
static char *P_tokstr(Parser *p, VolaToken t) { return vola_arena_strdup(p->arena, t.start, t.length); }
static VolaNode *P_node(Parser *p, VolaNodeKind k) { return vola_node_new(p->arena, k, p->prev.line, p->prev.col); }

/* Escape processing for string tokens */
static char *process_escapes(VolaArena *a, const char *raw, uint32_t len) {
    char *buf = vola_arena_alloc(a, len + 1);
    uint32_t j = 0;
    for (uint32_t i = 0; i < len; i++) {
        if (raw[i] == '\\' && i + 1 < len) {
            i++;
            switch (raw[i]) {
            case 'n':  buf[j++] = '\n'; break;
            case 't':  buf[j++] = '\t'; break;
            case 'r':  buf[j++] = '\r'; break;
            case '\\': buf[j++] = '\\'; break;
            case '"':  buf[j++] = '"'; break;
            case '0':  buf[j++] = '\0'; break;
            default:   buf[j++] = '\\'; buf[j++] = raw[i]; break;
            }
        } else {
            buf[j++] = raw[i];
        }
    }
    buf[j] = '\0';
    return buf;
}

/* Array growth helper */
#define GROW_ARRAY(p, arr, count, cap, type) do { \
    if ((count) >= (cap)) { \
        int _nc = (cap) * 2; \
        type *_na = vola_arena_alloc((p)->arena, sizeof(type) * _nc); \
        memcpy(_na, (arr), sizeof(type) * (count)); \
        (arr) = _na; (cap) = _nc; \
    } \
} while(0)

static VolaNode *parse_expr(Parser *p);
static VolaNode *parse_stmt(Parser *p);

/*
 * Parse call arguments: positional args then optional named args.
 * Named args use `name = expr` syntax and get packed into a trailing NODE_MAP.
 * Example: f(1, 2, width = 512, height = 512)
 *   → args = [1, 2, {width: 512, height: 512}]  (argc = 3)
 */
static void parse_call_args(Parser *p, VolaNode ***out_args, int *out_argc) {
    int cap = 4, argc = 0;
    VolaNode **args = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
    P_skip_nl(p);

    while (!P_check(p, TOK_RPAREN) && !P_check(p, TOK_EOF)) {
        /* Check for named arg: IDENT = expr */
        if (P_check(p, TOK_IDENT)) {
            /* Peek ahead: is next token '=' (but not '==')? */
            VolaToken saved_cur = p->cur;
            Lexer saved_lex = p->lex;
            P_adv(p);
            if (P_check(p, TOK_ASSIGN)) {
                /* Named argument found — collect all remaining as a map */
                VolaToken first_key = saved_cur;
                P_adv(p); /* consume '=' */
                int kcap = 4, kcount = 0;
                char **keys = vola_arena_alloc(p->arena, sizeof(char*) * kcap);
                VolaNode **vals = vola_arena_alloc(p->arena, sizeof(VolaNode*) * kcap);

                keys[kcount] = P_tokstr(p, first_key);
                P_skip_nl(p);
                vals[kcount] = parse_expr(p);
                kcount++;

                while (P_match(p, TOK_COMMA)) {
                    P_skip_nl(p);
                    if (P_check(p, TOK_RPAREN)) break;
                    GROW_ARRAY(p, keys, kcount, kcap, char*);
                    GROW_ARRAY(p, vals, kcount, kcap, VolaNode*);
                    P_consume(p, TOK_IDENT, "expected parameter name");
                    keys[kcount] = P_tokstr(p, p->prev);
                    P_consume(p, TOK_ASSIGN, "expected '=' in named argument");
                    P_skip_nl(p);
                    vals[kcount] = parse_expr(p);
                    kcount++;
                }

                VolaNode *map = P_node(p, NODE_MAP);
                map->as.map.keys = keys; map->as.map.vals = vals; map->as.map.count = kcount;
                GROW_ARRAY(p, args, argc, cap, VolaNode*);
                args[argc++] = map;
                break; /* named args must be last */
            }
            /* Not a named arg — restore and parse as normal expression */
            p->cur = saved_cur;
            p->lex = saved_lex;
        }

        GROW_ARRAY(p, args, argc, cap, VolaNode*);
        args[argc++] = parse_expr(p);
        if (!P_match(p, TOK_COMMA)) break;
        P_skip_nl(p);
    }

    *out_args = args;
    *out_argc = argc;
}

/* parse_postfix_from: apply postfix operations (call, index, field) to an existing expr */
static VolaNode *parse_postfix_from(Parser *p, VolaNode *expr) {
    for (;;) {
        if (P_match(p, TOK_LPAREN)) {
            VolaNode **args; int argc;
            parse_call_args(p, &args, &argc);
            P_skip_nl(p);
            P_consume(p, TOK_RPAREN, "expected ')'");
            VolaNode *call = P_node(p, NODE_CALL);
            call->as.call.callee = expr; call->as.call.args = args; call->as.call.argc = argc;
            expr = call;
        } else if (P_match(p, TOK_LBRACKET)) {
            P_skip_nl(p);
            VolaNode *idx = parse_expr(p);
            P_skip_nl(p);
            P_consume(p, TOK_RBRACKET, "expected ']'");
            VolaNode *n = P_node(p, NODE_INDEX);
            n->as.index_access.object = expr; n->as.index_access.index = idx;
            expr = n;
        } else if (P_match(p, TOK_DOT)) {
            P_consume(p, TOK_IDENT, "expected field name");
            char *fname = P_tokstr(p, p->prev);
            if (P_check(p, TOK_LPAREN)) {
                /* obj.method(args) → NODE_METHOD_CALL */
                P_adv(p);
                VolaNode **args; int argc;
                parse_call_args(p, &args, &argc);
                P_skip_nl(p);
                P_consume(p, TOK_RPAREN, "expected ')'");
                VolaNode *mc = P_node(p, NODE_METHOD_CALL);
                mc->as.method_call.object = expr;
                mc->as.method_call.method = fname;
                mc->as.method_call.args = args;
                mc->as.method_call.argc = argc;
                expr = mc;
            } else {
                VolaNode *n = P_node(p, NODE_FIELD);
                n->as.field.object = expr; n->as.field.name = fname;
                expr = n;
            }
        } else break;
    }
    return expr;
}

static VolaNode *parse_primary(Parser *p) {
    if (P_match(p, TOK_INT)) {
        VolaNode *n = P_node(p, NODE_INT_LIT);
        char buf[64]; snprintf(buf, sizeof(buf), "%.*s", p->prev.length, p->prev.start);
        n->as.ival = strtoll(buf, NULL, 10); return n;
    }
    if (P_match(p, TOK_FLOAT)) {
        VolaNode *n = P_node(p, NODE_FLOAT_LIT);
        char buf[64]; snprintf(buf, sizeof(buf), "%.*s", p->prev.length, p->prev.start);
        n->as.fval = strtod(buf, NULL); return n;
    }
    if (P_match(p, TOK_STRING)) {
        VolaNode *n = P_node(p, NODE_STRING_LIT);
        n->as.sval = process_escapes(p->arena, p->prev.start, p->prev.length);
        return n;
    }
    if (P_check(p, TOK_STRING_PART) || P_check(p, TOK_INTERP_START)) {
        VolaNode *n = P_node(p, NODE_STR_INTERP);
        int cap = 4, count = 0;
        VolaNode **parts = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
        while (P_check(p, TOK_STRING_PART) || P_check(p, TOK_INTERP_START)) {
            GROW_ARRAY(p, parts, count, cap, VolaNode*);
            if (P_match(p, TOK_STRING_PART)) {
                VolaNode *sn = P_node(p, NODE_STRING_LIT);
                sn->as.sval = process_escapes(p->arena, p->prev.start, p->prev.length);
                parts[count++] = sn;
            } else if (P_match(p, TOK_INTERP_START)) {
                parts[count++] = parse_expr(p);
                P_consume(p, TOK_INTERP_END, "expected '}' after interpolation");
            }
        }
        n->as.str_interp.parts = parts; n->as.str_interp.count = count;
        return n;
    }
    if (P_match(p, TOK_TRUE))  { VolaNode *n = P_node(p, NODE_BOOL_LIT); n->as.bval = true; return n; }
    if (P_match(p, TOK_FALSE)) { VolaNode *n = P_node(p, NODE_BOOL_LIT); n->as.bval = false; return n; }
    if (P_match(p, TOK_NULL))  { return P_node(p, NODE_NULL_LIT); }
    if (P_match(p, TOK_IDENT)) { VolaNode *n = P_node(p, NODE_IDENT); n->as.sval = P_tokstr(p, p->prev); return n; }
    if (P_match(p, TOK_LPAREN)) { P_skip_nl(p); VolaNode *e = parse_expr(p); P_skip_nl(p); P_consume(p, TOK_RPAREN, "expected ')'"); return e; }
    /* List literal */
    if (P_match(p, TOK_LBRACKET)) {
        VolaNode *n = P_node(p, NODE_LIST);
        int cap = 4, count = 0;
        VolaNode **el = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
        P_skip_nl(p);
        if (!P_check(p, TOK_RBRACKET)) {
            el[count++] = parse_expr(p);
            while (P_match(p, TOK_COMMA)) { P_skip_nl(p); if (P_check(p, TOK_RBRACKET)) break; GROW_ARRAY(p, el, count, cap, VolaNode*); el[count++] = parse_expr(p); }
        }
        P_skip_nl(p); P_consume(p, TOK_RBRACKET, "expected ']'");
        n->as.list.elems = el; n->as.list.count = count; return n;
    }
    /* Map or block: { ... } */
    if (P_match(p, TOK_LBRACE)) {
        P_skip_nl(p);
        if (P_check(p, TOK_RBRACE)) {
            P_adv(p);
            VolaNode *n = P_node(p, NODE_MAP);
            n->as.map.keys = NULL; n->as.map.vals = NULL; n->as.map.count = 0; return n;
        }
        /* No backtracking: consume ident, check for colon */
        if (P_check(p, TOK_IDENT)) {
            P_adv(p);
            VolaToken ident_tok = p->prev;
            if (P_match(p, TOK_COLON)) {
                /* It's a map */
                VolaNode *n = P_node(p, NODE_MAP);
                int cap = 4, count = 0;
                char **keys = vola_arena_alloc(p->arena, sizeof(char*) * cap);
                VolaNode **vals = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
                keys[count] = P_tokstr(p, ident_tok);
                P_skip_nl(p); vals[count] = parse_expr(p); count++;
                while (P_match(p, TOK_COMMA)) {
                    P_skip_nl(p); if (P_check(p, TOK_RBRACE)) break;
                    if (count >= cap) {
                        int nc = cap * 2;
                        char **nk = vola_arena_alloc(p->arena, sizeof(char*) * nc);
                        VolaNode **nv = vola_arena_alloc(p->arena, sizeof(VolaNode*) * nc);
                        memcpy(nk, keys, sizeof(char*) * count);
                        memcpy(nv, vals, sizeof(VolaNode*) * count);
                        keys = nk; vals = nv; cap = nc;
                    }
                    P_consume(p, TOK_IDENT, "expected key");
                    keys[count] = P_tokstr(p, p->prev);
                    P_consume(p, TOK_COLON, "expected ':'");
                    P_skip_nl(p); vals[count] = parse_expr(p); count++;
                }
                P_skip_nl(p); P_consume(p, TOK_RBRACE, "expected '}'");
                n->as.map.keys = keys; n->as.map.vals = vals; n->as.map.count = count;
                return n;
            }
            /* Not a map — block. Build ident node, finish as first statement */
            VolaNode *first_ident = P_node(p, NODE_IDENT);
            first_ident->as.sval = P_tokstr(p, ident_tok);
            /* Apply postfix and check for assignment */
            VolaNode *first_expr = parse_postfix_from(p, first_ident);
            VolaNode *first_stmt;
            if (first_expr->kind == NODE_IDENT &&
                (P_check(p, TOK_ASSIGN) || P_check(p, TOK_PLUS_EQ) || P_check(p, TOK_MINUS_EQ) ||
                 P_check(p, TOK_STAR_EQ) || P_check(p, TOK_SLASH_EQ) || P_check(p, TOK_SLASHSLASH_EQ) ||
                 P_check(p, TOK_PERCENT_EQ))) {
                VolaTokenKind cop = 0;
                if (P_check(p, TOK_PLUS_EQ)) cop = TOK_PLUS;
                else if (P_check(p, TOK_MINUS_EQ)) cop = TOK_MINUS;
                else if (P_check(p, TOK_STAR_EQ)) cop = TOK_STAR;
                else if (P_check(p, TOK_SLASH_EQ)) cop = TOK_SLASH;
                else if (P_check(p, TOK_SLASHSLASH_EQ)) cop = TOK_SLASHSLASH;
                else if (P_check(p, TOK_PERCENT_EQ)) cop = TOK_PERCENT;
                P_adv(p);
                VolaNode *rhs = parse_expr(p);
                if (cop) {
                    VolaNode *lr = P_node(p, NODE_IDENT); lr->as.sval = first_expr->as.sval;
                    VolaNode *bo = P_node(p, NODE_BINARY); bo->as.binary.op = cop; bo->as.binary.left = lr; bo->as.binary.right = rhs;
                    rhs = bo;
                }
                first_stmt = P_node(p, NODE_ASSIGN);
                first_stmt->as.assign.name = first_expr->as.sval;
                first_stmt->as.assign.value = rhs;
            } else if (first_expr->kind == NODE_INDEX && P_check(p, TOK_ASSIGN)) {
                P_adv(p);
                VolaNode *rhs = parse_expr(p);
                first_stmt = P_node(p, NODE_INDEX_ASSIGN);
                first_stmt->as.index_assign.object = first_expr->as.index_access.object;
                first_stmt->as.index_assign.index  = first_expr->as.index_access.index;
                first_stmt->as.index_assign.value   = rhs;
            } else {
                first_stmt = first_expr;
            }
            /* Parse rest of block */
            int cap = 8, count = 0;
            VolaNode **stmts = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
            stmts[count++] = first_stmt;
            P_skip_nl(p);
            while (!P_check(p, TOK_RBRACE) && !P_check(p, TOK_EOF)) {
                GROW_ARRAY(p, stmts, count, cap, VolaNode*);
                stmts[count++] = parse_stmt(p);
                P_skip_nl(p);
            }
            P_consume(p, TOK_RBRACE, "expected '}'");
            VolaNode *bl = P_node(p, NODE_BLOCK);
            bl->as.block.stmts = stmts; bl->as.block.count = count;
            return bl;
        }
        /* Block starting with non-ident (e.g. if, for, expression) */
        { /* parse_block inline */
            int cap = 8, count = 0;
            VolaNode **stmts = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
            while (!P_check(p, TOK_RBRACE) && !P_check(p, TOK_EOF)) {
                GROW_ARRAY(p, stmts, count, cap, VolaNode*);
                stmts[count++] = parse_stmt(p);
                P_skip_nl(p);
            }
            P_consume(p, TOK_RBRACE, "expected '}'");
            VolaNode *bl = P_node(p, NODE_BLOCK);
            bl->as.block.stmts = stmts; bl->as.block.count = count;
            return bl;
        }
    }
    if (P_check(p, TOK_IF)) return parse_stmt(p);
    if (P_check(p, TOK_FN)) return parse_stmt(p);
    if (!p->had_error) { p->had_error = true; vola_error(p->S, p->cur.line, "expected expression (got '%.*s')", p->cur.length, p->cur.start); }
    P_adv(p);
    return P_node(p, NODE_NULL_LIT);
}

static VolaNode *parse_postfix(Parser *p) { return parse_postfix_from(p, parse_primary(p)); }

static VolaNode *parse_unary(Parser *p) {
    if (P_match(p, TOK_MINUS) || P_match(p, TOK_BANG) || P_match(p, TOK_TILDE)) {
        VolaTokenKind op = p->prev.kind;
        VolaNode *n = P_node(p, NODE_UNARY);
        n->as.unary.op = op; n->as.unary.operand = parse_unary(p); return n;
    }
    return parse_postfix(p);
}

#define PARSE_BINOP(name, next, ...) \
static VolaNode *name(Parser *p) { \
    VolaNode *left = next(p); \
    while (P_match(p, __VA_ARGS__)) { \
        VolaTokenKind op = p->prev.kind; \
        VolaNode *n = P_node(p, NODE_BINARY); \
        n->as.binary.op = op; n->as.binary.left = left; n->as.binary.right = next(p); \
        left = n; \
    } \
    return left; \
}

/* Need manual versions since variadic macro match won't work with P_match */
static VolaNode *parse_mul(Parser *p) {
    VolaNode *l = parse_unary(p);
    while (P_match(p,TOK_STAR)||P_match(p,TOK_SLASH)||P_match(p,TOK_SLASHSLASH)||P_match(p,TOK_PERCENT)) {
        VolaTokenKind op = p->prev.kind;
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=op; n->as.binary.left=l; n->as.binary.right=parse_unary(p); l=n;
    } return l;
}
static VolaNode *parse_add(Parser *p) {
    VolaNode *l = parse_mul(p);
    while (P_match(p,TOK_PLUS)||P_match(p,TOK_MINUS)) {
        VolaTokenKind op = p->prev.kind;
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=op; n->as.binary.left=l; n->as.binary.right=parse_mul(p); l=n;
    } return l;
}
static VolaNode *parse_cmp(Parser *p) {
    VolaNode *l = parse_add(p);
    while (P_match(p,TOK_LT)||P_match(p,TOK_GT)||P_match(p,TOK_LE)||P_match(p,TOK_GE)) {
        VolaTokenKind op = p->prev.kind;
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=op; n->as.binary.left=l; n->as.binary.right=parse_add(p); l=n;
    } return l;
}
static VolaNode *parse_eq(Parser *p) {
    VolaNode *l = parse_cmp(p);
    while (P_match(p,TOK_EQ)||P_match(p,TOK_NEQ)) {
        VolaTokenKind op = p->prev.kind;
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=op; n->as.binary.left=l; n->as.binary.right=parse_cmp(p); l=n;
    } return l;
}
static VolaNode *parse_land(Parser *p) {
    VolaNode *l = parse_eq(p);
    while (P_match(p,TOK_AND)) {
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=TOK_AND; n->as.binary.left=l; n->as.binary.right=parse_eq(p); l=n;
    } return l;
}
static VolaNode *parse_lor(Parser *p) {
    VolaNode *l = parse_land(p);
    while (P_match(p,TOK_OR)) {
        VolaNode *n = P_node(p, NODE_BINARY); n->as.binary.op=TOK_OR; n->as.binary.left=l; n->as.binary.right=parse_land(p); l=n;
    } return l;
}

static VolaNode *parse_expr(Parser *p) { return parse_lor(p); }

static VolaNode *parse_block(Parser *p) {
    /* '{' already consumed */
    P_skip_nl(p);
    int cap = 8, count = 0;
    VolaNode **stmts = vola_arena_alloc(p->arena, sizeof(VolaNode*) * cap);
    while (!P_check(p, TOK_RBRACE) && !P_check(p, TOK_EOF)) {
        GROW_ARRAY(p, stmts, count, cap, VolaNode*);
        stmts[count++] = parse_stmt(p);
        P_skip_nl(p);
    }
    P_consume(p, TOK_RBRACE, "expected '}'");
    VolaNode *n = P_node(p, NODE_BLOCK);
    n->as.block.stmts = stmts; n->as.block.count = count;
    return n;
}

static VolaNode *parse_braced(Parser *p) { P_consume(p, TOK_LBRACE, "expected '{'"); return parse_block(p); }

static VolaTypeTag parse_type(Parser *p) {
    if (P_match(p, TOK_LBRACKET)) {
        P_consume(p, TOK_IDENT, "expected element type");
        char *n = P_tokstr(p, p->prev);
        P_consume(p, TOK_RBRACKET, "expected ']'");
        if (!strcmp(n,"f64")) return VOLA_TYPE_PTR_F64;
        if (!strcmp(n,"f32")) return VOLA_TYPE_PTR_F32;
        if (!strcmp(n,"i32")) return VOLA_TYPE_PTR_I32;
        if (!strcmp(n,"i64")) return VOLA_TYPE_PTR_I64;
        vola_error(p->S, p->prev.line, "unknown array element type '%s'", n);
        return VOLA_TYPE_VOID;
    }
    P_consume(p, TOK_IDENT, "expected type name");
    char *n = P_tokstr(p, p->prev);
    if (!strcmp(n,"f64")) return VOLA_TYPE_F64;
    if (!strcmp(n,"f32")) return VOLA_TYPE_F32;
    if (!strcmp(n,"i32")) return VOLA_TYPE_I32;
    if (!strcmp(n,"i64")) return VOLA_TYPE_I64;
    if (!strcmp(n,"bool")) return VOLA_TYPE_BOOL;
    if (!strcmp(n,"ptr")) return VOLA_TYPE_PTR;
    vola_error(p->S, p->prev.line, "unknown type '%s'", n);
    return VOLA_TYPE_VOID;
}

static VolaNode *parse_fn_decl(Parser *p, bool is_jit) {
    P_consume(p, TOK_FN, "expected 'fn'");
    const char *fn_src_start = p->prev.start; /* for @jit source capture */
    P_skip_nl(p);
    char *name = NULL;
    if (P_check(p, TOK_IDENT)) { P_adv(p); name = P_tokstr(p, p->prev); }
    P_consume(p, TOK_LPAREN, "expected '('"); P_skip_nl(p);
    int cap = 4, count = 0;
    char **params = vola_arena_alloc(p->arena, sizeof(char*) * cap);
    VolaTypedParam *tp = is_jit ? vola_arena_alloc(p->arena, sizeof(VolaTypedParam) * cap) : NULL;
    if (!P_check(p, TOK_RPAREN)) {
        for (;;) {
            P_consume(p, TOK_IDENT, "expected parameter name");
            GROW_ARRAY(p, params, count, cap, char*);
            if (is_jit) { /* also grow tp */ if (count >= cap/2) { int nc = cap*2; VolaTypedParam *nt = vola_arena_alloc(p->arena, sizeof(VolaTypedParam)*nc); memcpy(nt,tp,sizeof(VolaTypedParam)*count); tp=nt; }}
            params[count] = P_tokstr(p, p->prev);
            if (is_jit) { tp[count].name = params[count]; P_consume(p, TOK_COLON, "expected ':' after param in @jit"); tp[count].type = parse_type(p); }
            count++;
            if (!P_match(p, TOK_COMMA)) break;
            P_skip_nl(p);
        }
    }
    P_consume(p, TOK_RPAREN, "expected ')'");
    VolaTypeTag ret = VOLA_TYPE_VOID;
    if (is_jit && P_match(p, TOK_ARROW)) ret = parse_type(p);
    P_skip_nl(p);
    VolaNode *body = parse_braced(p);
    /* Capture source range for @jit (from 'fn' to closing '}') */
    const char *fn_src_end = p->prev.start + p->prev.length;
    VolaNode *n = P_node(p, NODE_FN_DECL);
    n->as.fn_decl.name = name; n->as.fn_decl.params = params;
    n->as.fn_decl.param_count = count; n->as.fn_decl.body = body;
    n->as.fn_decl.is_jit = is_jit; n->as.fn_decl.typed_params = tp;
    n->as.fn_decl.return_type = ret;
    n->as.fn_decl.source_start = fn_src_start;
    n->as.fn_decl.source_len = (uint32_t)(fn_src_end - fn_src_start);
    return n;
}

static VolaNode *parse_if(Parser *p) {
    P_consume(p, TOK_IF, "expected 'if'");
    VolaNode *cond = parse_expr(p); P_skip_nl(p);
    VolaNode *then_b = parse_braced(p);
    VolaNode *else_b = NULL;
    P_skip_nl(p);
    if (P_match(p, TOK_ELSE)) {
        P_skip_nl(p);
        if (P_check(p, TOK_IF)) else_b = parse_if(p);
        else else_b = parse_braced(p);
    }
    VolaNode *n = P_node(p, NODE_IF);
    n->as.if_stmt.cond = cond; n->as.if_stmt.then_b = then_b; n->as.if_stmt.else_b = else_b;
    return n;
}

static VolaNode *parse_for(Parser *p) {
    P_consume(p, TOK_FOR, "expected 'for'");
    P_consume(p, TOK_IDENT, "expected loop variable");
    char *var = P_tokstr(p, p->prev);
    char *var2 = NULL;
    if (P_match(p, TOK_COMMA)) {
        /* for k, v in ... */
        P_consume(p, TOK_IDENT, "expected second loop variable");
        var2 = P_tokstr(p, p->prev);
    }
    P_consume(p, TOK_IN, "expected 'in'");
    VolaNode *start = parse_expr(p);
    if (!var2 && P_match(p, TOK_DOTDOT)) {
        VolaNode *end = parse_expr(p); P_skip_nl(p);
        VolaNode *body = parse_braced(p);
        VolaNode *n = P_node(p, NODE_FOR_RANGE);
        n->as.for_range.var = var; n->as.for_range.start = start;
        n->as.for_range.end = end; n->as.for_range.body = body; return n;
    }
    P_skip_nl(p);
    VolaNode *body = parse_braced(p);
    VolaNode *n = P_node(p, NODE_FOR_ITER);
    n->as.for_iter.var = var; n->as.for_iter.var2 = var2;
    n->as.for_iter.iter = start; n->as.for_iter.body = body; return n;
}

static VolaNode *parse_while(Parser *p) {
    P_consume(p, TOK_WHILE, "expected 'while'");
    VolaNode *cond = parse_expr(p); P_skip_nl(p);
    VolaNode *body = parse_braced(p);
    VolaNode *n = P_node(p, NODE_WHILE);
    n->as.while_stmt.cond = cond; n->as.while_stmt.body = body; return n;
}

static VolaNode *parse_stmt(Parser *p) {
    P_skip_nl(p);
    if (p->had_error) return P_node(p, NODE_NULL_LIT);

    if (P_match(p, TOK_AT_JIT)) { P_skip_nl(p); return parse_fn_decl(p, true); }
    if (P_check(p, TOK_FN)) return parse_fn_decl(p, false);
    if (P_check(p, TOK_IF)) return parse_if(p);
    if (P_check(p, TOK_FOR)) return parse_for(p);
    if (P_check(p, TOK_WHILE)) return parse_while(p);
    if (P_match(p, TOK_RETURN)) {
        VolaNode *n = P_node(p, NODE_RETURN); n->as.ret.expr = NULL;
        if (!P_check(p,TOK_NEWLINE) && !P_check(p,TOK_RBRACE) && !P_check(p,TOK_EOF))
            n->as.ret.expr = parse_expr(p);
        return n;
    }
    if (P_match(p, TOK_BREAK)) return P_node(p, NODE_BREAK);
    if (P_match(p, TOK_CONTINUE)) return P_node(p, NODE_CONTINUE);

    /* Expression, then check for assignment or compound assignment */
    VolaNode *expr = parse_expr(p);
    if (expr->kind == NODE_IDENT) {
        VolaTokenKind compound_op = 0;
        if (P_check(p, TOK_PLUS_EQ))    { compound_op = TOK_PLUS; P_adv(p); }
        else if (P_check(p, TOK_MINUS_EQ))   { compound_op = TOK_MINUS; P_adv(p); }
        else if (P_check(p, TOK_STAR_EQ))    { compound_op = TOK_STAR; P_adv(p); }
        else if (P_check(p, TOK_SLASH_EQ))   { compound_op = TOK_SLASH; P_adv(p); }
        else if (P_check(p, TOK_SLASHSLASH_EQ)) { compound_op = TOK_SLASHSLASH; P_adv(p); }
        else if (P_check(p, TOK_PERCENT_EQ)) { compound_op = TOK_PERCENT; P_adv(p); }
        else if (P_check(p, TOK_ASSIGN))     { P_adv(p); }
        else return expr;

        VolaNode *rhs = parse_expr(p);
        if (compound_op) {
            /* Desugar x += e → x = x + e */
            VolaNode *lhs_ref = P_node(p, NODE_IDENT);
            lhs_ref->as.sval = expr->as.sval;
            VolaNode *binop = P_node(p, NODE_BINARY);
            binop->as.binary.op = compound_op;
            binop->as.binary.left = lhs_ref;
            binop->as.binary.right = rhs;
            rhs = binop;
        }
        VolaNode *n = P_node(p, NODE_ASSIGN);
        n->as.assign.name = expr->as.sval; n->as.assign.value = rhs;
        return n;
    }
    if (expr->kind == NODE_INDEX && P_check(p, TOK_ASSIGN)) {
        P_adv(p);
        VolaNode *rhs = parse_expr(p);
        VolaNode *n = P_node(p, NODE_INDEX_ASSIGN);
        n->as.index_assign.object = expr->as.index_access.object;
        n->as.index_assign.index  = expr->as.index_access.index;
        n->as.index_assign.value  = rhs;
        return n;
    }
    return expr;
}

VolaNode *vola_parse(VolaState *S, const char *source) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.S = S; p.arena = &S->arena; p.had_error = false;
    lex_init(&p.lex, source);
    P_adv(&p);
    int cap = 16, count = 0;
    VolaNode **stmts = vola_arena_alloc(p.arena, sizeof(VolaNode*) * cap);
    P_skip_nl(&p);
    while (!P_check(&p, TOK_EOF)) {
        GROW_ARRAY(&p, stmts, count, cap, VolaNode*);
        stmts[count++] = parse_stmt(&p);
        P_skip_nl(&p);
        if (p.had_error) break;
    }
    if (p.had_error) return NULL;
    VolaNode *bl = vola_node_new(&S->arena, NODE_BLOCK, 1, 1);
    bl->as.block.stmts = stmts; bl->as.block.count = count;
    return bl;
}

/* Tree-walk interpreter removed. Bytecode VM is below. */

/* ================================================================
 * Built-in functions
 * ================================================================ */

static VolaVal bi_print(VolaState *S, int argc, VolaVal *argv) {
    (void)S;
    for (int i = 0; i < argc; i++) { if (i) printf(" "); vola_val_print(argv[i], stdout); }
    printf("\n"); return vola_val_null();
}
static VolaVal bi_len(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 1) { vola_error(S, 0, "len() takes 1 argument"); return vola_val_null(); }
    if (argv[0].kind == VAL_LIST) return vola_val_i64(argv[0].as.list->count);
    if (argv[0].kind == VAL_STRING) return vola_val_i64(argv[0].as.str->len);
    if (argv[0].kind == VAL_BUFFER) return vola_val_i64(argv[0].as.buf->count);
    vola_error(S, 0, "len() requires list, string or buffer"); return vola_val_null();
}

static VolaVal bi_make_buffer(VolaState *S, VolaTypeTag t, const char *name, int argc, VolaVal *argv) {
    if (argc != 1 || argv[0].kind != VAL_I64) {
        vola_error(S, 0, "%s(n) expects an integer length", name);
        return vola_val_null();
    }
    if (argv[0].as.ival < 0) { vola_error(S, 0, "%s: length must be >= 0", name); return vola_val_null(); }
    return vola_val_buffer_new(S, t, (int)argv[0].as.ival);
}
static VolaVal bi_f64buf(VolaState *S, int argc, VolaVal *argv) { return bi_make_buffer(S, VOLA_TYPE_F64, "f64buf", argc, argv); }
static VolaVal bi_f32buf(VolaState *S, int argc, VolaVal *argv) { return bi_make_buffer(S, VOLA_TYPE_F32, "f32buf", argc, argv); }
static VolaVal bi_i32buf(VolaState *S, int argc, VolaVal *argv) { return bi_make_buffer(S, VOLA_TYPE_I32, "i32buf", argc, argv); }
static VolaVal bi_i64buf(VolaState *S, int argc, VolaVal *argv) { return bi_make_buffer(S, VOLA_TYPE_I64, "i64buf", argc, argv); }
static VolaVal bi_push(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 2 || argv[0].kind != VAL_LIST) { vola_error(S, 0, "push(list, item)"); return vola_val_null(); }
    vola_list_push(argv[0], argv[1]); return argv[0];
}
static VolaVal bi_type(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 1) return vola_val_null();
    const char *n = "null";
    switch (argv[0].kind) {
    case VAL_NULL: n="null"; break; case VAL_BOOL: n="bool"; break;
    case VAL_I64: n="i64"; break; case VAL_F64: n="f64"; break;
    case VAL_STRING: n="string"; break; case VAL_LIST: n="list"; break;
    case VAL_MAP: n="map"; break; case VAL_FN: n="fn"; break; case VAL_CFUNC: n="cfunc"; break;
    case VAL_OBJECT: n=argv[0].as.obj->type->name; break;
    case VAL_BUFFER:
        switch (argv[0].as.buf->elem_type) {
        case VOLA_TYPE_F64: n="f64buf"; break; case VOLA_TYPE_F32: n="f32buf"; break;
        case VOLA_TYPE_I32: n="i32buf"; break; case VOLA_TYPE_I64: n="i64buf"; break;
        default: n="buffer"; break;
        }
        break;
    }
    return vola_val_string_new(S, n, strlen(n));
}

#define DEF_M1(fn) static VolaVal bi_##fn(VolaState *S, int argc, VolaVal *argv) { \
    if (argc!=1) { vola_error(S,0,#fn "() takes 1 arg"); return vola_val_null(); } \
    return vola_val_f64(fn(vola_val_as_number(argv[0]))); }
#define DEF_M2(fn) static VolaVal bi_##fn(VolaState *S, int argc, VolaVal *argv) { \
    if (argc!=2) { vola_error(S,0,#fn "() takes 2 args"); return vola_val_null(); } \
    return vola_val_f64(fn(vola_val_as_number(argv[0]), vola_val_as_number(argv[1]))); }

DEF_M1(exp) DEF_M1(log) DEF_M1(log2) DEF_M1(log10) DEF_M1(sqrt) DEF_M1(cbrt)
DEF_M1(sin) DEF_M1(cos) DEF_M1(tan) DEF_M1(asin) DEF_M1(acos) DEF_M1(atan)
DEF_M1(fabs) DEF_M1(floor) DEF_M1(ceil) DEF_M1(round)
DEF_M2(pow) DEF_M2(atan2) DEF_M2(fmin) DEF_M2(fmax)

/*
 * pmap(list, func) — parallel map.
 * Calls func(element) for each element of list, in parallel using OpenMP.
 * func must be a C function (VAL_CFUNC) that is thread-safe.
 * Returns a list of results in the same order.
 *
 * Usage: results = pmap(configs, solve_one)
 */
static VolaVal bi_pmap(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 2) { vola_error(S, 0, "pmap(list, func)"); return vola_val_null(); }
    if (argv[0].kind != VAL_LIST) { vola_error(S, 0, "pmap: first arg must be a list"); return vola_val_null(); }
    if (argv[1].kind != VAL_CFUNC) { vola_error(S, 0, "pmap: second arg must be a C function"); return vola_val_null(); }

    VolaListData *input = argv[0].as.list;
    VolaCFunc func = argv[1].as.cfunc;
    int n = input->count;

    /* Pre-allocate output array (filled in parallel) */
    VolaVal *out = vola_alloc(S, sizeof(VolaVal) * n);
    if (!out) return vola_val_null();
    for (int i = 0; i < n; i++) out[i] = vola_val_null();

    /* Run in parallel — each thread calls the C function independently.
       The C function must NOT allocate GC objects or touch the VM. */
    #ifdef _OPENMP
    #pragma omp parallel for schedule(dynamic)
    #endif
    for (int i = 0; i < n; i++) {
        out[i] = func(NULL, 1, &input->items[i]);
    }

    /* Collect results into a Vola list (single-threaded, GC-safe) */
    VolaVal result = vola_val_list_new(S);
    vola_gc_push_temp(S, result);
    for (int i = 0; i < n; i++) {
        vola_list_push(result, out[i]);
    }
    vola_gc_pop_temps(S, 1);
    vola_free(S, out);
    return result;
}

/*
 * bmap(buffer, "kernel") — parallel element-wise map of a @jit kernel.
 *
 * Applies the named @jit kernel to every element of an f64 buffer, in
 * parallel (OpenMP, when the library is built with it), returning a new f64
 * buffer of the same length: out[i] = kernel(in[i]).
 *
 * The kernel is referenced by name (it is compiled on demand if needed) and
 * must have the exact signature (f64) -> f64. The parallel region is pure C:
 * a bare function pointer over two flat arrays — no GC, no VM, no locks.
 *
 * Usage: scaled = bmap(samples, "attenuate")
 */
static VolaVal bi_bmap(VolaState *S, int argc, VolaVal *argv) {
    if (argc != 2) { vola_error(S, 0, "bmap(buffer, \"kernel\")"); return vola_val_null(); }
    if (argv[0].kind != VAL_BUFFER) { vola_error(S, 0, "bmap: first arg must be a buffer"); return vola_val_null(); }
    if (argv[1].kind != VAL_STRING) { vola_error(S, 0, "bmap: second arg must be a kernel name string"); return vola_val_null(); }
    if (argv[0].as.buf->elem_type != VOLA_TYPE_F64) { vola_error(S, 0, "bmap: buffer must be f64"); return vola_val_null(); }
    const char *kname = argv[1].as.str->data;

    /* Locate the @jit kernel, compiling it on demand if not yet built. */
    int ei = -1;
    for (int i = 0; i < S->jit_count; i++)
        if (!strcmp(S->jit_entries[i].name, kname)) { ei = i; break; }
    if (ei < 0) { vola_error(S, 0, "bmap: no @jit kernel named '%s'", kname); return vola_val_null(); }
    if (!S->jit_entries[ei].fn_ptr && vola_jit_compile_one(S, kname, true) != 0) return vola_val_null();

    VolaJitEntry *e = &S->jit_entries[ei];
    if (e->param_count != 1 || e->param_types[0] != VOLA_TYPE_F64 || e->ret_type != VOLA_TYPE_F64) {
        vola_error(S, 0, "bmap: kernel '%s' must have signature (f64) -> f64", kname);
        return vola_val_null();
    }

    int n = argv[0].as.buf->count;
    VolaVal outv = vola_val_buffer_new(S, VOLA_TYPE_F64, n);   /* may GC; argv is stack-rooted */
    if (S->has_error) return vola_val_null();

    double *src = (double *)argv[0].as.buf->data;
    double *dst = (double *)outv.as.buf->data;
    double (*fn)(double);
    *(void **)&fn = e->fn_ptr;

    /* Pure C inside the parallel region: bare pointer, flat arrays, no GC/VM. */
    #ifdef _OPENMP
    #pragma omp parallel for schedule(static)
    #endif
    for (int i = 0; i < n; i++) dst[i] = fn(src[i]);

    return outv;
}

/* ================================================================
 * Bytecode chunk helpers
 * ================================================================ */

VolaChunk *vola_chunk_new(VolaState *S, const char *name, int arity) {
    VolaChunk *c = vola_calloc(S, 1, sizeof(VolaChunk));
    if (!c) return NULL;
    c->owner = S;
    c->arity = arity;
    c->name = name ? vola_strdup_mem(S, name) : NULL;
    if (name && !c->name) { vola_free(S, c); return NULL; }
    return c;
}

void vola_chunk_free(VolaChunk *c) {
    VolaState *S = c->owner;
    vola_free(S, c->code); vola_free(S, c->constants); vola_free(S, c->lines); vola_free(S, c->name); vola_free(S, c);
}

void vola_chunk_emit_byte(VolaChunk *c, uint8_t byte, uint16_t line) {
    if (c->code_count >= c->code_cap) {
        c->code_cap = c->code_cap < 64 ? 64 : c->code_cap * 2;
        uint8_t *code = vola_realloc_mem(c->owner, c->code, c->code_cap);
        uint16_t *lines = vola_realloc_mem(c->owner, c->lines, sizeof(uint16_t) * c->code_cap);
        if (!code || !lines) return;
        c->code = code;
        c->lines = lines;
    }
    c->code[c->code_count] = byte;
    c->lines[c->code_count] = line;
    c->code_count++;
}

void vola_chunk_emit_u16(VolaChunk *c, uint16_t val, uint16_t line) {
    vola_chunk_emit_byte(c, (uint8_t)(val & 0xFF), line);
    vola_chunk_emit_byte(c, (uint8_t)(val >> 8), line);
}

int vola_chunk_add_const(VolaChunk *c, VolaVal val) {
    if (c->const_count >= c->const_cap) {
        c->const_cap = c->const_cap < 16 ? 16 : c->const_cap * 2;
        VolaVal *constants = vola_realloc_mem(c->owner, c->constants, sizeof(VolaVal) * c->const_cap);
        if (!constants) return -1;
        c->constants = constants;
    }
    c->constants[c->const_count] = val;
    return c->const_count++;
}

/* ================================================================
 * Bytecode compiler (AST → chunk)
 * ================================================================ */

typedef struct {
    char *name;
    int   slot;
    int   depth;
    bool  captured;
} CLocal;

typedef struct {
    uint8_t index;
    bool    is_local;
} CUpvalue;

typedef struct {
    int  start;          /* bytecode offset of loop condition */
    int  continue_target;/* bytecode offset where continue should jump (increment) */
    int *breaks;
    int  break_count;
    int  break_cap;
    int *continues;
    int  continue_count;
    int  continue_cap;
} CLoop;

typedef struct Compiler {
    struct Compiler *enclosing;
    VolaState        *S;
    VolaChunk        *chunk;
    const char      *source; /* original source for @jit */
    CLocal           locals[256];
    int              local_count;
    int              scope_depth;
    CUpvalue         upvalues[256];
    int              upvalue_count;
    CLoop            loops[32];
    int              loop_depth;
    bool             is_function; /* true = inside fn, false = script top-level */
} Compiler;

static void c_init(Compiler *C, Compiler *enclosing, VolaState *S, const char *name, int arity, const char *source) {
    C->enclosing = enclosing;
    C->S = S;
    C->chunk = vola_chunk_new(S, name, arity);
    C->source = source;
    C->local_count = 0;
    C->scope_depth = 0;
    C->upvalue_count = 0;
    C->loop_depth = 0;
    C->is_function = (enclosing != NULL);
}

static void c_emit(Compiler *C, uint8_t byte, uint16_t line) {
    if (!C->chunk || C->S->has_error) return;
    vola_chunk_emit_byte(C->chunk, byte, line);
}

static bool c_check_u8(Compiler *C, int value, uint16_t line, const char *what) {
    if (value >= 0 && value <= UINT8_MAX) return true;
    vola_error(C->S, line, "%s exceeds 255", what);
    return false;
}

static bool c_check_u16(Compiler *C, int value, uint16_t line, const char *what) {
    if (value >= 0 && value <= UINT16_MAX) return true;
    vola_error(C->S, line, "%s exceeds 65535", what);
    return false;
}

static void c_emit_u8(Compiler *C, int value, uint16_t line, const char *what) {
    if (!c_check_u8(C, value, line, what)) return;
    c_emit(C, (uint8_t)value, line);
}

static void c_emit_u16(Compiler *C, int value, uint16_t line, const char *what) {
    if (!c_check_u16(C, value, line, what)) return;
    vola_chunk_emit_u16(C->chunk, (uint16_t)value, line);
}

static void c_emit2(Compiler *C, uint8_t op, int arg, uint16_t line) {
    if (!c_check_u16(C, arg, line, "bytecode operand")) return;
    c_emit(C, op, line);
    vola_chunk_emit_u16(C->chunk, (uint16_t)arg, line);
}

static int c_emit_jump(Compiler *C, uint8_t op, uint16_t line) {
    c_emit(C, op, line);
    int offset = C->chunk->code_count;
    vola_chunk_emit_u16(C->chunk, 0xFFFF, line); /* placeholder */
    return offset;
}

static void c_patch_jump(Compiler *C, int offset) {
    if (offset < 0 || C->S->has_error) return;
    int jump = C->chunk->code_count - offset - 2;
    if (!c_check_u16(C, jump, C->chunk->lines[offset], "jump distance")) return;
    C->chunk->code[offset] = (uint8_t)(jump & 0xFF);
    C->chunk->code[offset + 1] = (uint8_t)(jump >> 8);
}

static void c_emit_loop_back(Compiler *C, int loop_start, uint16_t line) {
    int loop_offset = C->chunk->code_count - loop_start + 3;
    if (!c_check_u16(C, loop_offset, line, "loop body")) return;
    c_emit(C, OP_LOOP, line);
    vola_chunk_emit_u16(C->chunk, (uint16_t)loop_offset, line);
}

static int c_add_const(Compiler *C, VolaVal val) {
    int idx = vola_chunk_add_const(C->chunk, val);
    if (!c_check_u16(C, idx, 0, "constant index")) return -1;
    return idx;
}

static int c_add_string_const(Compiler *C, const char *s) {
    /* Check if already in constant pool */
    for (int i = 0; i < C->chunk->const_count; i++) {
        VolaVal v = C->chunk->constants[i];
        if (v.kind == VAL_STRING && strcmp(v.as.str->data, s) == 0) return i;
    }
    VolaVal sv = vola_val_string_new(C->S, s, strlen(s));
    vola_gc_push_temp(C->S, sv); /* protect from GC during compilation */
    int idx = c_add_const(C, sv);
    vola_gc_pop_temps(C->S, 1);
    return idx;
}

/* Local variable management */
static int c_add_local(Compiler *C, const char *name) {
    if (C->local_count >= 256) { vola_error(C->S, 0, "too many locals"); return -1; }
    CLocal *l = &C->locals[C->local_count];
    l->name = (char*)name; l->slot = C->local_count; l->depth = C->scope_depth; l->captured = false;
    return C->local_count++;
}

static int c_resolve_local(Compiler *C, const char *name) {
    for (int i = C->local_count - 1; i >= 0; i--)
        if (strcmp(C->locals[i].name, name) == 0) return i;
    return -1;
}

static int c_add_upvalue(Compiler *C, int index, bool is_local) {
    for (int i = 0; i < C->upvalue_count; i++)
        if (C->upvalues[i].index == index && C->upvalues[i].is_local == is_local) return i;
    if (C->upvalue_count >= 256) { vola_error(C->S, 0, "too many upvalues"); return -1; }
    if (!c_check_u8(C, index, 0, "upvalue index")) return -1;
    C->upvalues[C->upvalue_count].index = (uint8_t)index;
    C->upvalues[C->upvalue_count].is_local = is_local;
    C->chunk->n_upvalues = C->upvalue_count + 1;
    return C->upvalue_count++;
}

static int c_resolve_upvalue(Compiler *C, const char *name) {
    if (!C->enclosing) return -1;
    int local = c_resolve_local(C->enclosing, name);
    if (local >= 0) { C->enclosing->locals[local].captured = true; return c_add_upvalue(C, local, true); }
    int up = c_resolve_upvalue(C->enclosing, name);
    if (up >= 0) return c_add_upvalue(C, up, false);
    return -1;
}

/* Emit variable access */
static void c_emit_get_var(Compiler *C, const char *name, uint16_t line) {
    int slot = c_resolve_local(C, name);
    if (slot >= 0) { c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, slot, line, "local slot"); return; }
    int up = c_resolve_upvalue(C, name);
    if (up >= 0) { c_emit(C, OP_GET_UPVALUE, line); c_emit_u8(C, up, line, "upvalue slot"); return; }
    /* Global: resolve to slot index at compile time */
    int gi = gval_ensure(C->S, name);
    if (gi < 0) return;
    c_emit2(C, OP_GET_GLOBAL, gi, line);
}

static void c_emit_set_var(Compiler *C, const char *name, uint16_t line) {
    int slot = c_resolve_local(C, name);
    if (slot >= 0) { c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, slot, line, "local slot"); return; }
    /* Global: resolve to slot index at compile time */
    int gi = gval_ensure(C->S, name);
    if (gi < 0) return;
    c_emit2(C, OP_SET_GLOBAL, gi, line);
}

/* Loop management */
static void c_loop_begin(Compiler *C) {
    if (C->loop_depth >= 32) {
        vola_error(C->S, 0, "too many nested loops");
        return;
    }
    CLoop *lp = &C->loops[C->loop_depth++];
    lp->start = C->chunk->code_count;
    lp->continue_target = -1;
    lp->breaks = NULL; lp->break_count = 0; lp->break_cap = 0;
    lp->continues = NULL; lp->continue_count = 0; lp->continue_cap = 0;
}

static void c_loop_set_continue(Compiler *C) {
    if (C->loop_depth <= 0 || C->S->has_error) return;
    C->loops[C->loop_depth - 1].continue_target = C->chunk->code_count;
}

static void c_loop_end(Compiler *C) {
    if (C->loop_depth <= 0 || C->S->has_error) return;
    CLoop *lp = &C->loops[--C->loop_depth];
    /* Patch breaks to jump to current position (after loop) */
    for (int i = 0; i < lp->break_count; i++) c_patch_jump(C, lp->breaks[i]);
    /* Patch continues to jump to the continue target (increment section) */
    if (lp->continue_target >= 0) {
        for (int i = 0; i < lp->continue_count; i++) {
            /* Manually patch: target = continue_target, source = continues[i] */
            int off = lp->continue_target - lp->continues[i] - 2;
            if (!c_check_u16(C, off, C->chunk->lines[lp->continues[i]], "continue jump distance")) continue;
            C->chunk->code[lp->continues[i]] = (uint8_t)(off & 0xFF);
            C->chunk->code[lp->continues[i] + 1] = (uint8_t)(off >> 8);
        }
    }
    vola_free(C->S, lp->breaks);
    vola_free(C->S, lp->continues);
}

static void c_emit_break(Compiler *C, uint16_t line) {
    if (C->loop_depth <= 0) { vola_error(C->S, line, "break outside loop"); return; }
    CLoop *lp = &C->loops[C->loop_depth - 1];
    if (lp->break_count >= lp->break_cap) {
        lp->break_cap = lp->break_cap < 4 ? 4 : lp->break_cap * 2;
        int *breaks = vola_realloc_mem(C->S, lp->breaks, sizeof(int) * lp->break_cap);
        if (!breaks) return;
        lp->breaks = breaks;
    }
    lp->breaks[lp->break_count++] = c_emit_jump(C, OP_JUMP, line);
}

/* Forward declaration */
static void compile_node(Compiler *C, VolaNode *node, bool want_value);

static void compile_expr(Compiler *C, VolaNode *node) { compile_node(C, node, true); }

static void compile_stmt(Compiler *C, VolaNode *node) {
    compile_node(C, node, false);
}

static void compile_block_stmts(Compiler *C, VolaNode *block, bool want_value) {
    for (int i = 0; i < block->as.block.count; i++) {
        bool is_last = (i == block->as.block.count - 1);
        if (is_last && want_value)
            compile_expr(C, block->as.block.stmts[i]);
        else
            compile_stmt(C, block->as.block.stmts[i]);
    }
    if (block->as.block.count == 0 && want_value)
        c_emit(C, OP_NULL, block->line);
}

static void collect_function_locals(Compiler *C, VolaNode *node) {
    if (!node || C->S->has_error) return;
    switch (node->kind) {
    case NODE_ASSIGN:
        if (c_resolve_local(C, node->as.assign.name) < 0)
            c_add_local(C, node->as.assign.name);
        collect_function_locals(C, node->as.assign.value);
        break;
    case NODE_BINARY:
        collect_function_locals(C, node->as.binary.left);
        collect_function_locals(C, node->as.binary.right);
        break;
    case NODE_UNARY:
        collect_function_locals(C, node->as.unary.operand);
        break;
    case NODE_CALL:
        collect_function_locals(C, node->as.call.callee);
        for (int i = 0; i < node->as.call.argc; i++)
            collect_function_locals(C, node->as.call.args[i]);
        break;
    case NODE_METHOD_CALL:
        collect_function_locals(C, node->as.method_call.object);
        for (int i = 0; i < node->as.method_call.argc; i++)
            collect_function_locals(C, node->as.method_call.args[i]);
        break;
    case NODE_INDEX:
        collect_function_locals(C, node->as.index_access.object);
        collect_function_locals(C, node->as.index_access.index);
        break;
    case NODE_INDEX_ASSIGN:
        collect_function_locals(C, node->as.index_assign.object);
        collect_function_locals(C, node->as.index_assign.index);
        collect_function_locals(C, node->as.index_assign.value);
        break;
    case NODE_FIELD:
        collect_function_locals(C, node->as.field.object);
        break;
    case NODE_BLOCK:
        for (int i = 0; i < node->as.block.count; i++)
            collect_function_locals(C, node->as.block.stmts[i]);
        break;
    case NODE_IF:
        collect_function_locals(C, node->as.if_stmt.cond);
        collect_function_locals(C, node->as.if_stmt.then_b);
        collect_function_locals(C, node->as.if_stmt.else_b);
        break;
    case NODE_FOR_RANGE:
        collect_function_locals(C, node->as.for_range.start);
        collect_function_locals(C, node->as.for_range.end);
        collect_function_locals(C, node->as.for_range.body);
        break;
    case NODE_FOR_ITER:
        collect_function_locals(C, node->as.for_iter.iter);
        collect_function_locals(C, node->as.for_iter.body);
        break;
    case NODE_WHILE:
        collect_function_locals(C, node->as.while_stmt.cond);
        collect_function_locals(C, node->as.while_stmt.body);
        break;
    case NODE_RETURN:
        collect_function_locals(C, node->as.ret.expr);
        break;
    case NODE_LIST:
        for (int i = 0; i < node->as.list.count; i++)
            collect_function_locals(C, node->as.list.elems[i]);
        break;
    case NODE_MAP:
        for (int i = 0; i < node->as.map.count; i++)
            collect_function_locals(C, node->as.map.vals[i]);
        break;
    case NODE_STR_INTERP:
        for (int i = 0; i < node->as.str_interp.count; i++)
            collect_function_locals(C, node->as.str_interp.parts[i]);
        break;
    case NODE_FN_DECL:
        if (node->as.fn_decl.name && c_resolve_local(C, node->as.fn_decl.name) < 0)
            c_add_local(C, node->as.fn_decl.name);
        break; /* nested functions collect their own locals */
    default:
        break;
    }
}

static void compile_node(Compiler *C, VolaNode *node, bool want_value) {
    if (!node || C->S->has_error) return;
    uint16_t line = (uint16_t)node->line;

    switch (node->kind) {
    case NODE_INT_LIT:
        c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(node->as.ival)), line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_FLOAT_LIT:
        c_emit2(C, OP_CONST, c_add_const(C, vola_val_f64(node->as.fval)), line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_BOOL_LIT:
        c_emit(C, node->as.bval ? OP_TRUE : OP_FALSE, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_NULL_LIT:
        c_emit(C, OP_NULL, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_STRING_LIT:
        c_emit2(C, OP_CONST, c_add_string_const(C, node->as.sval), line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_STR_INTERP:
        for (int i = 0; i < node->as.str_interp.count; i++)
            compile_expr(C, node->as.str_interp.parts[i]);
        c_emit(C, OP_CONCAT, line);
        c_emit_u8(C, node->as.str_interp.count, line, "string interpolation part count");
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_IDENT:
        c_emit_get_var(C, node->as.sval, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_ASSIGN: {
        compile_expr(C, node->as.assign.value);
        c_emit_set_var(C, node->as.assign.name, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }

    case NODE_BINARY: {
        /* Short-circuit for && and || */
        if (node->as.binary.op == TOK_AND) {
            compile_expr(C, node->as.binary.left);
            int jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);
            compile_expr(C, node->as.binary.right);
            /* Convert to bool */
            int end = c_emit_jump(C, OP_JUMP, line);
            c_patch_jump(C, jump);
            c_emit(C, OP_FALSE, line);
            c_patch_jump(C, end);
            if (!want_value) c_emit(C, OP_POP, line);
            break;
        }
        if (node->as.binary.op == TOK_OR) {
            compile_expr(C, node->as.binary.left);
            /* Duplicate, test, jump if true */
            int false_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);
            c_emit(C, OP_TRUE, line);
            int end = c_emit_jump(C, OP_JUMP, line);
            c_patch_jump(C, false_jump);
            compile_expr(C, node->as.binary.right);
            c_patch_jump(C, end);
            if (!want_value) c_emit(C, OP_POP, line);
            break;
        }
        compile_expr(C, node->as.binary.left);
        compile_expr(C, node->as.binary.right);
        switch (node->as.binary.op) {
        case TOK_PLUS: c_emit(C, OP_ADD, line); break;
        case TOK_MINUS: c_emit(C, OP_SUB, line); break;
        case TOK_STAR: c_emit(C, OP_MUL, line); break;
        case TOK_SLASH: c_emit(C, OP_DIV, line); break;
        case TOK_SLASHSLASH: c_emit(C, OP_IDIV, line); break;
        case TOK_PERCENT: c_emit(C, OP_MOD, line); break;
        case TOK_EQ: c_emit(C, OP_EQ, line); break;
        case TOK_NEQ: c_emit(C, OP_NEQ, line); break;
        case TOK_LT: c_emit(C, OP_LT, line); break;
        case TOK_GT: c_emit(C, OP_GT, line); break;
        case TOK_LE: c_emit(C, OP_LE, line); break;
        case TOK_GE: c_emit(C, OP_GE, line); break;
        default: break;
        }
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }

    case NODE_UNARY:
        compile_expr(C, node->as.unary.operand);
        if (node->as.unary.op == TOK_MINUS) c_emit(C, OP_NEGATE, line);
        else if (node->as.unary.op == TOK_BANG) c_emit(C, OP_NOT, line);
        else if (node->as.unary.op == TOK_TILDE) c_emit(C, OP_BIT_NOT, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_CALL: {
        compile_expr(C, node->as.call.callee);
        for (int i = 0; i < node->as.call.argc; i++) compile_expr(C, node->as.call.args[i]);
        c_emit(C, OP_CALL, line);
        c_emit_u8(C, node->as.call.argc, line, "argument count");
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }

    case NODE_METHOD_CALL: {
        compile_expr(C, node->as.method_call.object);
        for (int i = 0; i < node->as.method_call.argc; i++)
            compile_expr(C, node->as.method_call.args[i]);
        c_emit2(C, OP_METHOD_CALL, c_add_string_const(C, node->as.method_call.method), line);
        c_emit_u8(C, node->as.method_call.argc, line, "argument count");
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }

    case NODE_INDEX:
        compile_expr(C, node->as.index_access.object);
        compile_expr(C, node->as.index_access.index);
        c_emit(C, OP_GET_INDEX, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_INDEX_ASSIGN:
        compile_expr(C, node->as.index_assign.object);
        compile_expr(C, node->as.index_assign.index);
        compile_expr(C, node->as.index_assign.value);
        c_emit(C, OP_SET_INDEX, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_FIELD:
        compile_expr(C, node->as.field.object);
        c_emit2(C, OP_GET_FIELD, c_add_string_const(C, node->as.field.name), line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;

    case NODE_BLOCK:
        compile_block_stmts(C, node, want_value);
        break;

    case NODE_IF: {
        compile_expr(C, node->as.if_stmt.cond);
        int else_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);
        if (node->as.if_stmt.then_b->kind == NODE_BLOCK)
            compile_block_stmts(C, node->as.if_stmt.then_b, want_value);
        else
            compile_node(C, node->as.if_stmt.then_b, want_value);
        int end_jump = c_emit_jump(C, OP_JUMP, line);
        c_patch_jump(C, else_jump);
        if (node->as.if_stmt.else_b) {
            compile_node(C, node->as.if_stmt.else_b, want_value);
        } else if (want_value) {
            c_emit(C, OP_NULL, line);
        }
        c_patch_jump(C, end_jump);
        break;
    }

    case NODE_FOR_RANGE: {
        /* Push start value → becomes the loop var local (stays on stack) */
        compile_expr(C, node->as.for_range.start);
        int var_slot = c_add_local(C, node->as.for_range.var);
        /* Push end value → becomes hidden __end local (stays on stack) */
        compile_expr(C, node->as.for_range.end);
        int end_slot = c_add_local(C, "__end");

        c_loop_begin(C);
        int loop_start = C->chunk->code_count;
        /* Condition: var < end */
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, var_slot, line, "local slot");
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, end_slot, line, "local slot");
        c_emit(C, OP_LT, line);
        int exit_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);

        /* Body */
        if (node->as.for_range.body->kind == NODE_BLOCK)
            compile_block_stmts(C, node->as.for_range.body, false);
        else
            compile_stmt(C, node->as.for_range.body);

        /* Increment: var = var + 1 (continue target) */
        c_loop_set_continue(C);
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, var_slot, line, "local slot");
        c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(1)), line);
        c_emit(C, OP_ADD, line);
        c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, var_slot, line, "local slot");
        c_emit(C, OP_POP, line);

        /* Loop back */
        c_emit_loop_back(C, loop_start, line);

        c_patch_jump(C, exit_jump);
        c_loop_end(C);
        /* Pop loop locals from stack */
        c_emit(C, OP_POP, line); /* __end */
        c_emit(C, OP_POP, line); /* var */
        C->local_count -= 2;
        if (want_value) c_emit(C, OP_NULL, line);
        break;
    }

    case NODE_FOR_ITER: {
        bool is_map_iter = (node->as.for_iter.var2 != NULL);

        /* Push iterable → __coll local */
        compile_expr(C, node->as.for_iter.iter);
        int coll_slot = c_add_local(C, "__coll");

        if (is_map_iter) {
            /* for k, v in map: call keys() on the map to get a list,
               then iterate the list and look up each value */
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, coll_slot, line, "local slot");
            c_emit2(C, OP_METHOD_CALL, c_add_string_const(C, "keys"), line);
            c_emit(C, 0, line); /* argc=0 */
            int list_slot = c_add_local(C, "__keys");
            /* __idx */
            c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(0)), line);
            int idx_slot = c_add_local(C, "__idx");
            /* key var */
            c_emit(C, OP_NULL, line);
            int kvar_slot = c_add_local(C, node->as.for_iter.var);
            /* value var */
            c_emit(C, OP_NULL, line);
            int vvar_slot = c_add_local(C, node->as.for_iter.var2);

            c_loop_begin(C);
            int loop_start = C->chunk->code_count;
            /* idx < keys.length */
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, list_slot, line, "local slot");
            c_emit2(C, OP_GET_FIELD, c_add_string_const(C, "length"), line);
            c_emit(C, OP_LT, line);
            int exit_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);
            /* k = keys[idx] */
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, list_slot, line, "local slot");
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
            c_emit(C, OP_GET_INDEX, line);
            c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, kvar_slot, line, "local slot");
            c_emit(C, OP_POP, line);
            /* v = map[k] */
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, coll_slot, line, "local slot");
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, kvar_slot, line, "local slot");
            c_emit(C, OP_GET_INDEX, line);
            c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, vvar_slot, line, "local slot");
            c_emit(C, OP_POP, line);
            /* Body */
            if (node->as.for_iter.body->kind == NODE_BLOCK)
                compile_block_stmts(C, node->as.for_iter.body, false);
            else compile_stmt(C, node->as.for_iter.body);
            /* Increment */
            c_loop_set_continue(C);
            c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
            c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(1)), line);
            c_emit(C, OP_ADD, line);
            c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
            c_emit(C, OP_POP, line);
            c_emit_loop_back(C, loop_start, line);
            c_patch_jump(C, exit_jump);
            c_loop_end(C);
            c_emit(C, OP_POP, line); /* vvar */
            c_emit(C, OP_POP, line); /* kvar */
            c_emit(C, OP_POP, line); /* __idx */
            c_emit(C, OP_POP, line); /* __keys */
            c_emit(C, OP_POP, line); /* __coll */
            C->local_count -= 5;
            if (want_value) c_emit(C, OP_NULL, line);
            break;
        }

        /* Single-var list iteration: for item in list { ... } */
        int list_slot = coll_slot; /* reuse the name */
        /* Push 0 → __idx local (stays on stack) */
        c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(0)), line);
        int idx_slot = c_add_local(C, "__idx");
        /* Push null → loop var local (stays on stack) */
        c_emit(C, OP_NULL, line);
        int var_slot = c_add_local(C, node->as.for_iter.var);

        c_loop_begin(C);
        int loop_start = C->chunk->code_count;

        /* Condition: idx < len(list) — use OP_GET_FIELD "length" */
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, list_slot, line, "local slot");
        c_emit2(C, OP_GET_FIELD, c_add_string_const(C, "length"), line);
        c_emit(C, OP_LT, line);
        int exit_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);

        /* var = list[idx] */
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, list_slot, line, "local slot");
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
        c_emit(C, OP_GET_INDEX, line);
        c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, var_slot, line, "local slot");
        c_emit(C, OP_POP, line);

        /* Body */
        if (node->as.for_iter.body->kind == NODE_BLOCK)
            compile_block_stmts(C, node->as.for_iter.body, false);
        else
            compile_stmt(C, node->as.for_iter.body);

        /* Increment idx (continue target) */
        c_loop_set_continue(C);
        c_emit(C, OP_GET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
        c_emit2(C, OP_CONST, c_add_const(C, vola_val_i64(1)), line);
        c_emit(C, OP_ADD, line);
        c_emit(C, OP_SET_LOCAL, line); c_emit_u8(C, idx_slot, line, "local slot");
        c_emit(C, OP_POP, line);

        c_emit_loop_back(C, loop_start, line);
        c_patch_jump(C, exit_jump);
        c_loop_end(C);
        c_emit(C, OP_POP, line); /* var */
        c_emit(C, OP_POP, line); /* __idx */
        c_emit(C, OP_POP, line); /* __list */
        C->local_count -= 3;
        if (want_value) c_emit(C, OP_NULL, line);
        break;
    }

    case NODE_WHILE: {
        c_loop_begin(C);
        c_loop_set_continue(C); /* continue jumps to condition */
        int loop_start = C->chunk->code_count;
        compile_expr(C, node->as.while_stmt.cond);
        int exit_jump = c_emit_jump(C, OP_JUMP_IF_FALSE, line);
        if (node->as.while_stmt.body->kind == NODE_BLOCK)
            compile_block_stmts(C, node->as.while_stmt.body, false);
        else
            compile_stmt(C, node->as.while_stmt.body);
        c_emit_loop_back(C, loop_start, line);
        c_patch_jump(C, exit_jump);
        c_loop_end(C);
        if (want_value) c_emit(C, OP_NULL, line);
        break;
    }

    case NODE_BREAK:
        if (C->loop_depth > 0) c_emit_break(C, line);
        break;

    case NODE_CONTINUE:
        if (C->loop_depth > 0) {
            CLoop *lp = &C->loops[C->loop_depth - 1];
            if (lp->continue_target >= 0) {
                /* Jump backward to the continue target (increment) */
                int offset = C->chunk->code_count - lp->continue_target + 3;
                if (c_check_u16(C, offset, line, "continue loop distance")) {
                    c_emit(C, OP_LOOP, line);
                    c_emit_u16(C, offset, line, "continue loop distance");
                }
            } else {
                /* Continue target not yet known — emit forward jump, patch later */
                if (lp->continue_count >= lp->continue_cap) {
                    lp->continue_cap = lp->continue_cap < 4 ? 4 : lp->continue_cap * 2;
                    int *continues = vola_realloc_mem(C->S, lp->continues, sizeof(int) * lp->continue_cap);
                    if (!continues) break;
                    lp->continues = continues;
                }
                lp->continues[lp->continue_count++] = c_emit_jump(C, OP_JUMP, line);
            }
        }
        break;

    case NODE_RETURN: {
        if (node->as.ret.expr) compile_expr(C, node->as.ret.expr);
        else c_emit(C, OP_NULL, line);
        c_emit(C, OP_RETURN, line);
        break;
    }

    case NODE_FN_DECL: {
        if (node->as.fn_decl.is_jit) {
            /* Register @jit source for later compilation */
            int name_idx = c_add_string_const(C, node->as.fn_decl.name);
            /* Store source text via vola_jit_register */
            vola_jit_register(C->S, node->as.fn_decl.name,
                             node->as.fn_decl.source_start,
                             node->as.fn_decl.source_len);
            (void)name_idx;
            if (want_value) c_emit(C, OP_NULL, line);
            break;
        }

        /* Compile inner function */
        Compiler inner;
        c_init(&inner, C, C->S, node->as.fn_decl.name, node->as.fn_decl.param_count, C->source);
        /* Add parameters as locals */
        for (int i = 0; i < node->as.fn_decl.param_count; i++)
            c_add_local(&inner, node->as.fn_decl.params[i]);
        int params_and_locals = inner.local_count;
        collect_function_locals(&inner, node->as.fn_decl.body);
        for (int i = params_and_locals; i < inner.local_count; i++)
            c_emit(&inner, OP_NULL, line);
        /* Compile body */
        if (node->as.fn_decl.body->kind == NODE_BLOCK)
            compile_block_stmts(&inner, node->as.fn_decl.body, true);
        else
            compile_expr(&inner, node->as.fn_decl.body);
        c_emit(&inner, OP_RETURN, line);

        /* Emit closure in outer function */
        int chunk_idx = c_add_const(C, vola_val_null()); /* placeholder, replaced below */
        /* Store chunk pointer as i64 in constant (cast) */
        C->chunk->constants[chunk_idx].kind = VAL_I64;
        C->chunk->constants[chunk_idx].as.ival = (int64_t)(intptr_t)inner.chunk;

        c_emit2(C, OP_CLOSURE, chunk_idx, line);
        /* Emit upvalue descriptors */
        for (int i = 0; i < inner.upvalue_count; i++) {
            c_emit(C, inner.upvalues[i].is_local ? 1 : 0, line);
            c_emit(C, inner.upvalues[i].index, line);
        }

        /* If named, assign to variable */
        if (node->as.fn_decl.name) {
            c_emit_set_var(C, node->as.fn_decl.name, line);
            if (!want_value) c_emit(C, OP_POP, line);
        } else if (!want_value) {
            c_emit(C, OP_POP, line);
        }
        break;
    }

    case NODE_LIST: {
        for (int i = 0; i < node->as.list.count; i++) compile_expr(C, node->as.list.elems[i]);
        c_emit2(C, OP_LIST, node->as.list.count, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }

    case NODE_MAP: {
        for (int i = 0; i < node->as.map.count; i++) {
            c_emit2(C, OP_CONST, c_add_string_const(C, node->as.map.keys[i]), line);
            compile_expr(C, node->as.map.vals[i]);
        }
        c_emit2(C, OP_MAP, node->as.map.count, line);
        if (!want_value) c_emit(C, OP_POP, line);
        break;
    }
    }
}

VolaChunk *vola_compile(VolaState *S, VolaNode *ast, const char *source) {
    /* Raise GC threshold during compilation to avoid collecting constants.
       This is safe: compilation is short-lived and doesn't create unbounded GC objects. */
    size_t saved_threshold = S->gc_threshold;
    S->gc_threshold = S->gc_count + 10000;

    Compiler C;
    c_init(&C, NULL, S, "<script>", 0, source);
    if (ast->kind == NODE_BLOCK) {
        for (int i = 0; i < ast->as.block.count; i++)
            compile_stmt(&C, ast->as.block.stmts[i]);
    } else {
        compile_stmt(&C, ast);
    }
    c_emit(&C, OP_NULL, 0);
    c_emit(&C, OP_RETURN, 0);

    S->gc_threshold = saved_threshold;
    return C.chunk;
}

/* ================================================================
 * VM (stack-based bytecode interpreter)
 * ================================================================ */

/* Helpers used by the VM for binary operations */
static VolaVal vm_binary(VolaState *S, uint8_t op, VolaVal a, VolaVal b, uint16_t line);

static VolaVal vm_binary(VolaState *S, uint8_t op, VolaVal a, VolaVal b, uint16_t line) {
    /* String concat for ADD */
    if (op == OP_ADD && (a.kind == VAL_STRING || b.kind == VAL_STRING)) {
        size_t ll = 0, rl = 0;
        char *ls = vola_val_to_string(S, a, &ll);
        char *rs = vola_val_to_string(S, b, &rl);
        char *buf = (ls && rs) ? vola_alloc(S, ll + rl + 1) : NULL;
        VolaVal r = vola_val_null();
        if (buf) {
            memcpy(buf, ls, ll); memcpy(buf + ll, rs, rl); buf[ll+rl] = '\0';
            r = vola_val_string_new(S, buf, ll + rl);
        }
        vola_free(S, ls); vola_free(S, rs); vola_free(S, buf);
        return r;
    }
    /* Object operator overloading */
    if (a.kind == VAL_OBJECT || b.kind == VAL_OBJECT) {
        VolaObjType *t = (a.kind == VAL_OBJECT) ? a.as.obj->type :
                        (b.kind == VAL_OBJECT) ? b.as.obj->type : NULL;
        VolaCFunc handler = NULL;
        if (t) {
            switch (op) {
            case OP_ADD: handler = t->op_add; break;
            case OP_SUB: handler = t->op_sub; break;
            case OP_MUL: handler = t->op_mul; break;
            case OP_DIV: handler = t->op_div; break;
            default: break;
            }
        }
        if (handler) { VolaVal argv[2] = {a, b}; return handler(S, 2, argv); }
        vola_error(S, line, "operator not defined for %s", t ? t->name : "object");
        return vola_val_null();
    }
    /* Numeric */
    if (a.kind == VAL_I64 && b.kind == VAL_I64) {
        int64_t x = a.as.ival, y = b.as.ival;
        switch (op) {
        case OP_ADD: return vola_val_i64(x+y); case OP_SUB: return vola_val_i64(x-y);
        case OP_MUL: return vola_val_i64(x*y);
        /* OP_DIV intentionally falls through to the float branch: '/' always
           yields f64. Integer (floor) division is the '//' operator (OP_IDIV). */
        case OP_IDIV: {
            if(!y){vola_error(S,line,"integer division by zero");return vola_val_null();}
            int64_t q = x / y;
            if ((x % y != 0) && ((x < 0) != (y < 0))) q--;   /* floor toward -infinity */
            return vola_val_i64(q);
        }
        case OP_MOD: if(!y){vola_error(S,line,"modulo by zero");return vola_val_null();} return vola_val_i64(x%y);
        case OP_EQ: return vola_val_bool(x==y); case OP_NEQ: return vola_val_bool(x!=y);
        case OP_LT: return vola_val_bool(x<y); case OP_GT: return vola_val_bool(x>y);
        case OP_LE: return vola_val_bool(x<=y); case OP_GE: return vola_val_bool(x>=y);
        default: break;
        }
    }
    if ((a.kind==VAL_I64||a.kind==VAL_F64) && (b.kind==VAL_I64||b.kind==VAL_F64)) {
        double x = vola_val_as_number(a), y = vola_val_as_number(b);
        switch (op) {
        case OP_ADD: return vola_val_f64(x+y); case OP_SUB: return vola_val_f64(x-y);
        case OP_MUL: return vola_val_f64(x*y);
        case OP_DIV: if(y==0){vola_error(S,line,"division by zero");return vola_val_null();} return vola_val_f64(x/y);
        case OP_IDIV: if(y==0){vola_error(S,line,"integer division by zero");return vola_val_null();} return vola_val_f64(floor(x/y));
        case OP_MOD: return vola_val_f64(fmod(x,y));
        case OP_EQ: return vola_val_bool(x==y); case OP_NEQ: return vola_val_bool(x!=y);
        case OP_LT: return vola_val_bool(x<y); case OP_GT: return vola_val_bool(x>y);
        case OP_LE: return vola_val_bool(x<=y); case OP_GE: return vola_val_bool(x>=y);
        default: break;
        }
    }
    /* Equality for non-numeric types */
    if (op == OP_EQ) {
        if (a.kind != b.kind) return vola_val_bool(false);
        if (a.kind == VAL_NULL) return vola_val_bool(true);
        if (a.kind == VAL_BOOL) return vola_val_bool(a.as.bval == b.as.bval);
        if (a.kind == VAL_STRING) return vola_val_bool(a.as.str->len == b.as.str->len &&
            memcmp(a.as.str->data, b.as.str->data, a.as.str->len) == 0);
        return vola_val_bool(false);
    }
    if (op == OP_NEQ) { VolaVal eq = vm_binary(S, OP_EQ, a, b, line); return vola_val_bool(!eq.as.bval); }
    vola_error(S, line, "operands must be numbers");
    return vola_val_null();
}

int vola_vm_run(VolaState *S) {
    CallFrame *frame = &S->frames[S->frame_count - 1];

    #define READ_BYTE() (*frame->ip++)
    #define READ_U16() (frame->ip += 2, (uint16_t)(frame->ip[-2] | (frame->ip[-1] << 8)))
    #define PUSH(v) do { \
        if (S->vm_sp >= S->vm_stack + VOLA_STACK_MAX) { \
            vola_error(S, LINE(), "stack overflow"); \
            return -1; \
        } \
        *S->vm_sp++ = (v); \
    } while (0)
    #define POP()   (S->vm_sp <= S->vm_stack ? (vola_error(S, LINE(), "stack underflow"), vola_val_null()) : (*--S->vm_sp))
    #define DROP()  do { \
        if (S->vm_sp <= S->vm_stack) { \
            vola_error(S, LINE(), "stack underflow"); \
            return -1; \
        } \
        --S->vm_sp; \
    } while (0)
    #define PEEK()  (S->vm_sp[-1])
    #define PEEK2() (S->vm_sp[-2])
    #define CONST(i) (frame->chunk->constants[i])
    #define LINE() (frame->chunk->lines[frame->ip - frame->chunk->code - 1])

    for (;;) {
        if (S->has_error) return -1;
        if (S->op_limit && ++S->op_count > S->op_limit) {
            vola_error(S, 0, "execution budget exceeded (limit %llu instructions)",
                       (unsigned long long)S->op_limit);
            return -1;
        }
        uint8_t op = READ_BYTE();

        switch (op) {
        case OP_CONST: { uint16_t idx = READ_U16(); PUSH(CONST(idx)); break; }
        case OP_NULL:  PUSH(vola_val_null()); break;
        case OP_TRUE:  PUSH(vola_val_bool(true)); break;
        case OP_FALSE: PUSH(vola_val_bool(false)); break;
        case OP_POP:   DROP(); break;

        case OP_GET_LOCAL: { uint8_t slot = READ_BYTE(); PUSH(frame->slots[slot]); break; }
        case OP_SET_LOCAL: { uint8_t slot = READ_BYTE(); frame->slots[slot] = PEEK(); break; }

        case OP_GET_UPVALUE: {
            uint8_t slot = READ_BYTE();
            if (frame->closure && slot < frame->closure->n_upvalues)
                PUSH(frame->closure->upvalues[slot]);
            else
                PUSH(vola_val_null());
            break;
        }

        case OP_GET_GLOBAL: {
            uint16_t idx = READ_U16();
            if (idx >= (uint16_t)S->gval_count) {
                vola_error(S, LINE(), "undefined global %d", idx);
                return -1;
            }
            PUSH(S->gvals[idx]);
            break;
        }
        case OP_SET_GLOBAL: {
            uint16_t idx = READ_U16();
            if (idx >= (uint16_t)S->gval_count) {
                vola_error(S, LINE(), "undefined global %d", idx);
                return -1;
            }
            S->gvals[idx] = PEEK();
            break;
        }

        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD:
        case OP_EQ: case OP_NEQ: case OP_LT: case OP_GT: case OP_LE: case OP_GE: {
            VolaVal b = POP(), a = POP();
            PUSH(vm_binary(S, op, a, b, LINE()));
            break;
        }

        case OP_NEGATE: {
            VolaVal v = POP();
            if (v.kind == VAL_I64) PUSH(vola_val_i64(-v.as.ival));
            else if (v.kind == VAL_F64) PUSH(vola_val_f64(-v.as.fval));
            else if (v.kind == VAL_OBJECT && v.as.obj->type->op_neg) PUSH(v.as.obj->type->op_neg(S, 1, &v));
            else { vola_error(S, LINE(), "operand must be a number"); return -1; }
            break;
        }
        case OP_NOT: { VolaVal v = POP(); PUSH(vola_val_bool(!vola_val_truthy(v))); break; }
        case OP_BIT_NOT: {
            VolaVal v = POP();
            if (v.kind == VAL_OBJECT && v.as.obj->type->op_not) PUSH(v.as.obj->type->op_not(S, 1, &v));
            else { vola_error(S, LINE(), "'~' not defined for this type"); return -1; }
            break;
        }

        case OP_JUMP: { uint16_t off = READ_U16(); frame->ip += off; break; }
        case OP_JUMP_IF_FALSE: {
            uint16_t off = READ_U16();
            VolaVal cond = POP();
            if (!vola_val_truthy(cond)) frame->ip += off;
            break;
        }
        case OP_LOOP: { uint16_t off = READ_U16(); frame->ip -= off; break; }

        case OP_CALL: {
            uint8_t argc = READ_BYTE();
            VolaVal callee = S->vm_sp[-1 - argc];
            if (callee.kind == VAL_CFUNC) {
                VolaVal *args = S->vm_sp - argc;
                VolaVal result = callee.as.cfunc(S, argc, args);
                S->vm_sp -= argc + 1;
                PUSH(result);
            } else if (callee.kind == VAL_FN) {
                VolaFnData *fn = callee.as.fn;
                if (fn->chunk == NULL) {
                    vola_error(S, LINE(), "cannot call tree-walk function from VM");
                    return -1;
                }
                if (argc != fn->chunk->arity) {
                    vola_error(S, LINE(), "expected %d args, got %d", fn->chunk->arity, argc);
                    return -1;
                }
                if (S->frame_count >= VOLA_FRAMES_MAX) {
                    vola_error(S, LINE(), "stack overflow");
                    return -1;
                }
                CallFrame *nf = &S->frames[S->frame_count++];
                nf->closure = fn;
                nf->chunk = fn->chunk;
                nf->ip = fn->chunk->code;
                nf->slots = S->vm_sp - argc; /* args start here */
                /* Overwrite the callee slot — we don't need it on the stack */
                /* Actually, slots[-1] was the callee. Move args down by 1. */
                for (int i = 0; i < argc; i++) nf->slots[i - 1] = nf->slots[i];
                nf->slots = S->vm_sp - argc - 1;
                S->vm_sp--;
                frame = nf;
            } else {
                vola_error(S, LINE(), "not callable");
                return -1;
            }
            break;
        }

        case OP_METHOD_CALL: {
            uint16_t name_idx = READ_U16();
            uint8_t argc = READ_BYTE();
            const char *mname = CONST(name_idx).as.str->data;
            /* Stack: [obj, arg0, arg1, ...] — obj is at sp - argc - 1 */
            VolaVal obj = S->vm_sp[-1 - argc];
            if (obj.kind == VAL_OBJECT) {
                VolaObjType *t = obj.as.obj->type;
                VolaCFunc handler = NULL;
                for (int i = 0; i < t->n_methods; i++)
                    if (!strcmp(t->methods[i].name, mname)) { handler = t->methods[i].method; break; }
                if (!handler) { vola_error(S, LINE(), "'%s' has no method '%s'", t->name, mname); return -1; }
                /* argv[0]=obj, argv[1..]=args */
                VolaVal *argv = S->vm_sp - argc - 1;
                VolaVal result = handler(S, argc + 1, argv);
                S->vm_sp -= argc + 1;
                PUSH(result);
            } else if (obj.kind == VAL_MAP) {
                /* Built-in map methods */
                if (!strcmp(mname, "keys")) {
                    VolaVal list = vola_val_list_new(S);
                    vola_gc_push_temp(S, list);
                    VolaMapData *md = obj.as.map;
                    for (uint32_t mi = 0; mi < md->capacity; mi++)
                        if (md->entries[mi].occupied) vola_list_push(list, md->entries[mi].key);
                    vola_gc_pop_temps(S, 1);
                    S->vm_sp -= argc + 1;
                    PUSH(list);
                } else if (!strcmp(mname, "values")) {
                    VolaVal list = vola_val_list_new(S);
                    vola_gc_push_temp(S, list);
                    VolaMapData *md = obj.as.map;
                    for (uint32_t mi = 0; mi < md->capacity; mi++)
                        if (md->entries[mi].occupied) vola_list_push(list, md->entries[mi].value);
                    vola_gc_pop_temps(S, 1);
                    S->vm_sp -= argc + 1;
                    PUSH(list);
                } else {
                    VolaVal fn = vola_map_get(obj, mname);
                    if (fn.kind == VAL_CFUNC) {
                        VolaVal *argv = S->vm_sp - argc - 1;
                        VolaVal result = fn.as.cfunc(S, argc + 1, argv);
                        S->vm_sp -= argc + 1;
                        PUSH(result);
                    } else {
                        vola_error(S, LINE(), "map has no callable '%s'", mname);
                        return -1;
                    }
                }
            } else {
                vola_error(S, LINE(), "cannot call method on this type");
                return -1;
            }
            break;
        }

        case OP_RETURN: {
            VolaVal result = POP();
            S->frame_count--;
            if (S->frame_count == 0) {
                /* Script-level return */
                return 0;
            }
            S->vm_sp = frame->slots; /* discard frame's stack */
            PUSH(result);
            frame = &S->frames[S->frame_count - 1];
            break;
        }

        case OP_GET_FIELD: {
            uint16_t idx = READ_U16();
            const char *name = CONST(idx).as.str->data;
            VolaVal obj = POP();
            if (obj.kind == VAL_MAP) { PUSH(vola_map_get(obj, name)); }
            else if (obj.kind == VAL_LIST && !strcmp(name, "length")) { PUSH(vola_val_i64(obj.as.list->count)); }
            else if (obj.kind == VAL_STRING && !strcmp(name, "length")) { PUSH(vola_val_i64(obj.as.str->len)); }
            else if (obj.kind == VAL_BUFFER && !strcmp(name, "length")) { PUSH(vola_val_i64(obj.as.buf->count)); }
            else { vola_error(S, LINE(), "cannot access field '%s'", name); return -1; }
            break;
        }

        case OP_GET_INDEX: {
            VolaVal idx = POP(), obj = POP();
            if (obj.kind == VAL_LIST) {
                if (idx.kind != VAL_I64) { vola_error(S, LINE(), "list index must be integer"); return -1; }
                PUSH(vola_list_get(obj, (int)idx.as.ival));
            } else if (obj.kind == VAL_MAP && idx.kind == VAL_STRING) {
                PUSH(vola_map_get(obj, idx.as.str->data));
            } else if (obj.kind == VAL_BUFFER) {
                if (idx.kind != VAL_I64) { vola_error(S, LINE(), "buffer index must be integer"); return -1; }
                if (idx.as.ival < 0 || idx.as.ival >= obj.as.buf->count) { vola_error(S, LINE(), "buffer index out of range"); return -1; }
                PUSH(vola_buffer_get_idx(obj, (int)idx.as.ival));
            } else { vola_error(S, LINE(), "cannot index this value"); return -1; }
            break;
        }

        case OP_SET_INDEX: {
            VolaVal val = POP(), idx = POP(), obj = POP();
            if (obj.kind == VAL_LIST) {
                if (idx.kind != VAL_I64) { vola_error(S, LINE(), "list index must be integer"); return -1; }
                if (!vola_list_set(obj, (int)idx.as.ival, val)) {
                    vola_error(S, LINE(), "list index out of range");
                    return -1;
                }
            } else if (obj.kind == VAL_MAP && idx.kind == VAL_STRING) {
                vola_map_set(obj, S, idx.as.str->data, val);
            } else if (obj.kind == VAL_BUFFER) {
                if (idx.kind != VAL_I64) { vola_error(S, LINE(), "buffer index must be integer"); return -1; }
                if (val.kind != VAL_I64 && val.kind != VAL_F64) { vola_error(S, LINE(), "buffer element must be a number"); return -1; }
                if (!vola_buffer_set_idx(obj, (int)idx.as.ival, val)) {
                    vola_error(S, LINE(), "buffer index out of range");
                    return -1;
                }
            } else { vola_error(S, LINE(), "cannot assign to index of this value"); return -1; }
            PUSH(val);
            break;
        }

        case OP_LIST: {
            uint16_t count = READ_U16();
            VolaVal list = vola_val_list_new(S);
            vola_gc_push_temp(S, list);
            for (int i = count; i > 0; i--) vola_list_push(list, S->vm_sp[-i]);
            vola_gc_pop_temps(S, 1);
            S->vm_sp -= count;
            PUSH(list);
            break;
        }

        case OP_MAP: {
            uint16_t count = READ_U16();
            VolaVal map = vola_val_map_new(S);
            vola_gc_push_temp(S, map);
            for (int i = count; i > 0; i--) {
                VolaVal key = S->vm_sp[-i * 2];
                VolaVal val = S->vm_sp[-i * 2 + 1];
                if (key.kind == VAL_STRING) vola_map_set(map, S, key.as.str->data, val);
            }
            vola_gc_pop_temps(S, 1);
            S->vm_sp -= count * 2;
            PUSH(map);
            break;
        }

        case OP_CONCAT: {
            uint8_t count = READ_BYTE();
            size_t total = 0, cap = 256;
            char *buf = vola_alloc(S, cap);
            if (!buf) return -1;
            buf[0] = '\0';
            for (int i = count; i > 0; i--) {
                VolaVal v = S->vm_sp[-i];
                size_t pl = 0; char *ps = vola_val_to_string(S, v, &pl);
                if (!ps) { vola_free(S, buf); return -1; }
                while (total + pl + 1 > cap) {
                    cap *= 2;
                    char *nb = vola_realloc_mem(S, buf, cap);
                    if (!nb) { vola_free(S, ps); vola_free(S, buf); return -1; }
                    buf = nb;
                }
                memcpy(buf + total, ps, pl); total += pl; buf[total] = '\0';
                vola_free(S, ps);
            }
            S->vm_sp -= count;
            PUSH(vola_val_string_new(S, buf, total));
            vola_free(S, buf);
            break;
        }

        case OP_CLOSURE: {
            uint16_t idx = READ_U16();
            VolaChunk *chunk = (VolaChunk*)(intptr_t)CONST(idx).as.ival;
            int n_up = chunk->n_upvalues;
            /* Create closure */
            vola_gc_maybe_collect(S);
            VolaFnData *fn = vola_alloc(S, sizeof(VolaFnData));
            if (!fn) return -1;
            fn->chunk = chunk;
            fn->decl = NULL;
            fn->closure = NULL;
            fn->n_upvalues = n_up;
            fn->upvalues = n_up > 0 ? vola_alloc(S, sizeof(VolaVal) * n_up) : NULL;
            if (n_up > 0 && !fn->upvalues) { vola_free(S, fn); return -1; }
            gc_register(S, &fn->gc, GC_FN);
            /* Read upvalue descriptors and capture values */
            for (int i = 0; i < n_up; i++) {
                uint8_t is_local = READ_BYTE();
                uint8_t index = READ_BYTE();
                if (is_local) fn->upvalues[i] = frame->slots[index];
                else if (frame->closure) fn->upvalues[i] = frame->closure->upvalues[index];
                else fn->upvalues[i] = vola_val_null();
            }
            { VolaVal fv; fv.kind = VAL_FN; fv.as.fn = fn; PUSH(fv); }
            break;
        }

        default:
            vola_error(S, LINE(), "unknown opcode %d", op);
            return -1;
        }
    }

    #undef READ_BYTE
    #undef READ_U16
    #undef PUSH
    #undef POP
    #undef PEEK
    #undef PEEK2
    #undef CONST
    #undef LINE
}

/* ================================================================
 * Disassembler (debug tool)
 * ================================================================ */

static const char *op_name(uint8_t op) {
    static const char *names[] = {
        [OP_CONST]="CONST", [OP_NULL]="NULL", [OP_TRUE]="TRUE", [OP_FALSE]="FALSE",
        [OP_POP]="POP", [OP_GET_LOCAL]="GET_LOCAL", [OP_SET_LOCAL]="SET_LOCAL",
        [OP_GET_UPVALUE]="GET_UPVAL", [OP_GET_GLOBAL]="GET_GLOBAL", [OP_SET_GLOBAL]="SET_GLOBAL",
        [OP_ADD]="ADD", [OP_SUB]="SUB", [OP_MUL]="MUL", [OP_DIV]="DIV", [OP_IDIV]="IDIV", [OP_MOD]="MOD",
        [OP_EQ]="EQ", [OP_NEQ]="NEQ", [OP_LT]="LT", [OP_GT]="GT", [OP_LE]="LE", [OP_GE]="GE",
        [OP_NEGATE]="NEGATE", [OP_NOT]="NOT", [OP_BIT_NOT]="BIT_NOT",
        [OP_JUMP]="JUMP", [OP_JUMP_IF_FALSE]="JUMP_FALSE", [OP_LOOP]="LOOP",
        [OP_CALL]="CALL", [OP_METHOD_CALL]="METHOD", [OP_RETURN]="RETURN",
        [OP_GET_FIELD]="GET_FIELD", [OP_GET_INDEX]="GET_INDEX", [OP_SET_INDEX]="SET_INDEX",
        [OP_LIST]="LIST", [OP_MAP]="MAP", [OP_CONCAT]="CONCAT", [OP_CLOSURE]="CLOSURE",
    };
    if (op < sizeof(names)/sizeof(names[0]) && names[op]) return names[op];
    return "???";
}

/* Set to a VolaState* before disasm to show global names */
VolaState *disasm_state = NULL;

void vola_chunk_disasm(VolaChunk *c, const char *label) {
    fprintf(stderr, "== %s (arity=%d, upvalues=%d) ==\n", label, c->arity, c->n_upvalues);
    int i = 0;
    while (i < c->code_count) {
        uint8_t op = c->code[i];
        fprintf(stderr, "%04d  %-12s", i, op_name(op));
        i++;
        switch (op) {
        case OP_GET_GLOBAL: case OP_SET_GLOBAL: {
            uint16_t idx = c->code[i] | (c->code[i+1] << 8); i += 2;
            fprintf(stderr, " %d", idx);
            if (disasm_state && idx < (uint16_t)disasm_state->gval_count)
                fprintf(stderr, " (\"%s\")", disasm_state->gnames[idx]);
            break;
        }
        case OP_CONST:
        case OP_GET_FIELD: case OP_LIST: case OP_MAP: case OP_CLOSURE: {
            uint16_t idx = c->code[i] | (c->code[i+1] << 8); i += 2;
            fprintf(stderr, " %d", idx);
            if (idx < (uint16_t)c->const_count) {
                VolaVal v = c->constants[idx];
                if (v.kind == VAL_STRING) fprintf(stderr, " (\"%s\")", v.as.str->data);
                else if (v.kind == VAL_I64) fprintf(stderr, " (%" PRId64 ")", v.as.ival);
                else if (v.kind == VAL_F64) fprintf(stderr, " (%g)", v.as.fval);
            }
            break;
        }
        case OP_GET_LOCAL: case OP_SET_LOCAL: case OP_GET_UPVALUE:
        case OP_CALL: case OP_CONCAT:
            fprintf(stderr, " %d", c->code[i]); i++; break;
        case OP_JUMP: case OP_JUMP_IF_FALSE: {
            uint16_t off = c->code[i] | (c->code[i+1] << 8); i += 2;
            fprintf(stderr, " +%d -> %d", off, i + off); break;
        }
        case OP_LOOP: {
            uint16_t off = c->code[i] | (c->code[i+1] << 8); i += 2;
            fprintf(stderr, " -%d -> %d", off, i - off); break;
        }
        case OP_METHOD_CALL: {
            uint16_t idx = c->code[i] | (c->code[i+1] << 8); i += 2;
            uint8_t argc = c->code[i]; i++;
            fprintf(stderr, " %d argc=%d", idx, argc);
            if (idx < (uint16_t)c->const_count && c->constants[idx].kind == VAL_STRING)
                fprintf(stderr, " (\"%s\")", c->constants[idx].as.str->data);
            break;
        }
        default: break;
        }
        fprintf(stderr, "\n");
    }
}

/* ================================================================
 * Public API
 * ================================================================ */

VolaState *vola_create(const VolaAllocator *allocator) {
    VolaAllocator a = allocator ? *allocator : default_allocator();
    if (!a.malloc_fn || !a.realloc_fn || !a.free_fn) return NULL;

    VolaState *S = a.malloc_fn(a.userdata, sizeof(VolaState));
    if (!S) return NULL;
    memset(S, 0, sizeof(VolaState));
    S->allocator = a;
    vola_arena_init(&S->arena, S);
    S->gc_threshold = 256;
    S->vm_sp = S->vm_stack;
    S->global = vola_scope_new(S, NULL, 64);


    vola_register(S, "print", bi_print);
    vola_register(S, "len", bi_len);
    vola_register(S, "push", bi_push);
    vola_register(S, "type", bi_type);
    vola_register(S, "pmap", bi_pmap);
    vola_register(S, "bmap", bi_bmap);
    vola_register(S, "f64buf", bi_f64buf);
    vola_register(S, "f32buf", bi_f32buf);
    vola_register(S, "i32buf", bi_i32buf);
    vola_register(S, "i64buf", bi_i64buf);

    vola_register(S, "exp", bi_exp); vola_register(S, "log", bi_log);
    vola_register(S, "log2", bi_log2); vola_register(S, "log10", bi_log10);
    vola_register(S, "sqrt", bi_sqrt); vola_register(S, "cbrt", bi_cbrt);
    vola_register(S, "sin", bi_sin); vola_register(S, "cos", bi_cos);
    vola_register(S, "tan", bi_tan); vola_register(S, "asin", bi_asin);
    vola_register(S, "acos", bi_acos); vola_register(S, "atan", bi_atan);
    vola_register(S, "atan2", bi_atan2); vola_register(S, "pow", bi_pow);
    vola_register(S, "fabs", bi_fabs); vola_register(S, "fmin", bi_fmin);
    vola_register(S, "fmax", bi_fmax); vola_register(S, "floor", bi_floor);
    vola_register(S, "ceil", bi_ceil); vola_register(S, "round", bi_round);

    vola_set_global(S, "PI", vola_f64(3.14159265358979323846));
    vola_set_global(S, "E",  vola_f64(2.71828182845904523536));
    return S;
}

void vola_destroy(VolaState *S) {
    if (!S) return;
    VolaAllocator a = S->allocator;
    for (int i = 0; i < S->jit_count; i++) {
        if (S->jit_entries[i].dl_handle) {
#ifdef _WIN32
            FreeLibrary((HMODULE)S->jit_entries[i].dl_handle);
#else
            dlclose(S->jit_entries[i].dl_handle);
#endif
        }
        vola_free(S, S->jit_entries[i].name);
        vola_free(S, S->jit_entries[i].source_text);
    }
    vola_free(S, S->jit_entries);
    for (int i = 0; i < S->jit_extern_count; i++)
        vola_free(S, S->jit_externs[i].name);
    vola_free(S, S->jit_externs);
    vola_free(S, S->cache_dir);
    vola_free(S, S->jit_compiler);
    vola_free(S, S->gc_temps);
    vola_free(S, S->intern);
    for (int i = 0; i < S->gval_count; i++) vola_free(S, S->gnames[i]);
    vola_free(S, S->gvals); vola_free(S, S->gnames);
    /* Free all GC objects */
    VolaGcObj *obj = S->gc_all;
    while (obj) { VolaGcObj *next = obj->gc_next; gc_free_obj(S, obj); obj = next; }
    vola_arena_free(&S->arena);
    a.free_fn(a.userdata, S);
}

int vola_exec(VolaState *S, const char *source) {
    S->has_error = false;
    S->op_count = 0;   /* budget applies per exec call */
    vola_arena_free(&S->arena); vola_arena_init(&S->arena, S);
    VolaNode *ast = vola_parse(S, source);
    if (!ast || S->has_error) return -1;

    /* Compile to bytecode */
    VolaChunk *chunk = vola_compile(S, ast, source);
    if (!chunk || S->has_error) { if (chunk) vola_chunk_free(chunk); return -1; }

    /* Set up VM */
    S->vm_sp = S->vm_stack;
    S->frame_count = 0;
    CallFrame *f = &S->frames[S->frame_count++];
    f->closure = NULL;
    f->chunk = chunk;
    f->ip = chunk->code;
    f->slots = S->vm_stack;

    int result = vola_vm_run(S);
    vola_chunk_free(chunk);
    return result;
}

int vola_exec_file(VolaState *S, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { vola_error(S, 0, "cannot open '%s'", path); return -1; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = vola_alloc(S, (size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t nr = fread(buf, 1, sz, f); buf[nr] = '\0'; fclose(f);
    int r = vola_exec(S, buf); vola_free(S, buf); return r;
}

const char *vola_get_error(VolaState *S) { return S->has_error ? S->error_buf : NULL; }

void vola_register(VolaState *S, const char *name, VolaCFunc fn) {
    VolaVal v = { .kind = VAL_CFUNC, .as.cfunc = fn };
    int idx = gval_ensure(S, name);
    if (idx < 0) return;
    S->gvals[idx] = v;
}

static bool is_jit_extern_name(const char *name) {
    if (!name || !*name) return false;
    if (!(isalpha((unsigned char)name[0]) || name[0] == '_')) return false;
    for (const char *p = name + 1; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) return false;
    }
    return true;
}

void vola_register_jit(VolaState *S, const char *name, VolaCFunc interp_fn,
                      void *jit_fn, VolaTypeTag ret_type, int param_count,
                      const VolaTypeTag *param_types) {
    int ext_idx = -1;
    for (int i = 0; i < S->jit_extern_count; i++) {
        if (!strcmp(S->jit_externs[i].name, name)) {
            ext_idx = i;
            break;
        }
    }

    if (param_count < 0) {
        vola_error(S, 0, "vola_register_jit: param_count must be non-negative");
        return;
    }
    if (param_count > 16) {
        vola_error(S, 0, "vola_register_jit: max 16 parameters supported");
        return;
    }
    if (jit_fn && !is_jit_extern_name(name)) {
        vola_error(S, 0, "vola_register_jit: JIT extern name must be a C identifier");
        return;
    }
    if (jit_fn && param_count > 0 && !param_types) {
        vola_error(S, 0, "vola_register_jit: param_types must be provided");
        return;
    }

    /* Register for interpreter */
    vola_register(S, name, interp_fn);

    /* NULL jit_fn means interpreter-only registration; drop any old JIT extern. */
    if (!jit_fn) {
        if (ext_idx >= 0) {
            vola_free(S, S->jit_externs[ext_idx].name);
            for (int i = ext_idx + 1; i < S->jit_extern_count; i++)
                S->jit_externs[i - 1] = S->jit_externs[i];
            S->jit_extern_count--;
        }
        return;
    }

    VolaJitExternFn *ext = NULL;
    if (ext_idx >= 0) {
        ext = &S->jit_externs[ext_idx];
    } else {
        if (S->jit_extern_count >= S->jit_extern_cap) {
            S->jit_extern_cap = S->jit_extern_cap < 4 ? 4 : S->jit_extern_cap * 2;
            VolaJitExternFn *externs = vola_realloc_mem(S, S->jit_externs, sizeof(VolaJitExternFn) * S->jit_extern_cap);
            if (!externs) return;
            S->jit_externs = externs;
        }
        ext = &S->jit_externs[S->jit_extern_count++];
        ext->name = vola_strdup_mem(S, name);
        if (!ext->name) { S->jit_extern_count--; return; }
    }

    ext->fn_ptr = jit_fn;
    ext->ret_type = ret_type;
    ext->param_count = param_count;
    for (int i = 0; i < ext->param_count; i++)
        ext->param_types[i] = param_types[i];
}

VolaVal vola_get_global(VolaState *S, const char *name) {
    int idx = gval_find(S, name);
    return idx >= 0 ? S->gvals[idx] : vola_val_null();
}

void vola_set_global(VolaState *S, const char *name, VolaVal val) {
    int idx = gval_ensure(S, name);
    if (idx < 0) return;
    S->gvals[idx] = val;
}

VolaVal vola_get_path(VolaState *S, const char *path) {
    if (!path || !*path) return vola_val_null();

    const char *seg = path;
    const char *dot = strchr(seg, '.');
    size_t len = dot ? (size_t)(dot - seg) : strlen(seg);
    if (len == 0) return vola_val_null();

    int idx = gval_find_len(S, seg, len);
    if (idx < 0) return vola_val_null();
    VolaVal cur = S->gvals[idx];

    while (dot) {
        seg = dot + 1;
        dot = strchr(seg, '.');
        len = dot ? (size_t)(dot - seg) : strlen(seg);
        if (len == 0 || cur.kind != VAL_MAP) return vola_val_null();
        cur = vola_map_get_len(cur, seg, len);
    }

    return cur;
}

/* Public value constructors */
VolaVal vola_null(void) { return vola_val_null(); }
VolaVal vola_bool(bool b) { return vola_val_bool(b); }
VolaVal vola_i64(int64_t v) { return vola_val_i64(v); }
VolaVal vola_f64(double v) { return vola_val_f64(v); }
VolaVal vola_string(VolaState *S, const char *s, size_t len) { return vola_val_string_new(S, s, len); }
VolaVal vola_list_new(VolaState *S) { return vola_val_list_new(S); }
VolaVal vola_map_new(VolaState *S) { return vola_val_map_new(S); }

VolaVal vola_buffer_new(VolaState *S, VolaTypeTag elem_type, int len) { return vola_val_buffer_new(S, elem_type, len); }
bool vola_is_buffer(VolaVal v) { return v.kind == VAL_BUFFER; }
void *vola_buffer_ptr(VolaVal v) { return v.kind == VAL_BUFFER ? v.as.buf->data : NULL; }
int vola_buffer_len(VolaVal v) { return v.kind == VAL_BUFFER ? v.as.buf->count : 0; }
VolaTypeTag vola_buffer_elem_type(VolaVal v) { return v.kind == VAL_BUFFER ? v.as.buf->elem_type : VOLA_TYPE_VOID; }

VolaVal vola_set_error(VolaState *S, const char *fmt, ...) {
    if (!S->has_error) {
        S->has_error = true;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(S->error_buf, sizeof(S->error_buf), fmt, ap);
        va_end(ap);
    }
    return vola_val_null();
}

bool vola_is_null(VolaVal v)   { return v.kind == VAL_NULL; }
bool vola_is_bool(VolaVal v)   { return v.kind == VAL_BOOL; }
bool vola_is_i64(VolaVal v)    { return v.kind == VAL_I64; }
bool vola_is_f64(VolaVal v)    { return v.kind == VAL_F64; }
bool vola_is_string(VolaVal v) { return v.kind == VAL_STRING; }
bool vola_is_list(VolaVal v)   { return v.kind == VAL_LIST; }
bool vola_is_map(VolaVal v)    { return v.kind == VAL_MAP; }
bool vola_is_object(VolaVal v) { return v.kind == VAL_OBJECT; }
bool vola_is_object_type(VolaVal v, VolaObjType *type) { return v.kind == VAL_OBJECT && v.as.obj->type == type; }
void *vola_object_data(VolaVal v) { return v.kind == VAL_OBJECT ? v.as.obj->data : NULL; }
VolaObjType *vola_object_type(VolaVal v) { return v.kind == VAL_OBJECT ? v.as.obj->type : NULL; }
VolaVal vola_object(VolaState *S, VolaObjType *type, void *data) { return vola_val_object_new(S, type, data); }
bool vola_as_bool(VolaVal v)   { return v.kind == VAL_BOOL ? v.as.bval : false; }
int64_t vola_as_i64(VolaVal v) { return v.kind == VAL_I64 ? v.as.ival : 0; }
double vola_as_f64(VolaVal v)  { return v.kind == VAL_F64 ? v.as.fval : 0.0; }
double vola_as_number(VolaVal v) { return vola_val_as_number(v); }
const char *vola_as_string(VolaVal v, size_t *len_out) {
    if (v.kind != VAL_STRING) return NULL;
    if (len_out) *len_out = v.as.str->len;
    return v.as.str->data;
}

/* @jit public API */
int vola_jit_register(VolaState *S, const char *name, const char *src, uint32_t len) {
    if (!name) { vola_error(S, 0, "@jit functions must have a name"); return -1; }
    if (S->jit_count >= S->jit_cap) {
        S->jit_cap = S->jit_cap < 4 ? 4 : S->jit_cap * 2;
        VolaJitEntry *entries = vola_realloc_mem(S, S->jit_entries, sizeof(VolaJitEntry) * S->jit_cap);
        if (!entries) return -1;
        S->jit_entries = entries;
    }
    VolaJitEntry *e = &S->jit_entries[S->jit_count++];
    e->name = vola_strdup_mem(S, name);
    e->source_text = vola_alloc(S, len + 1);
    if (!e->name || !e->source_text) { S->jit_count--; vola_free(S, e->name); vola_free(S, e->source_text); return -1; }
    memcpy(e->source_text, src, len);
    e->source_text[len] = '\0';
    e->dl_handle = NULL; e->fn_ptr = NULL; e->hash = 0;
    return 0;
}

int vola_compile_jit(VolaState *S) {
    S->has_error = false;
    for (int i = 0; i < S->jit_count; i++) {
        if (S->jit_entries[i].fn_ptr) continue;
        if (vola_jit_compile_one(S, S->jit_entries[i].name, true) != 0) return -1;
    }
    return 0;
}

int vola_jit_precompile(VolaState *S) {
    S->has_error = false;
    for (int i = 0; i < S->jit_count; i++) {
        if (S->jit_entries[i].fn_ptr) continue;   /* already compiled+loaded */
        if (vola_jit_compile_one(S, S->jit_entries[i].name, false) != 0) return -1;
    }
    return 0;
}

void *vola_get_jit_fn(VolaState *S, const char *name) {
    for (int i = 0; i < S->jit_count; i++)
        if (strcmp(S->jit_entries[i].name, name) == 0) return S->jit_entries[i].fn_ptr;
    return NULL;
}

void vola_set_cache_dir(VolaState *S, const char *dir) {
    vola_free(S, S->cache_dir);
    S->cache_dir = dir ? vola_strdup_mem(S, dir) : NULL;
}

void vola_set_jit_compiler(VolaState *S, const char *command) {
    vola_free(S, S->jit_compiler);
    S->jit_compiler = command ? vola_strdup_mem(S, command) : NULL;
}

void vola_set_op_limit(VolaState *S, uint64_t max_ops) {
    S->op_limit = max_ops;
}
