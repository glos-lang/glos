#include "../dwarf.h"
#include "compiler.h"

static_assert(COUNT_TYPES == 32, "");
// Sizes and offsets live in the AST, which all the codegen threads share. They are written exactly once
static Mutex layout_lock = MUTEX_INIT;

static LLVMTypeRef cached_type(Compiler *c, const void *key) {
    LLVMTypeRef *p = ht_get(&c->llvm_types, key);
    return p ? *p : NULL;
}

LLVMTypeRef compile_type(Compiler *c, const Type *type) {
    if (!type) {
        return NULL;
    }

    assert(type->kind != TYPE_MODULE);
    assert(type->kind != TYPE_UNKNOWN_ENUM);
    assert(type->kind != TYPE_UNKNOWN_COMPOUND);

    // NOTE: Do not use `type*` functions because this function should not care whether a type is a metatype or not.
    if (type->ref) {
        return LLVMPointerTypeInContext(c->llvm_context, 0);
    }

    LLVMTypeRef result = NULL;

    switch (type->kind) {
    case TYPE_VOID:
        result = LLVMVoidTypeInContext(c->llvm_context);
        break;

    case TYPE_BOOL:
        result = LLVMInt1TypeInContext(c->llvm_context);
        break;

    case TYPE_S8:
    case TYPE_U8:
        result = LLVMInt8TypeInContext(c->llvm_context);
        break;

    case TYPE_RUNE:
        result = LLVMInt32TypeInContext(c->llvm_context);
        break;

    case TYPE_S16:
    case TYPE_U16:
        result = LLVMInt16TypeInContext(c->llvm_context);
        break;

    case TYPE_S32:
    case TYPE_U32:
        result = LLVMInt32TypeInContext(c->llvm_context);
        break;

    case TYPE_S64:
    case TYPE_U64:
    case TYPE_INT:
    case TYPE_ERROR:
        result = LLVMInt64TypeInContext(c->llvm_context);
        break;

    case TYPE_F32:
        result = LLVMFloatTypeInContext(c->llvm_context);
        break;

    case TYPE_F64:
    case TYPE_FLOAT:
        result = LLVMDoubleTypeInContext(c->llvm_context);
        break;

    case TYPE_RAWPTR:
    case TYPE_FN:
        result = LLVMPointerTypeInContext(c->llvm_context, 0);
        break;

    case TYPE_ENUM: {
        Type stub = {.kind = type->spec.enumm.underlying};
        result = compile_type(c, &stub);
    } break;

    case TYPE_TRAIT:
        result = c->llvm_trait_type;
        break;

    case TYPE_UNION: {
        Type_Union *spec = type->spec.unionn;
        result = cached_type(c, spec);
        if (result) {
            break;
        }

        size_t *sizes = arena_alloc(&temp_arena, spec->variants_count * sizeof(*sizes));
        size_t *aligns = arena_alloc(&temp_arena, spec->variants_count * sizeof(*aligns));
        size_t  size_max = 0;
        size_t  align_max = 0;
        for (size_t i = 0; i < spec->variants_count; i++) {
            const LLVMTypeRef it = compile_type(c, &spec->variants[i].type);
            sizes[i] = LLVMABISizeOfType(c->llvm_target_data, it);
            aligns[i] = LLVMABIAlignmentOfType(c->llvm_target_data, it);
            size_max = max(size_max, sizes[i]);
            align_max = max(align_max, aligns[i]);
        }

        mutex_lock(&layout_lock);
        if (!spec->laid_out) {
            for (size_t i = 0; i < spec->variants_count; i++) {
                spec->variants[i].size = sizes[i];
                spec->variants[i].align = aligns[i];
            }
            spec->variants_size_max = size_max;
            spec->variants_align_max = align_max;
            spec->laid_out = true;
        }
        mutex_unlock(&layout_lock);
        arena_reset(&temp_arena, sizes);

        if (spec->definition->is_c_union) {
            if (size_max) {
                result = LLVMArrayType(LLVMInt8TypeInContext(c->llvm_context), size_max);
            } else {
                result = LLVMStructTypeInContext(c->llvm_context, NULL, 0, false);
            }
        } else {
            LLVMTypeRef fields[] = {
                LLVMInt64TypeInContext(c->llvm_context),
                LLVMArrayType(LLVMInt8TypeInContext(c->llvm_context), size_max),
            };

            result = LLVMStructTypeInContext(c->llvm_context, fields, len(fields), false);
        }
        ht_set(&c->llvm_types, spec, result);
    } break;

    case TYPE_STRUCT: {
        assert(type->spec.structt);

        Type_Struct *spec = type->spec.structt;
        result = cached_type(c, spec);
        if (result) {
            break;
        }

        LLVMTypeRef *fields = arena_alloc(&temp_arena, spec->fields_count * sizeof(*fields));
        size_t      *sizes = arena_alloc(&temp_arena, spec->fields_count * sizeof(*sizes));
        for (size_t i = 0; i < spec->fields_count; i++) {
            Type_Struct_Field *it = &spec->fields[i];
            sizes[i] = compile_sizeof(c, &it->type);
            fields[i] = compile_type(c, &it->type);
        }

        result = LLVMStructTypeInContext(c->llvm_context, fields, spec->fields_count, false);

        mutex_lock(&layout_lock);
        if (!spec->laid_out) {
            for (size_t i = 0; i < spec->fields_count; i++) {
                spec->fields[i].size = sizes[i];
                spec->fields[i].offset = LLVMOffsetOfElement(c->llvm_target_data, result, i);
            }
            spec->laid_out = true;
        }
        mutex_unlock(&layout_lock);

        arena_reset(&temp_arena, fields);
        ht_set(&c->llvm_types, spec, result);
    } break;

    case TYPE_ARRAY:
        result = LLVMArrayType(compile_type(c, type->spec.array.element), type->spec.array.count);
        break;

    case TYPE_DYNAMIC_ARRAY:
    case TYPE_MAP:
        result = c->llvm_dynamic_array_or_map_type;
        break;

    case TYPE_SLICE:
    case TYPE_STRING:
        result = c->llvm_slice_type;
        break;

    case TYPE_POLYMORPH:
        unreachable();

    case TYPE_GROUP: {
        Type_Group  *spec = (Type_Group *) &type->spec.group; // Only the layout is written
        LLVMTypeRef *fields = arena_alloc(&temp_arena, spec->count * sizeof(*fields));
        for (size_t i = 0; i < spec->count; i++) {
            fields[i] = compile_type(c, &spec->data[i]);
        }
        result = LLVMStructTypeInContext(c->llvm_context, fields, spec->count, false);
        arena_reset(&temp_arena, fields);

        mutex_lock(&layout_lock);
        if (!spec->offsets) {
            size_t *offsets = arena_alloc(&default_arena, spec->count * sizeof(*offsets));
            for (size_t i = 0; i < spec->count; i++) {
                offsets[i] = LLVMOffsetOfElement(c->llvm_target_data, result, i);
            }
            spec->offsets = offsets;
        }
        mutex_unlock(&layout_lock);
    } break;

    default:
        unreachable();
        break;
    }

    return result;
}

