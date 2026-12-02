#include "checker/checker.h"
#include "basic.h"
#include "compiler.h"
#include "contract.h"
#include "node.h"

Const_Value get_platform(Compiler *c, Type *type) {
    Const_Value platform = get_const_definition_value(c, c->builtin_module, sv_from_cstr("Platform"), NULL);
    assert(platform.kind == CONST_VALUE_TYPE);

    Type platform_type = platform.as.type;
    assert(platform_type.is_meta);
    platform_type.is_meta = false;
    assert(platform_type.kind == TYPE_ENUM);

    if (type) {
        *type = platform_type;
    }

#ifdef PLATFORM_X86_64_LINUX
    return const_value_u64(CONTRACT_PLATFORM_LINUX);
#endif // PLATFORM_X86_64_LINUX

#ifdef PLATFORM_ARM64_MACOS
    return const_value_u64(CONTRACT_PLATFORM_MACOS);
#endif // PLATFORM_ARM64_MACOS

#ifdef PLATFORM_X86_64_WINDOWS
    return const_value_u64(CONTRACT_PLATFORM_WINDOWS);
#endif // PLATFORM_X86_64_WINDOWS

    unreachable();
}

Const_Value get_const_definition_value(Compiler *c, Module *m, SV name, Type *type) {
    Node_Atom *atom = module_globals_find(c, m, name);
    assert(atom);
    assert(atom->definition_spec->is_const);
    check_stmt(c, (Node *) atom->definition_spec->definition_node);

    if (type) {
        *type = atom->node.type;
    }
    return atom->definition_spec->const_value;
}

static u64 ht_hasheq_method_spec(const void *va, const void *vb, size_t n) {
    unused(n);

    const Method_Spec a = *(const Method_Spec *) va;
    if (vb) {
        const Method_Spec b = *(const Method_Spec *) vb;
        return a.uid == b.uid && sv_eq(a.name, b.name);
    }

    const u64 receiver_hash = ht_hasheq_bytes(&a.uid, NULL, sizeof(a.uid));
    const u64 name_hash = ht_hasheq_bytes(a.name.data, NULL, a.name.count);
    return ht_hash_combine(receiver_hash, name_hash);
}

