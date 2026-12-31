// State shared between the codegen workers, and the per-worker LLVM caches.
//
// Every LLVM handle belongs to one LLVMContext, so none of them may be cached on the AST. Each worker
// keeps its own maps, keyed by the address of the AST object. What *is* shared between workers is only
// the symbol names, and the queue of functions which still need a body.
#include "compiler.h"

LLVMValueRef cg_get(Compiler *c, const void *key) {
    LLVMValueRef *p = ht_get(&c->llvm_values, key);
    return p ? *p : NULL;
}

void cg_set(Compiler *c, const void *key, LLVMValueRef value) {
    ht_set(&c->llvm_values, key, value);
}

LLVMMetadataRef cg_get_debug(Compiler *c, const void *key) {
    LLVMMetadataRef *p = ht_get(&c->llvm_debug_types, key);
    return p ? *p : NULL;
}

void cg_set_debug(Compiler *c, const void *key, LLVMMetadataRef value) {
    ht_set(&c->llvm_debug_types, key, value);
}

// Must be called with `s->lock` held. `exact` is for names chosen by the user, which cannot be changed
static const char *unique_name(Codegen_Shared *s, const char *base, bool exact) {
    if (!s->names.hasheq) {
        s->names.hasheq = ht_hasheq_cstr;
    }

    const char *name = arena_sprintf(&s->arena, "%s", base);
    while (!exact && ht_get(&s->names, name)) {
        arena_reset(&s->arena, name);
        name = arena_sprintf(&s->arena, "%s.%zu", base, ++s->names_iota);
    }

    ht_set(&s->names, name, true);
    return name;
}

// Get the program wide symbol name of `key`. Exactly one caller is told that it is the owner, and has to
// define (or queue the definition of) the symbol. Everybody else only declares it
const char *shared_symbol(Compiler *c, const void *key, const char *base, bool exact, bool *owner) {
    Codegen_Shared *s = c->shared;
    mutex_lock(&s->lock);

    const char **p = ht_get(&s->symbols, key);
    const char  *name = p ? *p : NULL;
    *owner = !name;
    if (!name) {
        name = unique_name(s, base, exact);
        ht_set(&s->symbols, key, name);
    }

    mutex_unlock(&s->lock);
    return name;
}

// Same as `shared_symbol()`, but keyed on the structure of a type
const char *shared_type_info_symbol(Compiler *c, Type type, bool *owner) {
    Codegen_Shared *s = c->shared;
    mutex_lock(&s->lock);

    if (!s->type_infos.hasheq) {
        s->type_infos.hasheq = ht_hasheq_type;
    }

    const char **p = ht_get(&s->type_infos, type);
    const char  *name = p ? *p : NULL;
    *owner = !name;
    if (!name) {
        name = unique_name(s, "__glos.type_info", false);
        ht_set(&s->type_infos, type, name);
    }

    mutex_unlock(&s->lock);
    return name;
}

LLVMValueRef declare_shared_global(Compiler *c, const char *name, bool is_thread_local) {
    LLVMValueRef global = LLVMGetNamedGlobal(c->llvm_module, name);
    if (!global) {
        // Only the address matters for a declaration, every access states its own type
        global = LLVMAddGlobal(c->llvm_module, LLVMInt8TypeInContext(c->llvm_context), name);
        if (is_thread_local) {
            LLVMSetThreadLocal(global, true);
        }
    }
    return global;
}

// Turn a module private global into one which the other modules can refer to
void publish_shared_global(LLVMValueRef global, const char *name) {
    LLVMSetValueName2(global, name, strlen(name));
    LLVMSetLinkage(global, LLVMExternalLinkage);
    LLVMSetVisibility(global, LLVMHiddenVisibility);
}

void queue_push(Codegen_Shared *s, Node_Fn *fn) {
    mutex_lock(&s->lock);
    da_push(&s->queue, fn);
    s->pending++;
    cond_signal(&s->changed);
    mutex_unlock(&s->lock);
}

// Blocks until there is a function to compile. Returns false once there can never be another one
bool queue_pop(Codegen_Shared *s, Node_Fn **fn) {
    mutex_lock(&s->lock);
    while (s->head == s->queue.count && s->pending) {
        cond_wait(&s->changed, &s->lock);
    }

    const bool ok = s->head < s->queue.count;
    if (ok) {
        *fn = s->queue.data[s->head++];
    }

    mutex_unlock(&s->lock);
    return ok;
}

void queue_done(Codegen_Shared *s) {
    mutex_lock(&s->lock);
    assert(s->pending);
    if (--s->pending == 0) {
        cond_broadcast(&s->changed);
    }
    mutex_unlock(&s->lock);
}