LLVMTypeRef compile_fn_type(Compiler *c, Type type, ABI *abi) {
    assert(!type.ref && type.kind == TYPE_FN);
    Type_Fn *spec = type.spec.fn;

    const void *checkpoint = arena_alloc(&temp_arena, 0);

    abi_set_return_type(c, abi, spec->return_type);
    for (size_t i = 0; i < spec->args_count; i++) {
        abi_set_argument_type(c, abi, i, &spec->args[i].type);
    }

    if (spec->variadics_kind == VARIADICS_UNTYPED) {
        abi_set_variadic_at(abi, abi->actual_args_count);
    }

    abi->actual_args = arena_alloc(&temp_arena, abi->actual_args_count * sizeof(*abi->actual_args));
    const LLVMTypeRef result = abi_finalize(c, abi);
    ht_set(&c->llvm_types, spec, result);

    arena_reset(&temp_arena, checkpoint);
    return result;
}

LLVMTypeRef fn_signature(Compiler *c, Type type) {
    assert(!type.ref && type.kind == TYPE_FN);
    LLVMTypeRef result = cached_type(c, type.spec.fn);
    if (!result) {
        const void *checkpoint = arena_alloc(&temp_arena, 0);
        ABI         abi = {0};
        abi.args_count = type.spec.fn->args_count;
        abi.args = arena_alloc(&temp_arena, abi.args_count * sizeof(*abi.args));
        result = compile_fn_type(c, type, &abi);
        arena_reset(&temp_arena, checkpoint);
    }
    return result;
}