void check_nodes(Compiler *c) {
    assert(c->parser);
    assert(c->modules);
    assert(c->main_module);
    assert(c->builtin_module);

    c->methods_table.hasheq = ht_hasheq_method_spec;

    // The type of the 'main' function
    {
        Type_Fn *fn_spec = arena_alloc(&default_arena, sizeof(*fn_spec));

        const Type void_type = {.kind = TYPE_VOID};
        fn_spec->return_type = arena_clone(&default_arena, &void_type, sizeof(void_type));

        c->main_fn_type = (Type) {
            .kind = TYPE_FN,
            .spec.fn = fn_spec,
        };
    }

    // []u8
    {
        const Type char_type = {.kind = TYPE_U8};
        c->u8_slice_type = (Type) {
            .kind = TYPE_SLICE,
            .spec.slice.element = arena_clone(&default_arena, &char_type, sizeof(char_type)),
        };
    }

    for (Module *m = c->modules->head; m; m = m->next) {
        define_orderless_nodes_of_module(c, m, NULL);
    }

    Const_Value value;

    // Format
    {
        value = get_const_definition_value(c, c->fmt_module, SV_Lit("Format"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->format_type = type_without_meta(value.as.type);
    }

    // Interpolation
    {
        value = get_const_definition_value(c, c->fmt_module, SV_Lit("Interpolation"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->interpolation_type = type_without_meta(value.as.type);
    }

    // Hasher
    {
        value = get_const_definition_value(c, c->hash_module, SV_Lit("Hasher"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->hasher_type = type_without_meta(value.as.type);
    }

    // Panic
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Panic"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);

        const Type panic = type_without_meta(value.as.type);
        assert(panic.kind == TYPE_ENUM);
        assert(panic.spec.enumm.definition->values_count == 11);
    }

    // Type info
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Type_Info"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->type_info_type = type_without_meta(value.as.type);

        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Type"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->type_info_pointer_type = type_without_meta(value.as.type);

        assert(c->type_info_pointer_type.kind == TYPE_STRUCT);
        const Type_Struct *type_info_structure = c->type_info_pointer_type.spec.structt;

        assert(type_info_structure->fields_count == 5);
        const Type *type_info_variant = &type_info_structure->fields[3].type;

        assert(type_info_variant->kind == TYPE_UNION);
        c->type_info_variants_union = type_info_variant->spec.unionn;
        assert(c->type_info_variants_union->variants_count == 17);

        static_assert(COUNT_TYPES == 33, "");
        c->type_info_variants[TYPE_BOOL] = CONTRACT_TYPE_INFO_BOOLEAN;
        c->type_info_variants[TYPE_RUNE] = CONTRACT_TYPE_INFO_RUNE;

        c->type_info_variants[TYPE_S8] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_S16] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_S32] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_S64] = CONTRACT_TYPE_INFO_INTEGER;

        c->type_info_variants[TYPE_U8] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_U16] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_U32] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_U64] = CONTRACT_TYPE_INFO_INTEGER;

        c->type_info_variants[TYPE_F32] = CONTRACT_TYPE_INFO_FLOAT;
        c->type_info_variants[TYPE_F64] = CONTRACT_TYPE_INFO_FLOAT;

        c->type_info_variants[TYPE_INT] = CONTRACT_TYPE_INFO_INTEGER;
        c->type_info_variants[TYPE_FLOAT] = CONTRACT_TYPE_INFO_FLOAT;
        c->type_info_variants[TYPE_RAWPTR] = CONTRACT_TYPE_INFO_POINTER;

        c->type_info_variants[TYPE_FN] = CONTRACT_TYPE_INFO_FUNCTION;
        c->type_info_variants[TYPE_ENUM] = CONTRACT_TYPE_INFO_ENUMERATION;
        c->type_info_variants[TYPE_TRAIT] = CONTRACT_TYPE_INFO_TRAIT;
        c->type_info_variants[TYPE_UNION] = CONTRACT_TYPE_INFO_UNION;
        c->type_info_variants[TYPE_STRUCT] = CONTRACT_TYPE_INFO_STRUCTURE;

        c->type_info_variants[TYPE_ARRAY] = CONTRACT_TYPE_INFO_ARRAY;
        c->type_info_variants[TYPE_DYNAMIC_ARRAY] = CONTRACT_TYPE_INFO_DYNAMIC_ARRAY;

        c->type_info_variants[TYPE_MAP] = CONTRACT_TYPE_INFO_MAP;

        c->type_info_variants[TYPE_SLICE] = CONTRACT_TYPE_INFO_SLICE;
        c->type_info_variants[TYPE_VECTOR] = CONTRACT_TYPE_INFO_VECTOR;

        c->type_info_variants[TYPE_ERROR] = CONTRACT_TYPE_INFO_ERROR;
        c->type_info_variants[TYPE_STRING] = CONTRACT_TYPE_INFO_STRING;
    }

    // Comparisons
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Ordering"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->ordering_type = type_without_meta(value.as.type);

        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Equivalence"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->equivalence_type = type_without_meta(value.as.type);
    }

    // Source code location
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Source_Code_Location"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->source_code_location_type = type_without_meta(value.as.type);
    }

    // Allocator
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("Allocator"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->allocator_type = type_without_meta(value.as.type);
    }

    // Define the methods
    define_orderless_methods(c, 0);

    // Check the nodes
    for (Module *m = c->modules->head; m; m = m->next) {
        for (Node *it = m->nodes.head; it; it = it->next) {
            check_stmt(c, it);
        }
    }

    get_main(c);

    // Interpolation Marker. Needed for optimization.
    {
        value = get_const_definition_value(c, c->fmt_module, SV_Lit("Interpolation_Marker"), NULL);
        assert(value.kind == CONST_VALUE_TYPE);
        c->interpolation_marker_type = type_without_meta(value.as.type);
    }

    // The 'error_enums' variable
    {
        c->error_enums_var = module_globals_find(c, c->fmt_module, SV_Lit("error_enums"));
        assert(c->error_enums_var);
    }

    // builtin.runtime_panic()
    {
        value = get_const_definition_value(c, c->builtin_module, SV_Lit("runtime_panic"), NULL);
        assert(value.kind == CONST_VALUE_FN);
        c->builtin__runtime_panic = value.as.fn;
    }

    // hash.Hasher.*
    {
        Method_Spec spec = {0};
        assert(get_method_spec(c, NULL, c->hasher_type, (SV) {0}, &spec, NULL));

        spec.name = SV_Lit("bytes");
        c->hash__Hasher__bytes = get_method(c, spec, c->builtin_module);
        assert(c->hash__Hasher__bytes);

        spec.name = SV_Lit("float32");
        c->hash__Hasher__float32 = get_method(c, spec, c->builtin_module);
        assert(c->hash__Hasher__float32);

        spec.name = SV_Lit("float64");
        c->hash__Hasher__float64 = get_method(c, spec, c->builtin_module);
        assert(c->hash__Hasher__float64);

        spec.name = SV_Lit("finish");
        c->hash__Hasher__finish = get_method(c, spec, c->builtin_module);
        assert(c->hash__Hasher__finish);
    }

    // C.memcmp
    {
        value = get_const_definition_value(c, c->C_module, SV_Lit("memcmp"), NULL);
        assert(value.kind == CONST_VALUE_FN);
        c->C__memcmp = value.as.fn;
    }
}