typedef struct {
    SV   name;
    Type type; // Constraint: 'sizeof(type) == 8'
} Builtin_Compound_Type_Field;

static LLVMMetadataRef
get_debug_for_builtin_compound_type(Compiler *c, SV name, Builtin_Compound_Type_Field *fields, size_t fields_count) //
{
    const void *checkpoint = arena_alloc(&temp_arena, 0);

    LLVMMetadataRef  empty_file_path_metadata = get_debug_file(c, "");
    LLVMMetadataRef *members = arena_alloc(&temp_arena, fields_count * sizeof(*members));

    size_t size_bits = 0;
    for (size_t i = 0; i < fields_count; i++) {
        Builtin_Compound_Type_Field it = fields[i];
        assert(compile_sizeof(c, &it.type) == 8);

        members[i] = LLVMDIBuilderCreateMemberType(
            c->llvm_debug_builder,
            c->llvm_debug_compile_unit,
            it.name.data,
            it.name.count,
            empty_file_path_metadata,
            0,
            64,
            64,
            size_bits,
            0,
            get_debug_for_type(c, &it.type));

        size_bits += 64;
    }

    LLVMMetadataRef real_metadata = LLVMDIBuilderCreateStructType(
        c->llvm_debug_builder,
        c->llvm_debug_compile_unit,
        "",
        0,
        empty_file_path_metadata,
        0,
        size_bits,
        64,
        0,
        NULL,
        members,
        fields_count,
        0,
        NULL,
        "",
        0);

    LLVMMetadataRef typedef_metadata = LLVMDIBuilderCreateTypedef(
        c->llvm_debug_builder,
        real_metadata,
        name.data,
        name.count,
        empty_file_path_metadata,
        0,
        c->llvm_debug_compile_unit,
        64);

    arena_reset(&temp_arena, checkpoint);
    return typedef_metadata;
}

static_assert(COUNT_TYPES == 32, "");
LLVMMetadataRef get_debug_for_type(Compiler *c, Type *type) {
    assert(!type->is_meta);
    if (type->ref) {
        Type inner = *type;
        type_change_ref(&inner, -1);
        return LLVMDIBuilderCreatePointerType(
            c->llvm_debug_builder, get_debug_for_type(c, &inner), sizeof(void *), sizeof(void *), 0, "", 0);
    }

    switch (type->kind) {
    case TYPE_VOID:
        return NULL;

    case TYPE_BOOL:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "bool", strlen("bool"), 8, DW_ATE_boolean, 0);

    case TYPE_RUNE:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "rune", strlen("rune"), 32, DW_ATE_signed_char, 0);

    case TYPE_S8:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "s8", strlen("s8"), 8, DW_ATE_signed, 0);

    case TYPE_S16:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "s16", strlen("s16"), 16, DW_ATE_signed, 0);

    case TYPE_S32:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "s32", strlen("s32"), 32, DW_ATE_signed, 0);

    case TYPE_S64:
    case TYPE_INT:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "s64", strlen("s64"), 64, DW_ATE_signed, 0);

    case TYPE_U8:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "u8", strlen("u8"), 8, DW_ATE_unsigned, 0);

    case TYPE_U16:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "u16", strlen("u16"), 16, DW_ATE_unsigned, 0);

    case TYPE_U32:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "u32", strlen("u32"), 32, DW_ATE_unsigned, 0);

    case TYPE_U64:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "u64", strlen("u64"), 64, DW_ATE_unsigned, 0);

    case TYPE_F32:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "f32", strlen("f32"), 32, DW_ATE_float, 0);

    case TYPE_F64:
    case TYPE_FLOAT:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "f64", strlen("f64"), 64, DW_ATE_float, 0);

    case TYPE_RAWPTR:
        return LLVMDIBuilderCreatePointerType(
            c->llvm_debug_builder, NULL, sizeof(void *), sizeof(void *), 0, "rawptr", strlen("rawptr"));

    case TYPE_FN: {
        const Type_Fn *spec = type->spec.fn;

        LLVMMetadataRef *args = arena_alloc(&temp_arena, (spec->args_count + 1) * sizeof(*args));
        args[0] = get_debug_for_type(c, spec->return_type);
        for (size_t i = 0; i < spec->args_count; i++) {
            args[i + 1] = get_debug_for_type(c, &spec->args[i].type);
        }

        LLVMMetadataRef fn_debug_type =
            LLVMDIBuilderCreateSubroutineType(c->llvm_debug_builder, NULL, args, spec->args_count + 1, 0);

        arena_reset(&temp_arena, args);
        return LLVMDIBuilderCreatePointerType(
            c->llvm_debug_builder, fn_debug_type, sizeof(void *), sizeof(void *), 0, "", 0);
    }

    case TYPE_ENUM: {
        Node_Enum      *definition = type->spec.enumm.definition;
        LLVMMetadataRef debug = cg_get_debug(c, definition);
        if (!debug) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            const size_t size = compile_sizeof(c, type);
            const SV     name = sv_from_cstr(type_to_cstr(*type));

            LLVMMetadataRef *values = arena_alloc(&temp_arena, definition->values_count * sizeof(*values));

            const bool is_signed = type_is_signed(*type);
            size_t     iota = 0;
            ll_foreach(it, &definition->values) {
                values[iota++] = LLVMDIBuilderCreateEnumerator(
                    c->llvm_debug_builder, it->token.sv.data, it->token.sv.count, it->token.as.integer, !is_signed);
            }

            LLVMMetadataRef file_metadata = get_debug_file(c, definition->node.token.pos.path);

            Type underlying_type = {.kind = type->spec.enumm.underlying};
            debug = LLVMDIBuilderCreateEnumerationType(
                c->llvm_debug_builder,
                c->llvm_debug_compile_unit,
                name.data,
                name.count,
                file_metadata,
                definition->node.token.pos.row + 1,
                size * 8,
                LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                values,
                definition->values_count,
                get_debug_for_type(c, &underlying_type));

            arena_reset(&temp_arena, checkpoint);
        }
        cg_set_debug(c, definition, debug);
        return debug;
    }

    case TYPE_TRAIT: {
        compile_type(c, type);

        Type_Trait     *spec = type->spec.trait;
        LLVMMetadataRef debug = cg_get_debug(c, spec);
        if (!debug) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            SV name = {0};
            {
                Node_Atom *defined_as = spec->definition->defined_as;
                if (defined_as) {
                    const size_t start = default_sb.count;
                    sb_push_fn_name(&default_sb, spec->definition->defined_in_fn, spec->definition->node.module);
                    sb_sprintf(&default_sb, "." SV_Fmt, SV_Arg(defined_as->node.token.sv));
                    name = sv_from_cstr(arena_sb_to_cstr(&temp_arena, &default_sb, start));
                }
            }

            Builtin_Compound_Type_Field fields[3] = {0};
            fields[0].name = sv_from_cstr("type");
            fields[0].type = c->type_info_pointer_type;

            fields[1].name = sv_from_cstr("data");
            fields[1].type = (Type) {.kind = TYPE_RAWPTR};

            fields[2].name = sv_from_cstr("impl");
            fields[2].type = (Type) {.kind = TYPE_RAWPTR};

            debug = get_debug_for_builtin_compound_type(c, name, fields, len(fields));
            arena_reset(&temp_arena, checkpoint);
        }

        cg_set_debug(c, spec, debug);
        return debug;
    }

    case TYPE_UNION: {
        compile_type(c, type);

        Type_Union     *spec = type->spec.unionn;
        LLVMMetadataRef debug = cg_get_debug(c, spec);
        if (!debug) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            SV name = {0};
            {
                Node_Atom *defined_as = spec->definition->defined_as;
                if (defined_as) {
                    const size_t start = default_sb.count;
                    sb_push_fn_name(&default_sb, spec->definition->defined_in_fn, spec->definition->node.module);
                    sb_sprintf(&default_sb, "." SV_Fmt, SV_Arg(defined_as->node.token.sv));
                    name = sv_from_cstr(arena_sb_to_cstr(&temp_arena, &default_sb, start));
                }
            }

            LLVMMetadataRef scope_metadata = c->llvm_debug_compile_unit;
            LLVMMetadataRef file_metadata = get_debug_file(c, spec->definition->node.token.pos.path);

            LLVMMetadataRef  fields[2];
            LLVMMetadataRef *fields_data = fields;
            size_t           fields_count = len(fields);

            LLVMMetadataRef real = NULL;

            // Case
            if (spec->definition->is_c_union) {
                debug = scope_metadata;
                cg_set_debug(c, spec, debug);
            } else {
                debug = LLVMDIBuilderCreateReplaceableCompositeType(
                    c->llvm_debug_builder,
                    DW_TAG_structure_type,
                    name.data,
                    name.count,
                    scope_metadata,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    0,
                    0,
                    0,
                    0,
                    NULL,
                    0);
                cg_set_debug(c, spec, debug);

                Type            case_type = {.kind = TYPE_S64};
                LLVMMetadataRef case_type_metadata = get_debug_for_type(c, &case_type);

                fields[0] = LLVMDIBuilderCreateMemberType(
                    c->llvm_debug_builder,
                    debug,
                    "case",
                    strlen("case"),
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    64,
                    64,
                    0,
                    0,
                    case_type_metadata);
            }

            // Payload
            {
                LLVMMetadataRef forward = LLVMDIBuilderCreateReplaceableCompositeType(
                    c->llvm_debug_builder,
                    DW_TAG_union_type,
                    name.data,
                    name.count,
                    debug,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    0,
                    0,
                    0,
                    0,
                    NULL,
                    0);

                LLVMMetadataRef *variants = arena_alloc(&temp_arena, spec->variants_count * sizeof(*variants));
                for (size_t i = 0; i < spec->variants_count; i++) {
                    Type_Union_Variant *it = &spec->variants[i];

                    const SV     name = sv_from_cstr(type_to_cstr_raw(it->type));
                    const size_t size_bits = LLVMABISizeOfType(c->llvm_target_data, compile_type(c, &it->type)) * 8;
                    const size_t align_bits =
                        LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, &it->type)) * 8;

                    variants[i] = LLVMDIBuilderCreateMemberType(
                        c->llvm_debug_builder,
                        forward,
                        name.data,
                        name.count,
                        file_metadata,
                        it->pos.row + 1,
                        size_bits,
                        align_bits,
                        0,
                        0,
                        get_debug_for_type(c, &it->type));
                }

                real = LLVMDIBuilderCreateUnionType(
                    c->llvm_debug_builder,
                    debug,
                    "",
                    0,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    spec->variants_size_max * 8,
                    spec->variants_align_max * 8,
                    0,
                    variants,
                    spec->variants_count,
                    0,
                    "",
                    0);

                LLVMMetadataReplaceAllUsesWith(forward, real);
                if (!spec->definition->is_c_union) {
                    fields[1] = LLVMDIBuilderCreateMemberType(
                        c->llvm_debug_builder,
                        debug,
                        "",
                        0,
                        file_metadata,
                        spec->definition->node.token.pos.row + 1,
                        spec->variants_size_max * 8,
                        spec->variants_align_max * 8,
                        64,
                        0,
                        real);
                }
            }

            if (!spec->definition->is_c_union) {
                real = LLVMDIBuilderCreateStructType(
                    c->llvm_debug_builder,
                    scope_metadata,
                    name.data,
                    name.count,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    LLVMABISizeOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                    LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                    0,
                    NULL,
                    fields_data,
                    fields_count,
                    0,
                    NULL,
                    "",
                    0);
                LLVMMetadataReplaceAllUsesWith(debug, real);
            }

            if (spec->definition->defined_as) {
                real = LLVMDIBuilderCreateTypedef(
                    c->llvm_debug_builder,
                    real,
                    name.data,
                    name.count,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    scope_metadata,
                    LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8);
            }

            debug = real;
            arena_reset(&temp_arena, checkpoint);
        }
        cg_set_debug(c, spec, debug);
        return debug;
    }

    case TYPE_STRUCT: {
        compile_type(c, type);

        Type_Struct    *spec = type->spec.structt;
        LLVMMetadataRef debug = cg_get_debug(c, spec);
        if (!debug) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            SV name = {0};
            {
                Node_Atom *defined_as = spec->definition->defined_as;
                if (defined_as) {
                    const size_t start = default_sb.count;
                    sb_push_fn_name(&default_sb, spec->definition->defined_in_fn, spec->definition->node.module);
                    sb_push(&default_sb, '.');
                    sb_push_type(&default_sb, type_without_meta(*type));
                    name = sv_from_cstr(arena_sb_to_cstr(&temp_arena, &default_sb, start));
                }
            }

            LLVMMetadataRef scope_metadata = c->llvm_debug_compile_unit;
            debug = LLVMDIBuilderCreateReplaceableCompositeType(
                c->llvm_debug_builder,
                DW_TAG_structure_type,
                name.data,
                name.count,
                scope_metadata,
                get_debug_file(c, spec->definition->node.token.pos.path),
                spec->definition->node.token.pos.row + 1,
                0,
                0,
                0,
                0,
                NULL,
                0);
            cg_set_debug(c, spec, debug);

            LLVMMetadataRef *fields = arena_alloc(&temp_arena, spec->fields_count * sizeof(*fields));
            for (size_t i = 0; i < spec->fields_count; i++) {
                Type_Struct_Field *it = &spec->fields[i];

                const size_t size_bits = LLVMABISizeOfType(c->llvm_target_data, compile_type(c, &it->type)) * 8;
                const size_t align_bits = LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, &it->type)) * 8;
                const size_t offset_bits = it->offset * 8;

                fields[i] = LLVMDIBuilderCreateMemberType(
                    c->llvm_debug_builder,
                    debug,
                    it->name.data,
                    it->name.count,
                    get_debug_file(c, it->pos.path),
                    it->pos.row + 1,
                    size_bits,
                    align_bits,
                    offset_bits,
                    0,
                    get_debug_for_type(c, &it->type));
            }

            LLVMMetadataRef file_metadata = get_debug_file(c, spec->definition->node.token.pos.path);
            LLVMMetadataRef real = LLVMDIBuilderCreateStructType(
                c->llvm_debug_builder,
                scope_metadata,
                name.data,
                name.count,
                file_metadata,
                spec->definition->node.token.pos.row + 1,
                LLVMABISizeOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                0,
                NULL,
                fields,
                spec->fields_count,
                0,
                NULL,
                "",
                0);

            LLVMMetadataReplaceAllUsesWith(debug, real);
            if (spec->definition->defined_as) {
                real = LLVMDIBuilderCreateTypedef(
                    c->llvm_debug_builder,
                    real,
                    name.data,
                    name.count,
                    file_metadata,
                    spec->definition->node.token.pos.row + 1,
                    scope_metadata,
                    LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8);
            }

            debug = real;
            arena_reset(&temp_arena, checkpoint);
        }
        cg_set_debug(c, spec, debug);
        return debug;
    }

    case TYPE_ARRAY: {
        compile_type(c, type);

        size_t subscripts_count = 0;
        for (Type *t = type; t->kind == TYPE_ARRAY; t = t->spec.array.element) {
            subscripts_count++;
        }
        LLVMMetadataRef *subscripts = arena_alloc(&temp_arena, subscripts_count * sizeof(*subscripts));

        Type  *innermost = NULL;
        size_t subscripts_iota = 0;
        for (innermost = type; innermost->kind == TYPE_ARRAY; innermost = innermost->spec.array.element) {
            subscripts[subscripts_iota++] =
                LLVMDIBuilderGetOrCreateSubrange(c->llvm_debug_builder, 0, innermost->spec.array.count);
        }

        LLVMMetadataRef metadata = LLVMDIBuilderCreateArrayType(
            c->llvm_debug_builder,
            compile_sizeof(c, type) * 8,
            0,
            get_debug_for_type(c, innermost),
            subscripts,
            subscripts_count);

        arena_reset(&temp_arena, subscripts);
        return metadata;
    } break;

    case TYPE_DYNAMIC_ARRAY:
    case TYPE_MAP: {
        const void *checkpoint = arena_alloc(&temp_arena, 0);

        SV name = sv_from_cstr(type_to_cstr_raw(*type));

        Builtin_Compound_Type_Field fields[3] = {0};
        fields[0].name = sv_from_cstr("data");
        fields[0].type = *type->spec.dynamic_array.element;
        type_change_ref(&fields[0].type, +1);

        fields[1].name = sv_from_cstr("count");
        fields[1].type = (Type) {.kind = TYPE_S64};

        fields[2].name = sv_from_cstr("capacity");
        fields[2].type = (Type) {.kind = TYPE_S64};

        LLVMMetadataRef metadata = get_debug_for_builtin_compound_type(c, name, fields, len(fields));
        arena_reset(&temp_arena, checkpoint);
        return metadata;
    }

    case TYPE_SLICE: {
        const void *checkpoint = arena_alloc(&temp_arena, 0);

        SV name = sv_from_cstr(type_to_cstr_raw(*type));

        Builtin_Compound_Type_Field fields[2] = {0};
        fields[0].name = sv_from_cstr("data");
        fields[0].type = *type->spec.slice.element;
        type_change_ref(&fields[0].type, +1);

        fields[1].name = sv_from_cstr("count");
        fields[1].type = (Type) {.kind = TYPE_S64};

        LLVMMetadataRef metadata = get_debug_for_builtin_compound_type(c, name, fields, len(fields));
        arena_reset(&temp_arena, checkpoint);
        return metadata;
    }

    case TYPE_ERROR:
        return LLVMDIBuilderCreateBasicType(c->llvm_debug_builder, "error", strlen("error"), 64, DW_ATE_unsigned, 0);

    case TYPE_STRING: {
        Builtin_Compound_Type_Field fields[2] = {0};
        fields[0].name = sv_from_cstr("data");
        fields[0].type = (Type) {.kind = TYPE_U8, .ref = 1};

        fields[1].name = sv_from_cstr("count");
        fields[1].type = (Type) {.kind = TYPE_S64};
        return get_debug_for_builtin_compound_type(c, sv_from_cstr("string"), fields, len(fields));
    }

    case TYPE_POLYMORPH:
        unreachable();

    case TYPE_GROUP: {
        compile_type(c, type);

        Type_Group     *spec = &type->spec.group;
        LLVMMetadataRef debug = cg_get_debug(c, spec->data);
        if (!debug) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);
            const SV    name = sv_from_cstr(type_to_cstr_raw(*type));

            LLVMMetadataRef empty_file_path_metadata = get_debug_file(c, "");

            LLVMMetadataRef *fields = arena_alloc(&temp_arena, spec->count * sizeof(*fields));
            for (size_t i = 0; i < spec->count; i++) {
                Type *it = &spec->data[i];

                const size_t size_bits = LLVMABISizeOfType(c->llvm_target_data, compile_type(c, it)) * 8;
                const size_t align_bits = LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, it)) * 8;
                const size_t offset_bits = LLVMOffsetOfElement(c->llvm_target_data, compile_type(c, type), i) * 8;
                const SV     name = sv_from_cstr(arena_sprintf(&temp_arena, "%zu", i));

                fields[i] = LLVMDIBuilderCreateMemberType(
                    c->llvm_debug_builder,
                    c->llvm_debug_compile_unit,
                    name.data,
                    name.count,
                    empty_file_path_metadata,
                    0,
                    size_bits,
                    align_bits,
                    offset_bits,
                    0,
                    get_debug_for_type(c, it));
            }

            debug = LLVMDIBuilderCreateStructType(
                c->llvm_debug_builder,
                c->llvm_debug_compile_unit,
                "",
                0,
                empty_file_path_metadata,
                0,
                LLVMABISizeOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8,
                0,
                NULL,
                fields,
                spec->count,
                0,
                NULL,
                "",
                0);

            debug = LLVMDIBuilderCreateTypedef(
                c->llvm_debug_builder,
                debug,
                name.data,
                name.count,
                empty_file_path_metadata,
                0,
                c->llvm_debug_compile_unit,
                LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, type)) * 8);

            arena_reset(&temp_arena, checkpoint);
        }

        cg_set_debug(c, spec->data, debug);
        return debug;
    }

    case TYPE_MODULE:
        unreachable();

    case TYPE_UNKNOWN_ENUM:
        unreachable();

    case TYPE_UNKNOWN_COMPOUND:
        unreachable();

    default:
        unreachable();
        break;
    }
}
