#include "../checker/checker.h"
#undef exit // Don't use the exit wrapper here
#include "../error.h"
#include "compiler.h"

static LLVMValueRef compile_load_if_not_null(Compiler *c, LLVMValueRef ptr) {
    LLVMTypeRef  ptr_type = LLVMPointerTypeInContext(c->llvm_context, 0);
    LLVMValueRef is_null = LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, ptr, LLVMConstNull(ptr_type), "");

    LLVMBasicBlockRef null_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef not_null_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef merge_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBuildCondBr(c->llvm_builder, is_null, null_block, not_null_block);

    LLVMPositionBuilderAtEnd(c->llvm_builder, null_block);
    LLVMValueRef null_value = LLVMConstNull(ptr_type);
    LLVMBuildBr(c->llvm_builder, merge_block);

    LLVMPositionBuilderAtEnd(c->llvm_builder, not_null_block);
    LLVMValueRef not_null_value = LLVMBuildLoad2(c->llvm_builder, ptr_type, ptr, "");
    LLVMBuildBr(c->llvm_builder, merge_block);

    LLVMPositionBuilderAtEnd(c->llvm_builder, merge_block);
    LLVMValueRef      phi_values[] = {null_value, not_null_value};
    LLVMBasicBlockRef phi_blocks[] = {null_block, not_null_block};
    return llvm_build_phi(c, ptr_type, phi_values, phi_blocks, len(phi_blocks));
}

static LLVMValueRef
compile_cast_to_trait(Compiler *c, Type *type, Type_Trait_Impl *impl, LLVMValueRef value, bool ref) //
{
    LLVMValueRef vtable = compile_trait_impl(c, impl);

    LLVMTypeRef  value_type = LLVMTypeOf(value);
    LLVMValueRef value_memory = NULL;
    if (LLVMTypeIsSized(value_type)) {
        value_memory = compile_alloca(c, value_type);
        LLVMBuildStore(c->llvm_builder, value, value_memory);
    } else {
        value_memory = LLVMConstNull(LLVMPointerTypeInContext(c->llvm_context, 0));
    }

    LLVMValueRef trait_memory = compile_alloca(c, c->llvm_trait_type);
    LLVMBuildStore(c->llvm_builder, compile_type_info(c, type), trait_memory);
    LLVMBuildStore(
        c->llvm_builder, value_memory, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_trait_type, trait_memory, 1, ""));
    LLVMBuildStore(
        c->llvm_builder, vtable, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_trait_type, trait_memory, 2, ""));

    if (ref) {
        return trait_memory;
    }
    return LLVMBuildLoad2(c->llvm_builder, c->llvm_trait_type, trait_memory, "");
}

static LLVMValueRef
compile_cast_to_union(Compiler *c, LLVMTypeRef union_type, size_t union_index, LLVMValueRef from, bool ref) //
{
    LLVMValueRef memory = compile_alloca(c, union_type);
    LLVMBuildStore(c->llvm_builder, LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), union_index, true), memory);

    LLVMValueRef payload = LLVMBuildStructGEP2(c->llvm_builder, union_type, memory, 1, "");
    if (LLVMTypeIsSized(LLVMTypeOf(from))) {
        LLVMBuildStore(c->llvm_builder, from, payload);
    }

    if (ref) {
        return memory;
    }
    return LLVMBuildLoad2(c->llvm_builder, union_type, memory, "");
}

LLVMValueRef compile_trait_impl(Compiler *c, Type_Trait_Impl *impl) {
    LLVMValueRef vtable = cg_get(c, impl);
    if (vtable) {
        return vtable;
    }

    if (!impl->methods_count) {
        vtable = LLVMConstNull(LLVMPointerTypeInContext(c->llvm_context, 0));
        cg_set(c, impl, vtable);
        return vtable;
    }

    bool        owner = false;
    const char *symbol = shared_symbol(c, impl, "__glos.vtable", false, &owner);
    if (!owner) {
        vtable = declare_shared_global(c, symbol, false);
        cg_set(c, impl, vtable);
        return vtable;
    }

    // Only the owner of the vtable ever touches `impl->methods`
    const void   *checkpoint = arena_alloc(&temp_arena, 0);
    LLVMValueRef *fns = arena_alloc(&temp_arena, impl->methods_count * sizeof(*fns));
    for (size_t i = 0; i < impl->methods_count; i++) {
        Type_Trait_Impl_Method *it = &impl->methods[i];
        compile_fn(c, it->fn);

        if (!it->wrapper) {
            if (it->fn == impl->trait->methods[i].fallback) {
                it->wrapper = it->fn;
            } else {
                it->wrapper = create_trait_method_wrapper(&c->wrappers_arena, it->fn, impl->trait, i);
            }
        }
        fns[i] = compile_fn(c, it->wrapper);
    }

    vtable = compile_const_value_into_memory(
        c, LLVMConstArray(LLVMPointerTypeInContext(c->llvm_context, 0), fns, impl->methods_count));
    publish_shared_global(vtable, symbol);
    cg_set(c, impl, vtable);

    arena_reset(&temp_arena, checkpoint);
    return vtable;
}

// Constant memory whose address is visible to the program, so there must be only one of it
static LLVMValueRef compile_shared_const_memory(Compiler *c, const void *key, const Const_Value *value, Type type) {
    LLVMValueRef memory = cg_get(c, key);
    if (memory) {
        return memory;
    }

    bool        owner = false;
    const char *symbol = shared_symbol(c, key, "__glos.const", false, &owner);
    if (owner) {
        memory = compile_const_value_into_memory(c, compile_const_value(c, *value, type));
        publish_shared_global(memory, symbol);
    } else {
        memory = declare_shared_global(c, symbol, false);
    }

    cg_set(c, key, memory);
    return memory;
}

typedef struct {
    size_t defers_start;
    size_t loop_defers_start;

    LLVMValueRef llvm_fn;
    LLVMValueRef llvm_fn_last_alloca;

    LLVMMetadataRef   llvm_debug_scope;
    LLVMBasicBlockRef llvm_current_block;

    LLVMMetadataRef llvm_current_debug_location;
} Compile_Fn_Backup;

static void compile_fn_backup_save(Compiler *c, Compile_Fn_Backup *b) {
    b->defers_start = c->defers_start;
    c->defers_start = c->defers.count;
    b->loop_defers_start = c->loop_defers_start;
    c->loop_defers_start = c->defers.count;

    b->llvm_fn = c->llvm_fn;
    b->llvm_fn_last_alloca = c->llvm_fn_last_alloca;

    b->llvm_debug_scope = c->llvm_debug_scope;
    b->llvm_current_block = LLVMGetInsertBlock(c->llvm_builder);

    b->llvm_current_debug_location = LLVMGetCurrentDebugLocation2(c->llvm_builder);
}

static void compile_fn_backup_restore(Compiler *c, const Compile_Fn_Backup *b) {
    c->defers.count = c->defers_start;
    c->defers_start = b->defers_start;
    c->loop_defers_start = b->loop_defers_start;

    c->llvm_fn = b->llvm_fn;
    c->llvm_fn_last_alloca = b->llvm_fn_last_alloca;

    c->llvm_debug_scope = b->llvm_debug_scope;
    LLVMPositionBuilderAtEnd(c->llvm_builder, b->llvm_current_block);
    LLVMSetCurrentDebugLocation2(c->llvm_builder, b->llvm_current_debug_location);
}

LLVMValueRef compile_ident(Compiler *c, Node *n, Node_Atom *definition, bool ref) {
    assert(definition);

    // Constant value
    {
        const Const_Value *const_value = NULL;
        if (definition->polymorph) {
            assert(definition->polymorph->is_monomorphized);
            const_value = &definition->polymorph->monomorphization_value;
        } else if (definition->definition_spec->is_const) {
            const_value = &definition->definition_spec->const_value;
        }

        if (const_value) {
            static_assert(COUNT_CONST_VALUES == 14, "");
            switch (const_value->kind) {
            case CONST_VALUE_TRAIT:
            case CONST_VALUE_UNION:
            case CONST_VALUE_STRUCT:
            case CONST_VALUE_ARRAY:
            case CONST_VALUE_DYNAMIC_ARRAY:
            case CONST_VALUE_MAP:
            case CONST_VALUE_STRING: {
                LLVMValueRef memory = compile_shared_const_memory(c, definition->definition_spec, const_value, n->type);
                if (ref) {
                    return memory;
                }

                set_debug_pos(c, n->token.pos);
                return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
            }

            case CONST_VALUE_POLYMORPH:
                unreachable();

            default:
                if (definition->polymorph) {
                    LLVMValueRef value = cg_get(c, definition->polymorph);
                    if (!value) {
                        value = compile_const_value(c, *const_value, n->type);
                        cg_set(c, definition->polymorph, value);
                    }
                    return value;
                }

                assert(definition->definition_spec);
                LLVMValueRef value = cg_get(c, definition->definition_spec);
                if (!value) {
                    compile_type(c, &definition->node.type);
                    value = compile_const_value(c, *const_value, definition->node.type);
                    cg_set(c, definition->definition_spec, value);
                }

                if (const_value->kind == CONST_VALUE_INT || const_value->kind == CONST_VALUE_FLOAT) {
                    return compile_cast(
                        c,
                        value,
                        compile_type(c, &n->type),
                        type_is_signed(definition->node.type),
                        type_is_signed(n->type));
                }
                return value;
            }
        }
    }

    if (definition->is_ghost) {
        LLVMValueRef ghost = cg_get(c, definition);
        assert(ghost);
        if (ref) {
            return ghost;
        }

        set_debug_pos(c, n->token.pos);
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), ghost, "");
    }

    if (!cg_get(c, definition->definition_spec)) {
        compile_var_def(c, definition);
    }

    LLVMValueRef variable = cg_get(c, definition->definition_spec);
    if (ref) {
        return variable;
    }

    set_debug_pos(c, n->token.pos);
    return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), variable, "");
}

static SV fn_link_as(Node_Fn *fn) {
    SV link_as = {0};
    if (fn->defined_as && fn->defined_as->definition_spec->link_as.count) {
        // Guarantee a terminating '\0'
        link_as = sv_from_cstr(arena_sv_to_cstr(&temp_arena, fn->defined_as->definition_spec->link_as));
    }
    return link_as;
}

LLVMValueRef compile_fn(Compiler *c, Node_Fn *fn) {
    assert(fn->checked_fully || fn->wrapper);
    LLVMValueRef value = cg_get(c, fn);
    if (value) {
        return value;
    }

    const LLVMTypeRef type = fn_signature(c, fn->node.type);
    const void       *checkpoint = arena_alloc(&temp_arena, 0);

    SV link_as = fn_link_as(fn);
    if (fn->is_extern) {
        assert(fn->defined_as);
        if (!link_as.count) {
            link_as = fn->defined_as->node.token.sv;
        }
        value = LLVMGetOrInsertFunction(c->llvm_module, link_as.data, link_as.count, type);
        cg_set(c, fn, value);
    } else {
        const bool  exported = link_as.count != 0;
        const char *base = exported ? link_as.data : temp_nested_fn_name(fn, fn->node.module);

        bool        owner = false;
        const char *symbol = shared_symbol(c, fn, base, exported, &owner);

        value = LLVMGetNamedFunction(c->llvm_module, symbol);
        if (!value) {
            value = LLVMAddFunction(c->llvm_module, symbol, type);
        }
        cg_set(c, fn, value);

        if (fn->is_inline && !exported) {
            // Every module which uses an inline function gets its own copy of the body
            da_push(&c->inline_fns, fn);
        } else if (owner) {
            queue_push(c->shared, fn);
        }
    }

    arena_reset(&temp_arena, checkpoint);
    return value;
}

void define_fn(Compiler *c, Node_Fn *fn) {
    assert(!fn->is_extern);
    const LLVMValueRef llvm_fn = compile_fn(c, fn);
    const void        *checkpoint = arena_alloc(&temp_arena, 0);

    ABI abi = {0};
    abi.args = arena_alloc(&temp_arena, fn->args_count * sizeof(*abi.args));
    abi.args_count = fn->args_count;
    compile_fn_type(c, fn->node.type, &abi);

    {
        Compile_Fn_Backup backup = {0};
        compile_fn_backup_save(c, &backup);

        size_t      link_as_count = 0;
        const char *link_as_data = LLVMGetValueName2(llvm_fn, &link_as_count);
        const SV    link_as = {.data = link_as_data, .count = link_as_count};
        const SV    fn_name = sv_from_cstr(temp_nested_fn_name(fn, fn->node.module));

        if (fn->is_inline) {
            LLVMAttributeRef inlinehint = LLVMCreateEnumAttribute(c->llvm_context, c->llvm_attribute_inlinehint, 0);
            LLVMAddAttributeAtIndex(llvm_fn, LLVMAttributeFunctionIndex, inlinehint);

            if (!fn_link_as(fn).count) {
                // The linker keeps only one of the copies, so the function still has a single address
                LLVMSetLinkage(llvm_fn, LLVMLinkOnceODRLinkage);
#ifndef PLATFORM_ARM64_MACOS
                LLVMComdatRef comdat = LLVMGetOrInsertComdat(c->llvm_module, link_as.data);
                LLVMSetComdat(llvm_fn, comdat);
#endif // PLATFORM_ARM64_MACOS
            }
        }

        c->llvm_fn = llvm_fn;
        c->llvm_fn_last_alloca = NULL;

        LLVMMetadataRef fn_debug_type = NULL;
        const Type_Fn  *fn_type_spec = fn->node.type.spec.fn;

        {

            LLVMMetadataRef *arg_debug_types =
                arena_alloc(&temp_arena, (fn_type_spec->args_count + 1) * sizeof(*arg_debug_types));
            arg_debug_types[0] = get_debug_for_type(c, fn_type_spec->return_type);
            for (size_t i = 0; i < fn_type_spec->args_count; i++) {
                arg_debug_types[i + 1] = get_debug_for_type(c, &fn_type_spec->args[i].type);
            }

            fn_debug_type = LLVMDIBuilderCreateSubroutineType(
                c->llvm_debug_builder,
                get_debug_file(c, fn->node.token.pos.path),
                arg_debug_types,
                fn_type_spec->args_count + 1,
                0);

            arena_reset(&temp_arena, arg_debug_types);
        }

        LLVMMetadataRef subprogram = LLVMDIBuilderCreateFunction(
            c->llvm_debug_builder,
            get_scope_of_definition(c, (Node *) fn, fn->outer_fn),
            fn_name.data,
            fn_name.count,
            link_as.data,
            link_as.count,
            get_debug_file(c, fn->node.token.pos.path),
            fn->node.token.pos.row + 1,
            fn_debug_type,
            true,
            true,
            fn->node.token.pos.row + 1,
            0,
            false);

        cg_set_debug(c, fn, subprogram);
        LLVMSetSubprogram(llvm_fn, subprogram);
        c->llvm_debug_scope = subprogram;

        LLVMPositionBuilderAtEnd(c->llvm_builder, LLVMAppendBasicBlockInContext(c->llvm_context, llvm_fn, ""));
        LLVMSetCurrentDebugLocation2(c->llvm_builder, NULL);

        size_t abi_iota = 0;
        size_t arg_iota = 0;
        if (!abi.return_abi.direct_types_count) {
            arg_iota++;
            LLVMAttributeRef sret =
                LLVMCreateTypeAttribute(c->llvm_context, c->llvm_attribute_sret, compile_type(c, abi.return_type));
            LLVMAddAttributeAtIndex(llvm_fn, arg_iota, sret);
        }

        if (fn->wrapper) {
            set_debug_pos(c, fn->node.token.pos);

            Call_Compiler call = {0};
            compile_call_begin(
                c,
                &call,
                (Typed_LLVM_Value) {.value = compile_fn(c, fn->wrapper), .type = &fn->wrapper->node.type},
                fn->wrapper->args_count);

            assert(call.fn_spec->args_count);
            Typed_LLVM_Value receiver = {0};
            receiver.type = &call.fn_spec->args[0].type;
            receiver.value =
                LLVMBuildStructGEP2(c->llvm_builder, c->llvm_trait_type, LLVMGetParam(llvm_fn, arg_iota), 1, "");
            receiver.value =
                LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), receiver.value, "");
            receiver.value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, receiver.type), receiver.value, "");

            compile_call_arg(c, &call, 0, &receiver);
            for (size_t i = 0; i < call.args_count; i++) {
                call.args_info[i] = get_abi_info_for_type(c, &call.fn_spec->args[i].type, true);
            }

            for (size_t i = 0; i < abi.args_count; i++) {
                if (!abi.args[i].is_empty) {
                    const size_t direct_types_count = abi.args[i].direct_types_count;
                    if (direct_types_count) {
                        arg_iota += direct_types_count;
                    } else {
                        arg_iota++;

#ifdef PLATFORM_X86_64_LINUX
                        LLVMAttributeRef byval =
                            LLVMCreateTypeAttribute(c->llvm_context, c->llvm_attribute_byval, abi.args[i].type);
                        LLVMAddAttributeAtIndex(llvm_fn, arg_iota, byval);
#endif // PLATFORM_X86_64_LINUX
                    }
                }
            }

            const i64 actual_args_count = LLVMCountParams(call.fn.value);
            const i64 wrapper_args_count = LLVMCountParams(llvm_fn);
            const i64 actual_args_emitted = c->arg_values.count - call.arg_values_start;
            const i64 offset = actual_args_count - wrapper_args_count;
            for (i64 i = actual_args_emitted; i < actual_args_count; i++) {
                da_push(&c->arg_values, LLVMGetParam(llvm_fn, i - offset));
            }

            LLVMValueRef result = compile_call_finalize(c, &call, true, false);
            if (abi.return_type->kind == TYPE_VOID || abi.return_abi.is_empty) {
                LLVMBuildRetVoid(c->llvm_builder);
            } else if (abi.return_abi.direct_types_count == 0) {
                LLVMBuildStore(c->llvm_builder, result, LLVMGetParam(llvm_fn, 0));
                LLVMBuildRetVoid(c->llvm_builder);
            } else {
                LLVMBuildRet(c->llvm_builder, result);
            }
        } else {
            for (Node *arg = fn->args.head; arg; arg = arg->next) {
                assert(arg->kind == NODE_DEFINE);
                Node_Define *define = (Node_Define *) arg;

                assert(define->name->kind == NODE_ATOM);
                Node_Atom *it = (Node_Atom *) define->name;
                assert(!cg_get(c, it->definition_spec));

                ABI_Info   it_abi = abi.args[abi_iota++];
                const bool it_is_underscore = sv_eq(it->node.token.sv, SV_Lit("_"));

                static_assert(ABI_DIRECT_TYPES_MAX == 2, "");
                switch (it_abi.direct_types_count) {
                case 0: {
                    if (it_is_underscore) {
                        arg_iota++;
                    } else {
                        cg_set(c, it->definition_spec, LLVMGetParam(c->llvm_fn, arg_iota++));
                        compile_local_var_debug(c, it, get_debug_for_type(c, &it->node.type));
                    }

                    if (!compile_type(c, &it->node.type)) {
                        compile_type(c, &it->node.type);
                    }

#ifdef PLATFORM_X86_64_LINUX
                    LLVMAttributeRef byval = LLVMCreateTypeAttribute(
                        c->llvm_context, c->llvm_attribute_byval, compile_type(c, &it->node.type));
                    LLVMAddAttributeAtIndex(llvm_fn, arg_iota, byval);
#endif // PLATFORM_X86_64_LINUX
                } break;

                case 1:
                    if (it_is_underscore) {
                        if (!it_abi.is_empty) arg_iota++;
                    } else {
                        bool stored = false;
                        compile_var_def(c, it);

                        if (!it_abi.is_empty) {
                            LLVMValueRef value = LLVMGetParam(c->llvm_fn, arg_iota++);
                            if (type_is_compound(it->node.type)) {
                                LLVMTypeRef  var_type = compile_type(c, &it->node.type);
                                const size_t var_size = LLVMABISizeOfType(c->llvm_target_data, var_type);
                                LLVMTypeRef  abi_type = LLVMTypeOf(value);
                                const size_t abi_size = LLVMABISizeOfType(c->llvm_target_data, abi_type);
                                if (abi_size > var_size) {
                                    if (abi_size > 8) {
                                        LLVMValueRef memory = compile_alloca(c, abi_type);
                                        LLVMBuildStore(c->llvm_builder, value, memory);
                                        LLVMBuildMemCpy(
                                            c->llvm_builder,
                                            cg_get(c, it->definition_spec),
                                            LLVMABIAlignmentOfType(c->llvm_target_data, var_type),
                                            memory,
                                            LLVMABIAlignmentOfType(c->llvm_target_data, abi_type),
                                            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), var_size, true));
                                        stored = true;
                                    } else {
                                        value = LLVMBuildTrunc(
                                            c->llvm_builder,
                                            value,
                                            LLVMIntTypeInContext(c->llvm_context, var_size * 8),
                                            "");
                                    }
                                }
                            }

                            if (!stored) {
                                LLVMBuildStore(c->llvm_builder, value, cg_get(c, it->definition_spec));
                            }
                        }
                    }
                    break;

                case 2:
                    if (it_is_underscore) {
                        arg_iota += 2;
                    } else {
                        LLVMTypeRef type = LLVMStructTypeInContext(
                            c->llvm_context, it_abi.direct_types, it_abi.direct_types_count, false);

                        compile_var_def(c, it);

                        // First half
                        LLVMBuildStore(
                            c->llvm_builder, LLVMGetParam(c->llvm_fn, arg_iota++), cg_get(c, it->definition_spec));

                        // Second half
                        LLVMValueRef second =
                            LLVMBuildStructGEP2(c->llvm_builder, type, cg_get(c, it->definition_spec), 1, "");
                        LLVMBuildStore(c->llvm_builder, LLVMGetParam(c->llvm_fn, arg_iota++), second);
                    }
                    break;

                default:
                    unreachable();
                }
            }
            assert(arg_iota == abi.actual_args_count);

            assert(fn->body->kind == NODE_BLOCK);
            Node_Block *block = (Node_Block *) fn->body;
            for (Node *it = block->body.head; it; it = it->next) {
                compile_stmt(c, it);
            }

            if (!fn_type_spec->returns_count) {
                compile_defers(c, c->defers_start, true);
                set_debug_pos(c, block->end.pos);

                if (fn->is_noreturn && c->optimization_level != O3) {
                    compile_panic(c, block->end.pos, CONTRACT_PANIC_UNREACHABLE, NULL, NULL, NULL);
                } else {
                    LLVMBuildRetVoid(c->llvm_builder);
                }
            } else {
                // The semantic analyzer has already determined that the function returns in all execution paths.
                // No need to compile defers here, as this is unreachable.
                set_debug_pos(c, block->end.pos);
                LLVMBuildUnreachable(c->llvm_builder);
            }
        }

        compile_fn_backup_restore(c, &backup);
    }

    arena_reset(&temp_arena, checkpoint);
}

void compile_optional_arguments(Compiler *c, Typed_LLVM_Value *args, const Type_Fn *fn_spec, Pos caller_location) {
    LLVMSetCurrentDebugLocation2(c->llvm_builder, NULL);

    for (size_t i = 0; i < fn_spec->args_count; i++) {
        if (args[i].value) {
            continue;
        }

        Type_Fn_Arg *arg = &fn_spec->args[i];
        assert(arg->has_default_value);

        compile_type(c, &arg->type);
        LLVMValueRef value = NULL;
        if (arg->default_value_is_caller_location) {
            LLVMValueRef memory = compile_alloca(c, compile_type(c, &arg->type));
            LLVMBuildStore(
                c->llvm_builder, compile_string_into_const_value(c, sv_from_cstr(caller_location.path)), memory);

            LLVMBuildStore(
                c->llvm_builder,
                LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), caller_location.row + 1, true),
                LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &arg->type), memory, 1, ""));

            LLVMBuildStore(
                c->llvm_builder,
                LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), caller_location.col + 1, true),
                LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &arg->type), memory, 2, ""));

            value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, &arg->type), memory, "");
        } else if (arg->default_value_from_arg_index) {
            Typed_LLVM_Value from = args[arg->default_value_from_arg_index - 1];
            if (LLVMGetInstructionOpcode(from.value) == LLVMLoad) {
                from.value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, from.type), get_load_ptr(from.value), "");
            }
            value = from.value;
        } else {
            static_assert(COUNT_CONST_VALUES == 14, "");
            switch (arg->default_value->kind) {
            case CONST_VALUE_TRAIT:
            case CONST_VALUE_UNION:
            case CONST_VALUE_STRUCT:
            case CONST_VALUE_ARRAY:
            case CONST_VALUE_DYNAMIC_ARRAY:
            case CONST_VALUE_MAP:
            case CONST_VALUE_STRING:
                value = LLVMBuildLoad2(
                    c->llvm_builder,
                    compile_type(c, &arg->type),
                    compile_shared_const_memory(c, arg, arg->default_value, arg->type),
                    "");
                break;

            case CONST_VALUE_POLYMORPH:
                unreachable();

            default:
                value = cg_get(c, arg);
                if (!value) {
                    value = compile_const_value(c, *arg->default_value, arg->type);
                    cg_set(c, arg, value);
                }

                if (arg->is_default_value_actually_a_var) {
                    assert(arg->default_value->kind == CONST_VALUE_VAR);
                    value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, &arg->type), value, "");
                }
                break;
            }
        }

        Typed_LLVM_Value tv = {0};
        tv.type = &arg->type;
        tv.value = value;
        args[i] = tv;
    }

    set_debug_pos(c, caller_location);
}

LLVMValueRef compile_expr_atom(Compiler *c, Node_Atom *atom, bool ref) {
    Node *n = (Node *) atom;
    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_INT:
        return LLVMConstInt(compile_type(c, &n->type), n->token.as.integer, type_is_signed(n->type));

    case TOKEN_BOOL:
    case TOKEN_CHAR:
        return LLVMConstInt(compile_type(c, &n->type), n->token.as.integer, type_is_signed(n->type));

    case TOKEN_NULL:
        return LLVMConstNull(compile_type(c, &n->type));

    case TOKEN_FLOAT:
        return LLVMConstReal(compile_type(c, &n->type), n->type.kind == TYPE_F32 ? n->token.as.f32 : n->token.as.f64);

    case TOKEN_IDENT:
        if (sv_match(n->token.sv, "_")) {
            return NULL;
        }
        return compile_ident(c, n, (Node_Atom *) atom->definition, ref);

    case TOKEN_STRING: {
        if (n->type.ref) {
            return compile_const_value_into_memory(
                c, LLVMConstStringInContext(c->llvm_context, n->token.as.string.data, n->token.as.string.count, false));
        }

        LLVMValueRef memory =
            compile_const_value_into_memory(c, compile_string_into_const_value(c, n->token.as.string));
        if (ref) {
            return memory;
        }

        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
    }

    case TOKEN_ISTRING: {
        LLVMValueRef memory =
            compile_const_value_into_memory(c, compile_string_into_const_value(c, n->token.as.string));

        if (ref) {
            return memory;
        }
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
    }

    case TOKEN_DIRECTIVE_LOCATION: {
        LLVMValueRef fields[3];
        fields[0] = compile_string_into_const_value(c, sv_from_cstr(n->token.pos.path));
        fields[1] = LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), n->token.pos.row + 1, true);
        fields[2] = LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), n->token.pos.col + 1, true);

        LLVMValueRef memory =
            compile_const_value_into_memory(c, LLVMConstStructInContext(c->llvm_context, fields, len(fields), false));

        if (ref) {
            return memory;
        }
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
    }

    case TOKEN_DIRECTIVE_MAIN:
        return compile_fn(c, c->main_fn);

    case TOKEN_DIRECTIVE_PLATFORM:
        return compile_const_value(c, get_platform(c, NULL), n->type);

    default:
        unreachable();
    }
}

LLVMValueRef compile_expr_throw(Compiler *c, Node_Throw *throw, bool ref) {
    Node *n = (Node *) throw;

    const size_t group_values_count_save = c->group_values.count;
    LLVMValueRef value = compile_expr(c, throw->value, false);
    const size_t group_values_count_final = c->group_values.count;

    LLVMValueRef error = value;
    if (c->group_values.count > group_values_count_save) {
        error = c->group_values.data[c->group_values.count - 1];
    }

    LLVMBasicBlockRef null_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef error_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBuildCondBr(
        c->llvm_builder,
        LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, error, LLVMConstNull(LLVMInt64TypeInContext(c->llvm_context)), ""),
        null_block,
        error_block);

    // If error, then return
    LLVMPositionBuilderAtEnd(c->llvm_builder, error_block);

    if (n->token.kind == TOKEN_LNOT) {
        compile_panic(c, n->token.pos, CONTRACT_PANIC_UNWRAPPED_ERROR, error, NULL, NULL);
    } else if (n->token.kind == TOKEN_QUESTION) {
        const Type n_type_save = n->type;
        assert(throw->fn->node.type.kind == TYPE_FN);
        n->type = *throw->fn->node.type.spec.fn->return_type;
        compile_return_error(c, n, error);
        n->type = n_type_save;
    } else {
        unreachable();
    }

    c->group_values.count = group_values_count_final;

    // If null, then do the mbappe special
    LLVMPositionBuilderAtEnd(c->llvm_builder, null_block);

    // "Pop off" the error if null
    if (ref) {
        // This seems to be the only case where 'ref' might be true.
        assert(c->group_values.count == group_values_count_save + 2);
        c->group_values.count = group_values_count_save;
        return get_load_ptr(c->group_values.data[c->group_values.count]);
    }

    if (c->group_values.count > group_values_count_save) {
        c->group_values.count--;
        if (c->group_values.count == group_values_count_save + 1) {
            return c->group_values.data[--c->group_values.count];
        }
    }

    return NULL;
}

static bool atomic_rmw_op(Token_Kind op, bool is_float, LLVMAtomicRMWBinOp *out) {
    switch (op) {
    case TOKEN_ADD_SET:
        *out = is_float ? LLVMAtomicRMWBinOpFAdd : LLVMAtomicRMWBinOpAdd;
        return true;

    case TOKEN_SUB_SET:
        *out = is_float ? LLVMAtomicRMWBinOpFSub : LLVMAtomicRMWBinOpSub;
        return true;

    case TOKEN_BAND_SET:
        *out = LLVMAtomicRMWBinOpAnd;
        return !is_float;

    case TOKEN_BOR_SET:
        *out = LLVMAtomicRMWBinOpOr;
        return !is_float;

    case TOKEN_BXOR_SET:
        *out = LLVMAtomicRMWBinOpXor;
        return !is_float;

    default:
        return false;
    }
}

static LLVMValueRef apply_arith_op(LLVMBuilderRef b, Token_Kind op, Type type, LLVMValueRef x, LLVMValueRef y) {
    const bool is_float = type_is_float(type);
    const bool is_signed = type_is_signed(type);
    switch (op) {
    case TOKEN_ADD_SET:
        return is_float ? LLVMBuildFAdd(b, x, y, "") : LLVMBuildAdd(b, x, y, "");

    case TOKEN_SUB_SET:
        return is_float ? LLVMBuildFSub(b, x, y, "") : LLVMBuildSub(b, x, y, "");

    case TOKEN_MUL_SET:
        return is_float ? LLVMBuildFMul(b, x, y, "") : LLVMBuildMul(b, x, y, "");

    case TOKEN_DIV_SET:
        return is_float ? LLVMBuildFDiv(b, x, y, "")
                        : (is_signed ? LLVMBuildSDiv(b, x, y, "") : LLVMBuildUDiv(b, x, y, ""));

    case TOKEN_MOD_SET:
        assert(!is_float);
        return is_signed ? LLVMBuildSRem(b, x, y, "") : LLVMBuildURem(b, x, y, "");

    case TOKEN_SHL_SET:
        return LLVMBuildShl(b, x, y, "");

    case TOKEN_SHR_SET:
        return is_signed ? LLVMBuildAShr(b, x, y, "") : LLVMBuildLShr(b, x, y, "");

    case TOKEN_BOR_SET:
        return LLVMBuildOr(b, x, y, "");

    case TOKEN_BAND_SET:
        return LLVMBuildAnd(b, x, y, "");

    case TOKEN_BXOR_SET:
        return LLVMBuildXor(b, x, y, "");

    default:
        unreachable();
        break;
    }
}

static LLVMValueRef compile_atomic_arith_assign(
    Compiler    *c,
    Token_Kind   op,
    LLVMValueRef ptr,
    LLVMValueRef value,
    Type        *type,
    unsigned     align) //
{
    const LLVMAtomicOrdering sc = LLVMAtomicOrderingSequentiallyConsistent;
    LLVMAtomicRMWBinOp       bin;

    if (type->ref || type->kind == TYPE_RAWPTR || type->kind == TYPE_FN) {
        Type addr = {.kind = TYPE_U64};
        compile_type(c, &addr);

        value = LLVMBuildPtrToInt(c->llvm_builder, value, compile_type(c, &addr), "");
        return LLVMBuildIntToPtr(
            c->llvm_builder, compile_atomic_arith_assign(c, op, ptr, value, &addr, align), compile_type(c, type), "");
    }

    if (type->kind == TYPE_BOOL) {
        assert(op == TOKEN_BAND_SET || op == TOKEN_BOR_SET || op == TOKEN_BXOR_SET);
        atomic_rmw_op(op, 0, &bin);
        value = LLVMBuildZExt(c->llvm_builder, value, LLVMInt8TypeInContext(c->llvm_context), "");

        LLVMValueRef old = LLVMBuildAtomicRMW(c->llvm_builder, bin, ptr, value, sc, 0);
        LLVMSetAlignment(old, align);
        return LLVMBuildTrunc(
            c->llvm_builder,
            apply_arith_op(c->llvm_builder, op, (Type) {.kind = TYPE_U8}, old, value),
            compile_type(c, type),
            "");
    }

    const bool   is_float = type_is_float(*type);
    LLVMTypeKind type_kind = LLVMGetTypeKind(compile_type(c, type));
    const bool   is_fp80 = type_kind == LLVMX86_FP80TypeKind;

    if (!is_fp80 && atomic_rmw_op(op, is_float, &bin)) {
        LLVMValueRef old = LLVMBuildAtomicRMW(c->llvm_builder, bin, ptr, value, sc, 0);
        LLVMSetAlignment(old, align);
        return apply_arith_op(c->llvm_builder, op, *type, old, value);
    }

    LLVMTypeRef mem = compile_type(c, type);
    if (is_float) {
        mem = LLVMIntTypeInContext(c->llvm_context, compile_sizeof(c, type) * 8);
    }

    LLVMTypeRef i80 = LLVMIntTypeInContext(c->llvm_context, 80);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(c->llvm_context);
    const bool  narrow = !is_float && LLVMGetIntTypeWidth(compile_type(c, type)) < 32;

    LLVMBasicBlockRef entry = LLVMGetInsertBlock(c->llvm_builder);
    LLVMValueRef      fn = LLVMGetBasicBlockParent(entry);
    LLVMBasicBlockRef loop = LLVMAppendBasicBlockInContext(c->llvm_context, fn, "");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(c->llvm_context, fn, "");

    LLVMValueRef init = LLVMBuildLoad2(c->llvm_builder, mem, ptr, "");
    LLVMSetOrdering(init, LLVMAtomicOrderingMonotonic);
    LLVMSetAlignment(init, align);
    LLVMBuildBr(c->llvm_builder, loop);

    LLVMPositionBuilderAtEnd(c->llvm_builder, loop);
    LLVMValueRef expected = LLVMBuildPhi(c->llvm_builder, mem, "");

    LLVMValueRef x = expected, y = value;
    if (is_fp80) x = LLVMBuildTrunc(c->llvm_builder, x, i80, "");
    if (is_float) x = LLVMBuildBitCast(c->llvm_builder, x, compile_type(c, type), "");
    if (narrow) {
        const bool is_signed = type_is_signed(*type);
        x = LLVMBuildIntCast2(c->llvm_builder, x, i32, is_signed, "");
        y = LLVMBuildIntCast2(c->llvm_builder, y, i32, is_signed, "");
    }

    LLVMValueRef new_val = apply_arith_op(c->llvm_builder, op, *type, x, y);
    if (narrow) new_val = LLVMBuildTrunc(c->llvm_builder, new_val, compile_type(c, type), "");

    LLVMValueRef desired = new_val;
    if (is_fp80) {
        desired = LLVMBuildBitCast(c->llvm_builder, desired, i80, "");
        desired = LLVMBuildZExt(c->llvm_builder, desired, mem, "");
    } else if (is_float) {
        desired = LLVMBuildBitCast(c->llvm_builder, desired, mem, "");
    }

    LLVMValueRef cas = LLVMBuildAtomicCmpXchg(c->llvm_builder, ptr, expected, desired, sc, sc, 0);
    LLVMSetAlignment(cas, align);
    LLVMSetWeak(cas, 1);
    LLVMValueRef seen = LLVMBuildExtractValue(c->llvm_builder, cas, 0, "");
    LLVMValueRef ok = LLVMBuildExtractValue(c->llvm_builder, cas, 1, "");
    LLVMBuildCondBr(c->llvm_builder, ok, done, loop);

    LLVMValueRef      vals[] = {init, seen};
    LLVMBasicBlockRef blocks[] = {entry, loop};
    LLVMAddIncoming(expected, vals, blocks, 2);

    LLVMPositionBuilderAtEnd(c->llvm_builder, done);
    return new_val;
}

LLVMValueRef compile_expr_unary(Compiler *c, Node_Unary *unary, bool ref) {
    Node *n = (Node *) unary;

    LLVMValueRef value = NULL;
    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_SUB:
        value = compile_expr(c, unary->value, false);
        set_debug_pos(c, n->token.pos);
        return compile_arith_op(c, &unary->value->type, value, NULL, n, unary->overload, n->token.kind);

    case TOKEN_MUL:
        value = compile_expr(c, unary->value, false);
        if (ref) {
            return value;
        }

        set_debug_pos(c, n->token.pos);
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), value, "");

    case TOKEN_BAND:
        return compile_expr(c, unary->value, true);

    case TOKEN_BNOT:
        value = compile_expr(c, unary->value, false);
        set_debug_pos(c, n->token.pos);
        return compile_arith_op(c, &unary->value->type, value, NULL, n, unary->overload, n->token.kind);

    case TOKEN_LNOT:
        value = compile_expr(c, unary->value, false);
        set_debug_pos(c, n->token.pos);
        return LLVMBuildXor(c->llvm_builder, value, LLVMConstInt(compile_type(c, &n->type), true, false), "");

    case TOKEN_SIZEOF:
        return LLVMConstInt(compile_type(c, &n->type), compile_sizeof(c, &unary->value->type), false);

    case TOKEN_OFFSETOF:
        return LLVMConstInt(compile_type(c, &n->type), n->token.as.integer, false);

    case TOKEN_DIRECTIVE_ATOMIC: {
        if (unary->value->kind == NODE_BINARY) {
            Node_Binary *assign = (Node_Binary *) unary->value;
            assert(token_kind_to_power(assign->node.token.kind) == POWER_SET);

            LLVMValueRef ptr = compile_expr(c, assign->lhs, true);
            value = compile_expr(c, assign->rhs, false);
            set_debug_pos(c, n->token.pos);

            if (assign->node.token.kind == TOKEN_SET) {
                value = LLVMBuildStore(c->llvm_builder, value, ptr);
                LLVMSetOrdering(value, LLVMAtomicOrderingSequentiallyConsistent);
                LLVMSetAlignment(value, compile_sizeof(c, &assign->lhs->type));
            } else {
                compile_atomic_arith_assign(
                    c,
                    assign->node.token.kind,
                    ptr,
                    value,
                    &assign->lhs->type,
                    LLVMABIAlignmentOfType(c->llvm_target_data, compile_type(c, &assign->lhs->type)));
            }
            return NULL;
        }

        value = compile_expr(c, unary->value, false);
        set_debug_pos(c, n->token.pos);
        LLVMSetOrdering(value, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMSetAlignment(value, compile_sizeof(c, &unary->value->type));
        return value;
    }

    default:
        unreachable();
    }
}

static inline bool is_empty_string(Node *n) {
    return n->kind == NODE_ATOM && n->token.kind == TOKEN_STRING && n->token.as.string.count == 0;
}

static LLVMValueRef get_or_put_backing_memory(Compiler *c, LLVMValueRef value) {
    if (LLVMGetInstructionOpcode(value) == LLVMLoad) {
        return undo_load(value);
    }

    LLVMTypeRef type = LLVMTypeOf(value);
    if (LLVMTypeIsSized(type)) {
        LLVMValueRef memory = compile_alloca(c, type);
        LLVMBuildStore(c->llvm_builder, value, memory);
        return memory;
    }
    return LLVMConstNull(LLVMPointerTypeInContext(c->llvm_context, 0));
}

static void compile_map_hash(Compiler *c, Pos pos, LLVMValueRef hasher, Type *value_type, LLVMValueRef value_ptr);

static void compile_map_hash_bytes(Compiler *c, Pos pos, LLVMValueRef hasher, LLVMValueRef data, LLVMValueRef count) {
    Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, c->hash__Hasher__bytes);
    assert(fn.type->kind == TYPE_FN);
    const Type_Fn *fn_spec = fn.type->spec.fn;

    Typed_LLVM_Value args[2] = {0};
    assert(len(args) == fn_spec->args_count);
    args[0].type = &fn_spec->args[0].type;
    args[0].value = hasher;

    args[1].type = &fn_spec->args[1].type;
    args[1].value = compile_alloca(c, compile_type(c, args[1].type));
    LLVMBuildStore(c->llvm_builder, data, args[1].value);
    LLVMBuildStore(
        c->llvm_builder,
        count,
        LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, args[1].type), args[1].value, 1, ""));

    args[1].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[1].type), args[1].value, "");
    set_debug_pos(c, pos);
    compile_call(c, fn, args, len(args), false);
}

static void
compile_map_hash_float(Compiler *c, Pos pos, LLVMValueRef hasher, Type *value_type, LLVMValueRef value_ptr) //
{
    Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(
        c, value_type->kind == TYPE_F32 ? c->hash__Hasher__float32 : c->hash__Hasher__float64);
    assert(fn.type->kind == TYPE_FN);
    const Type_Fn *fn_spec = fn.type->spec.fn;

    Typed_LLVM_Value args[2] = {0};
    assert(len(args) == fn_spec->args_count);
    args[0].type = &fn_spec->args[0].type;
    args[0].value = hasher;

    args[1].type = value_type;
    args[1].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, value_type), value_ptr, "");
    set_debug_pos(c, pos);
    compile_call(c, fn, args, len(args), false);
}

static void compile_map_hash_slice(
    Compiler *c, Pos pos, LLVMValueRef hasher, Type *element_type, LLVMValueRef data, LLVMValueRef count) //
{
    // Hash the count
    LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);
    compile_map_hash_bytes(c, pos, hasher, get_load_ptr(count), LLVMConstInt(i64, 8, true));

    // Integeral slices
    if ((type_is_scalar(*element_type) && !type_is_float(*element_type)) || element_type->kind == TYPE_ERROR) {
        if (!c->map_operators.hasheq) {
            c->map_operators.hasheq = ht_hasheq_type;
        }

        Map_Operator *mp = ht_get(&c->map_operators, *element_type);
        if (!mp || !mp->hash) {
            compile_map_hash_bytes(
                c,
                pos,
                hasher,
                data,
                LLVMBuildMul(c->llvm_builder, count, LLVMConstInt(i64, compile_sizeof(c, element_type), true), ""));
            return;
        }
    }

    LLVMBasicBlockRef before = LLVMGetInsertBlock(c->llvm_builder);
    LLVMBasicBlockRef loop = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef after = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBuildBr(c->llvm_builder, loop);

    // Loop
    LLVMPositionBuilderAtEnd(c->llvm_builder, loop);
    LLVMValueRef i = LLVMBuildPhi(c->llvm_builder, i64, "");
    LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
    LLVMAddIncoming(i, &zero, &before, 1);

    // Item
    LLVMValueRef item = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element_type), data, &i, 1, "");
    compile_map_hash(c, pos, hasher, element_type, item);

    LLVMValueRef one = LLVMConstInt(i64, 1, 0);
    LLVMValueRef next = LLVMBuildAdd(c->llvm_builder, i, one, "");
    LLVMValueRef cond = LLVMBuildICmp(c->llvm_builder, LLVMIntSLT, next, count, "");
    LLVMBuildCondBr(c->llvm_builder, cond, loop, after);
    LLVMAddIncoming(i, &next, &loop, 1);

    // After
    LLVMPositionBuilderAtEnd(c->llvm_builder, after);
}

static_assert(COUNT_TYPES == 32, "");
static void compile_map_hash(Compiler *c, Pos pos, LLVMValueRef hasher, Type *value_type, LLVMValueRef value_ptr) {
    if (value_type->ref) {
        compile_map_hash_bytes(
            c,
            pos,
            hasher,
            value_ptr,
            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), compile_sizeof(c, value_type), true));
        return;
    }

    if (!c->map_operators.hasheq) {
        c->map_operators.hasheq = ht_hasheq_type;
    }

    Map_Operator *mp = ht_get(&c->map_operators, *value_type);
    if (mp && mp->hash) {
        Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, mp->hash);
        assert(fn.type->kind == TYPE_FN);
        const Type_Fn *fn_spec = fn.type->spec.fn;

        assert(fn_spec->args_count >= 2);
        Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));
        args[0].type = &fn_spec->args[0].type;
        args[0].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[0].type), value_ptr, "");

        args[1].type = &fn_spec->args[1].type;
        args[1].value = hasher;

        compile_optional_arguments(c, args, fn_spec, pos);
        compile_call(c, fn, args, fn_spec->args_count, false);
        arena_reset(&temp_arena, args);
        return;
    }

    switch (value_type->kind) {
    case TYPE_BOOL:
    case TYPE_RUNE:

    case TYPE_S8:
    case TYPE_S16:
    case TYPE_S32:
    case TYPE_S64:

    case TYPE_U8:
    case TYPE_U16:
    case TYPE_U32:
    case TYPE_U64:
    case TYPE_INT:

    case TYPE_RAWPTR:
    case TYPE_FN:
    case TYPE_ENUM:
    case TYPE_ERROR:
        compile_map_hash_bytes(
            c,
            pos,
            hasher,
            value_ptr,
            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), compile_sizeof(c, value_type), true));
        break;

    case TYPE_F32:
    case TYPE_F64:
    case TYPE_FLOAT:
        compile_map_hash_float(c, pos, hasher, value_type, value_ptr);
        break;

    case TYPE_STRUCT: {
        const Type_Struct *spec = value_type->spec.structt;
        for (size_t i = 0; i < spec->fields_count; i++) {
            Type_Struct_Field *it = &spec->fields[i];
            compile_map_hash(c, pos, hasher, &it->type, compile_ptr_offset(c, value_ptr, it->offset));
        }
    } break;

    case TYPE_ARRAY: {
        LLVMTypeRef  i64 = LLVMInt64TypeInContext(c->llvm_context);
        LLVMValueRef count = compile_alloca(c, i64);
        LLVMBuildStore(c->llvm_builder, LLVMConstInt(i64, value_type->spec.array.count, true), count);
        compile_map_hash_slice(
            c, pos, hasher, value_type->spec.array.element, value_ptr, LLVMBuildLoad2(c->llvm_builder, i64, count, ""));
    } break;

    case TYPE_DYNAMIC_ARRAY: {
        LLVMValueRef data =
            LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), value_ptr, "");

        LLVMValueRef count = LLVMBuildLoad2(
            c->llvm_builder,
            LLVMInt64TypeInContext(c->llvm_context),
            LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, value_type), value_ptr, 1, ""),
            "");

        compile_map_hash_slice(c, pos, hasher, value_type->spec.dynamic_array.element, data, count);
    } break;

    case TYPE_SLICE: {
        LLVMValueRef data =
            LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), value_ptr, "");

        LLVMValueRef count = LLVMBuildLoad2(
            c->llvm_builder,
            LLVMInt64TypeInContext(c->llvm_context),
            LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, value_type), value_ptr, 1, ""),
            "");

        compile_map_hash_slice(c, pos, hasher, value_type->spec.slice.element, data, count);
    } break;

    case TYPE_STRING: {
        Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, c->hash__Hasher__bytes);
        assert(fn.type->kind == TYPE_FN);
        const Type_Fn *fn_spec = fn.type->spec.fn;

        Typed_LLVM_Value args[2] = {0};
        assert(len(args) == fn_spec->args_count);
        args[0].type = &fn_spec->args[0].type;
        args[0].value = hasher;

        args[1].type = &fn_spec->args[1].type;
        args[1].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[1].type), value_ptr, "");
        set_debug_pos(c, pos);
        compile_call(c, fn, args, len(args), false);
    } break;

    default:
        unreachable();
        break;
    }
}

typedef struct {
    Pos  pos;
    bool checked;
    bool skip_next_short_circuit;

    LLVMValueRef result; // The variable
    LLVMValueRef result_value;

    LLVMBasicBlockRef end;
} Map_Equal_Compiler;

static void
compile_map_equal(Compiler *c, Map_Equal_Compiler *mec, LLVMValueRef lhs_ptr, LLVMValueRef rhs_ptr, Type *type);

static void mec_check_begin(Compiler *c, Map_Equal_Compiler *mec) {
    if (mec->skip_next_short_circuit) {
        mec->skip_next_short_circuit = false;
        return;
    }

    if (mec->checked) {
        if (!mec->end) {
            mec->end = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        }

        LLVMBasicBlockRef if_true = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBuildCondBr(c->llvm_builder, mec->result_value, if_true, mec->end);
        LLVMPositionBuilderAtEnd(c->llvm_builder, if_true);
    }
}

static void mec_check_end(Compiler *c, Map_Equal_Compiler *mec, LLVMValueRef result) {
    LLVMBuildStore(c->llvm_builder, result, mec->result);
    mec->result_value = result;
    mec->checked = true;
}

static void
mec_check_bytes(Compiler *c, Map_Equal_Compiler *mec, LLVMValueRef lhs, LLVMValueRef rhs, LLVMValueRef count) //
{
    mec_check_begin(c, mec);
    LLVMValueRef fn = compile_fn(c, c->C__memcmp);
    assert(c->C__memcmp->node.type.kind == TYPE_FN);
    const Type_Fn *fn_spec = c->C__memcmp->node.type.spec.fn;

    LLVMValueRef args[3] = {lhs, rhs, count};
    assert(len(args) == fn_spec->args_count);

    LLVMValueRef result =
        LLVMBuildCall2(c->llvm_builder, fn_signature(c, c->C__memcmp->node.type), fn, args, len(args), "");
    result =
        LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, result, LLVMConstNull(compile_type(c, fn_spec->return_type)), "");
    mec_check_end(c, mec, result);
}

static void mec_check_slice(
    Compiler           *c,
    Map_Equal_Compiler *mec,
    Type               *element_type,
    LLVMValueRef        lhs_ptr,
    LLVMValueRef        rhs_ptr,
    i64                 array_count // Pass -1 if not array
) {
    LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);
    LLVMTypeRef ptr = LLVMPointerTypeInContext(c->llvm_context, 0);

    LLVMValueRef count = NULL;
    if (array_count == -1) {
        mec_check_begin(c, mec);
        LLVMValueRef lhs_count = LLVMBuildLoad2(
            c->llvm_builder, i64, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, lhs_ptr, 1, ""), "");
        LLVMValueRef rhs_count = LLVMBuildLoad2(
            c->llvm_builder, i64, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, rhs_ptr, 1, ""), "");
        mec_check_end(c, mec, LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, lhs_count, rhs_count, ""));

        mec_check_begin(c, mec);
        lhs_ptr = LLVMBuildLoad2(
            c->llvm_builder, ptr, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, lhs_ptr, 0, ""), "");
        rhs_ptr = LLVMBuildLoad2(
            c->llvm_builder, ptr, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, rhs_ptr, 0, ""), "");
        count = lhs_count;
        mec->skip_next_short_circuit = true;
    }

    if ((type_is_scalar(*element_type) && !type_is_float(*element_type)) || element_type->kind == TYPE_ERROR) {
        if (!c->map_operators.hasheq) {
            c->map_operators.hasheq = ht_hasheq_type;
        }

        Map_Operator *mp = ht_get(&c->map_operators, *element_type);
        if (!mp || !mp->compare) {
            if (array_count == -1) {
                count =
                    LLVMBuildMul(c->llvm_builder, count, LLVMConstInt(i64, compile_sizeof(c, element_type), true), "");
            } else {
                count = LLVMConstInt(i64, array_count * compile_sizeof(c, element_type), true);
            }
            mec_check_bytes(c, mec, lhs_ptr, rhs_ptr, count);
            return;
        }
    }

    if (!count) {
        assert(array_count != -1);
        count = LLVMConstInt(i64, array_count, true);
    }

    mec_check_begin(c, mec);
    LLVMBasicBlockRef before = LLVMGetInsertBlock(c->llvm_builder);
    LLVMBasicBlockRef loop = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef after = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBuildBr(c->llvm_builder, loop);

    // Loop
    LLVMPositionBuilderAtEnd(c->llvm_builder, loop);
    LLVMValueRef i = LLVMBuildPhi(c->llvm_builder, i64, "");
    LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
    LLVMAddIncoming(i, &zero, &before, 1);

    // Item
    LLVMValueRef lhs_item = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element_type), lhs_ptr, &i, 1, "");
    LLVMValueRef rhs_item = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element_type), rhs_ptr, &i, 1, "");
    mec->skip_next_short_circuit = true;
    compile_map_equal(c, mec, lhs_item, rhs_item, element_type);

    LLVMBasicBlockRef after_mec_equal = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    if (!mec->end) {
        mec->end = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    }
    LLVMBuildCondBr(c->llvm_builder, mec->result_value, after_mec_equal, mec->end);
    LLVMPositionBuilderAtEnd(c->llvm_builder, after_mec_equal);

    LLVMValueRef one = LLVMConstInt(i64, 1, 0);
    LLVMValueRef next = LLVMBuildAdd(c->llvm_builder, i, one, "");
    LLVMValueRef cond = LLVMBuildICmp(c->llvm_builder, LLVMIntSLT, next, count, "");
    LLVMBuildCondBr(c->llvm_builder, cond, loop, after);
    LLVMAddIncoming(i, &next, &after_mec_equal, 1);

    // After
    LLVMPositionBuilderAtEnd(c->llvm_builder, after);
}

static_assert(COUNT_TYPES == 32, "");
static void
compile_map_equal(Compiler *c, Map_Equal_Compiler *mec, LLVMValueRef lhs_ptr, LLVMValueRef rhs_ptr, Type *type) //
{
    if (type->ref) {
        mec_check_begin(c, mec);
        LLVMTypeRef llvm = compile_type(c, type);
        mec_check_end(
            c,
            mec,
            LLVMBuildICmp(
                c->llvm_builder,
                LLVMIntEQ,
                LLVMBuildLoad2(c->llvm_builder, llvm, lhs_ptr, ""),
                LLVMBuildLoad2(c->llvm_builder, llvm, rhs_ptr, ""),
                ""));
        return;
    }

    if (!type_eq(*type, (Type) {.kind = TYPE_STRING})) {
        Map_Operator *mp = ht_get(&c->map_operators, *type);
        if (mp && mp->compare) {
            mec_check_begin(c, mec);
            Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, mp->compare);
            assert(fn.type->kind == TYPE_FN);
            const Type_Fn *fn_spec = fn.type->spec.fn;

            assert(fn_spec->args_count >= 2);
            Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));
            args[0].type = &fn_spec->args[0].type;
            args[0].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[0].type), lhs_ptr, "");

            args[1].type = &fn_spec->args[1].type;
            args[1].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[1].type), rhs_ptr, "");

            compile_optional_arguments(c, args, fn_spec, mec->pos);
            LLVMValueRef diff = compile_call(c, fn, args, fn_spec->args_count, false);
            arena_reset(&temp_arena, args);

            mec_check_end(
                c,
                mec,
                LLVMBuildICmp(
                    c->llvm_builder, LLVMIntEQ, diff, LLVMConstNull(compile_type(c, fn_spec->return_type)), ""));
            return;
        }
    }

    switch (type->kind) {
    case TYPE_BOOL:
    case TYPE_RUNE:

    case TYPE_S8:
    case TYPE_S16:
    case TYPE_S32:
    case TYPE_S64:

    case TYPE_U8:
    case TYPE_U16:
    case TYPE_U32:
    case TYPE_U64:
    case TYPE_INT:

    case TYPE_RAWPTR:
    case TYPE_FN:
    case TYPE_ENUM:
    case TYPE_ERROR: {
        mec_check_begin(c, mec);
        LLVMTypeRef llvm = compile_type(c, type);
        mec_check_end(
            c,
            mec,
            LLVMBuildICmp(
                c->llvm_builder,
                LLVMIntEQ,
                LLVMBuildLoad2(c->llvm_builder, llvm, lhs_ptr, ""),
                LLVMBuildLoad2(c->llvm_builder, llvm, rhs_ptr, ""),
                ""));
    } break;

    case TYPE_F32:
    case TYPE_F64:
    case TYPE_FLOAT:
        mec_check_begin(c, mec);
        LLVMTypeRef llvm = compile_type(c, type);
        mec_check_end(
            c,
            mec,
            LLVMBuildFCmp(
                c->llvm_builder,
                LLVMRealOEQ,
                LLVMBuildLoad2(c->llvm_builder, llvm, lhs_ptr, ""),
                LLVMBuildLoad2(c->llvm_builder, llvm, rhs_ptr, ""),
                ""));
        break;

    case TYPE_STRUCT: {
        const Type_Struct *spec = type->spec.structt;
        for (size_t i = 0; i < spec->fields_count; i++) {
            Type_Struct_Field *it = &spec->fields[i];
            compile_map_equal(
                c,
                mec,
                compile_ptr_offset(c, lhs_ptr, it->offset),
                compile_ptr_offset(c, rhs_ptr, it->offset),
                &it->type);
        }
    } break;

    case TYPE_ARRAY:
        mec_check_slice(c, mec, type->spec.array.element, lhs_ptr, rhs_ptr, type->spec.array.count);
        break;

    case TYPE_DYNAMIC_ARRAY:
        mec_check_slice(c, mec, type->spec.dynamic_array.element, lhs_ptr, rhs_ptr, -1);
        break;

    case TYPE_SLICE:
        mec_check_slice(c, mec, type->spec.slice.element, lhs_ptr, rhs_ptr, -1);
        break;

    case TYPE_STRING: {
        Type element_type = {.kind = TYPE_U8};
        mec_check_slice(c, mec, &element_type, lhs_ptr, rhs_ptr, -1);
    } break;

    default:
        unreachable();
    }
}

LLVMValueRef compile_expr_binary(Compiler *c, Node_Binary *binary) {
    LLVMTypeRef i64_type = LLVMInt64TypeInContext(c->llvm_context);
    LLVMTypeRef ptr_type = LLVMPointerTypeInContext(c->llvm_context, 0);

    Node *n = (Node *) binary;
    if (binary->trait_check) {
        LLVMValueRef value = LLVMBuildLoad2(c->llvm_builder, ptr_type, compile_expr(c, binary->trait_check, true), "");

        LLVMValueRef expected = NULL;
        if (binary->trait_check_type) {
            expected = compile_type_info(c, binary->trait_check_type);
        } else {
            expected = LLVMConstNull(ptr_type);
        }

        return LLVMBuildICmp(c->llvm_builder, n->token.kind == TOKEN_EQ ? LLVMIntEQ : LLVMIntNE, value, expected, "");
    }

    if (binary->union_check) {
        LLVMValueRef value = LLVMBuildLoad2(c->llvm_builder, i64_type, compile_expr(c, binary->union_check, true), "");
        return LLVMBuildICmp(
            c->llvm_builder,
            n->token.kind == TOKEN_EQ ? LLVMIntEQ : LLVMIntNE,
            value,
            LLVMConstInt(i64_type, binary->union_check_index, true),
            "");
    }

    if (binary->error_check) {
        LLVMValueRef value = compile_expr(c, binary->error_check, false);
        return LLVMBuildICmp(
            c->llvm_builder,
            n->token.kind == TOKEN_EQ ? LLVMIntEQ : LLVMIntNE,
            LLVMBuildLShr(c->llvm_builder, value, LLVMConstInt(i64_type, 32, true), ""),
            LLVMConstInt(i64_type, binary->error_check_index, true),
            "");
    }

    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_ADD:
    case TOKEN_SUB:
    case TOKEN_MUL:
    case TOKEN_DIV:
    case TOKEN_MOD:

    case TOKEN_SHL:
    case TOKEN_SHR:
    case TOKEN_BOR:
    case TOKEN_BAND:
    case TOKEN_BXOR: {
        LLVMValueRef lhs = compile_expr(c, binary->lhs, false);
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        return compile_arith_op(c, &binary->lhs->type, lhs, rhs, n, binary->overload, n->token.kind);
    }

    case TOKEN_ADD_SET:
    case TOKEN_SUB_SET:
    case TOKEN_MUL_SET:
    case TOKEN_DIV_SET:
    case TOKEN_MOD_SET:

    case TOKEN_SHL_SET:
    case TOKEN_SHR_SET:
    case TOKEN_BOR_SET:
    case TOKEN_BAND_SET:
    case TOKEN_BXOR_SET: {
        const size_t group_values_count_save = c->group_values.count;
        const size_t group_count = binary->lhs->type.kind == TYPE_GROUP ? binary->lhs->type.spec.group.count : 0;

        const size_t group_values_ptr_start = c->group_values.count;
        LLVMValueRef ptr = compile_expr(c, binary->lhs, true);

        const size_t group_values_lhs_start = c->group_values.count;
        LLVMValueRef lhs = NULL;
        if (group_count) {
            assert(c->group_values.count == group_values_count_save + group_count);
            for (size_t i = 0; i < group_count; i++) {
                LLVMValueRef ptr = c->group_values.data[group_values_ptr_start + i];
                Type        *type = &binary->lhs->type.spec.group.data[i];
                da_push(&c->group_values, LLVMBuildLoad2(c->llvm_builder, compile_type(c, type), ptr, ""));
            }
            assert(c->group_values.count == group_values_count_save + group_count * 2);
        } else {
            lhs = LLVMBuildLoad2(c->llvm_builder, compile_type(c, &binary->lhs->type), ptr, "");
        }

        const size_t group_values_rhs_start = c->group_values.count;
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        set_debug_pos(c, n->token.pos);
        if (group_count) {
            assert(c->group_values.count == group_values_count_save + group_count * 3);
            for (size_t i = 0; i < group_count; i++) {
                Type        *it = &binary->lhs->type.spec.group.data[i];
                LLVMValueRef ptr = c->group_values.data[group_values_ptr_start + i];
                LLVMValueRef lhs = c->group_values.data[group_values_lhs_start + i];
                LLVMValueRef rhs = c->group_values.data[group_values_rhs_start + i];
                LLVMBuildStore(
                    c->llvm_builder, compile_arith_op(c, it, lhs, rhs, n, binary->overloads[i], n->token.kind), ptr);
            }
        } else {
            LLVMBuildStore(
                c->llvm_builder,
                compile_arith_op(c, &binary->lhs->type, lhs, rhs, n, binary->overload, n->token.kind),
                ptr);
        }

        c->group_values.count = group_values_count_save;
        return NULL;
    }

    case TOKEN_GT:
    case TOKEN_GE:
    case TOKEN_LT:
    case TOKEN_LE:
    case TOKEN_EQ:
    case TOKEN_NE:
    case TOKEN_LXOR: {
        // Empty string comparison optimization
        if (type_eq(binary->lhs->type, (Type) {.kind = TYPE_STRING}) &&
            (n->token.kind == TOKEN_EQ || n->token.kind == TOKEN_NE)) //
        {
            LLVMValueRef check_empty = NULL;
            if (is_empty_string(binary->lhs)) {
                check_empty = compile_expr(c, binary->rhs, false);
            } else if (is_empty_string(binary->rhs)) {
                check_empty = compile_expr(c, binary->lhs, false);
            }

            if (check_empty) {
                LLVMValueRef count = LLVMBuildExtractValue(c->llvm_builder, check_empty, 1, "");
                return LLVMBuildICmp(
                    c->llvm_builder,
                    n->token.kind == TOKEN_EQ ? LLVMIntEQ : LLVMIntNE,
                    count,
                    LLVMConstNull(i64_type),
                    "");
            }
        }

        LLVMValueRef lhs = compile_expr(c, binary->lhs, false);
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        return compile_arith_op(c, &binary->lhs->type, lhs, rhs, n, binary->overload, n->token.kind);
    }

    case TOKEN_SET: {
        const size_t group_values_count_save = c->group_values.count;

        LLVMValueRef lhs = compile_expr(c, binary->lhs, true);
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        set_debug_pos(c, n->token.pos);

        LLVMValueRef result = NULL;
        if (binary->lhs->type.kind == TYPE_GROUP) {
            const size_t count = binary->lhs->type.spec.group.count;
            assert(c->group_values.count == group_values_count_save + count * 2);
            for (size_t i = 0; i < count; i++) {
                Node *lhs = get_node_from_group(binary->lhs, i, NULL);
                if (lhs->kind == NODE_ATOM && lhs->token.kind == TOKEN_IDENT && sv_match(lhs->token.sv, "_")) {
                    continue;
                }

                LLVMValueRef ptr = c->group_values.data[group_values_count_save + i];
                LLVMValueRef value = c->group_values.data[group_values_count_save + count + i];
                LLVMBuildStore(c->llvm_builder, value, ptr);
            }
        } else {
            if (binary->lhs->kind == NODE_ATOM && binary->lhs->token.kind == TOKEN_IDENT &&
                sv_match(binary->lhs->token.sv, "_")) //
            {
                // Pass
            } else {
                result = LLVMBuildStore(c->llvm_builder, rhs, lhs);
            }
        }

        c->group_values.count = group_values_count_save;
        return result;
    }

    case TOKEN_LOR: {
        LLVMValueRef lhs = compile_expr(c, binary->lhs, false);

        LLVMBasicBlockRef lhs_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBasicBlockRef rhs_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBasicBlockRef merge_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBuildCondBr(c->llvm_builder, lhs, lhs_block, rhs_block);

        // Short circuit if lhs is true
        LLVMPositionBuilderAtEnd(c->llvm_builder, lhs_block);
        LLVMBuildBr(c->llvm_builder, merge_block);

        // Check rhs if lhs is false
        LLVMPositionBuilderAtEnd(c->llvm_builder, rhs_block);
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        rhs_block = LLVMGetInsertBlock(c->llvm_builder);
        LLVMBuildBr(c->llvm_builder, merge_block);

        // Merge
        LLVMPositionBuilderAtEnd(c->llvm_builder, merge_block);
        LLVMValueRef      phi_values[] = {lhs, rhs};
        LLVMBasicBlockRef phi_blocks[] = {lhs_block, rhs_block};
        LLVMValueRef      phi = LLVMBuildPhi(c->llvm_builder, compile_type(c, &n->type), "");
        LLVMAddIncoming(phi, phi_values, phi_blocks, len(phi_values));
        return phi;
    }

    case TOKEN_LAND: {
        LLVMValueRef lhs = compile_expr(c, binary->lhs, false);

        LLVMBasicBlockRef lhs_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBasicBlockRef rhs_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBasicBlockRef merge_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBuildCondBr(c->llvm_builder, lhs, rhs_block, lhs_block);

        // Short circuit if lhs is false
        LLVMPositionBuilderAtEnd(c->llvm_builder, lhs_block);
        LLVMBuildBr(c->llvm_builder, merge_block);

        // Check rhs if lhs is true
        LLVMPositionBuilderAtEnd(c->llvm_builder, rhs_block);
        LLVMValueRef rhs = compile_expr(c, binary->rhs, false);
        rhs_block = LLVMGetInsertBlock(c->llvm_builder);
        LLVMBuildBr(c->llvm_builder, merge_block);

        // Merge
        LLVMPositionBuilderAtEnd(c->llvm_builder, merge_block);
        LLVMValueRef      phi_values[] = {lhs, rhs};
        LLVMBasicBlockRef phi_blocks[] = {lhs_block, rhs_block};
        LLVMValueRef      phi = LLVMBuildPhi(c->llvm_builder, compile_type(c, &n->type), "");
        LLVMAddIncoming(phi, phi_values, phi_blocks, len(phi_values));
        return phi;
    }

    case TOKEN_MAP: {
        LLVMValueRef lhs = get_or_put_backing_memory(c, compile_expr(c, binary->lhs, false));
        const Pos    pos = get_leftmost_token_of_node(n).pos;

        if (n->token.as.integer == 0) {
            set_debug_pos(c, pos);
            LLVMValueRef hasher = NULL;
            if (binary->rhs) {
                hasher = compile_expr(c, binary->rhs, false);
            } else {
                hasher = compile_alloca(c, compile_type(c, &c->hasher_type));
                LLVMBuildStore(c->llvm_builder, LLVMConstNull(compile_type(c, &c->hasher_type)), hasher);
            }
            compile_map_hash(c, pos, hasher, &binary->lhs->type, lhs);

            if (binary->rhs) {
                return NULL;
            }

            Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, c->hash__Hasher__finish);
            assert(fn.type->kind == TYPE_FN);
            const Type_Fn *fn_spec = fn.type->spec.fn;

            Typed_LLVM_Value args[1] = {0};
            assert(len(args) == fn_spec->args_count);
            args[0].type = &fn_spec->args[0].type;
            args[0].value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, args[0].type), hasher, "");

            set_debug_pos(c, pos);
            return compile_call(c, fn, args, len(args), false);
        }

        if (n->token.as.integer == 1) {
            LLVMValueRef rhs = get_or_put_backing_memory(c, compile_expr(c, binary->rhs, false));
            set_debug_pos(c, pos);

            Map_Equal_Compiler mec = {0};
            mec.pos = pos;
            mec.result = compile_alloca(c, compile_type(c, &n->type));
            LLVMBuildStore(c->llvm_builder, LLVMConstInt(compile_type(c, &n->type), true, true), mec.result);
            compile_map_equal(c, &mec, lhs, rhs, &binary->lhs->type);

            if (mec.end) {
                LLVMBuildBr(c->llvm_builder, mec.end);
                LLVMPositionBuilderAtEnd(c->llvm_builder, mec.end);
            }
            return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), mec.result, "");
        }

        unreachable();
    }

    default:
        unreachable();
        break;
    }
}

LLVMValueRef compile_expr_member(Compiler *c, Node_Member *member, bool ref) {
    Node *n = (Node *) member;
    if (member->is_enum) {
        return LLVMConstInt(compile_type(c, &n->type), i64_from_int128(member->enum_value), type_is_signed(n->type));
    }

    if (member->lhs->type.kind == TYPE_MODULE) {
        return compile_ident(c, n, member->module_access_definition, ref);
    }

    if (member->method && member->lhs->type.is_meta) {
        return compile_fn(c, member->method);
    }

    if (type_meta_kind_eq(member->lhs->type, TYPE_TRAIT) && member->trait_impl) {
        return compile_trait_impl(c, member->trait_impl);
    }

    LLVMValueRef lhs = NULL;
    LLVMTypeRef  lhs_type = NULL;
    if (member->lhs->type.ref) {
        lhs = compile_expr(c, member->lhs, false);
        set_debug_pos(c, n->token.pos);

        LLVMTypeRef llvm_type_ptr = LLVMPointerTypeInContext(c->llvm_context, 0);
        for (size_t i = 1; i < member->lhs->type.ref; i++) {
            lhs = LLVMBuildLoad2(c->llvm_builder, llvm_type_ptr, lhs, "");
        }

        Type type = type_without_ref(member->lhs->type);
        compile_type(c, &type);
        lhs_type = compile_type(c, &type);
    } else {
        lhs = compile_expr(c, member->lhs, !member->method);
        lhs_type = compile_type(c, &member->lhs->type);
        set_debug_pos(c, n->token.pos);
    }

    if (member->method) {
        assert(member->method->node.type.kind == TYPE_FN);
        const Type_Fn *spec = member->method->node.type.spec.fn;

        assert(spec->args_count);
        const size_t expected_ref = spec->args[0].type.ref;
        const size_t actual_ref = member->lhs->type.ref;

        LLVMValueRef value = lhs;
        if (actual_ref < expected_ref) {
            value = undo_load(value);
        } else if (actual_ref > expected_ref) {
            for (size_t i = expected_ref; i + 1 < actual_ref; i++) {
                value = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), value, "");
            }
            value = LLVMBuildLoad2(c->llvm_builder, compile_type(c, &member->lhs->type), value, "");
        }

        cg_set(c, member, value);
        return compile_fn(c, member->method);
    }

    if (member->is_swizzle) {
        LLVMValueRef result = NULL;
        LLVMTypeRef  i32_type = LLVMInt32TypeInContext(c->llvm_context);
        Type        *element = member->lhs->type.spec.array.element;
        if (n->token.sv.count == 1) {
            LLVMValueRef indices[] = {LLVMConstInt(i32_type, swizzle_index(*n->token.sv.data), true)};
            result = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element), lhs, indices, len(indices), "");
        } else {
            LLVMValueRef *indices = arena_alloc(&temp_arena, n->token.sv.count * sizeof(*indices));
            for (size_t i = 0; i < n->token.sv.count; i++) {
                indices[i] = LLVMConstInt(i32_type, swizzle_index(n->token.sv.data[i]), true);
            }

            result = compile_alloca(c, compile_type(c, &n->type));
            if (type_is_compound(*element)) {
                for (size_t i = 0; i < n->token.sv.count; i++) {
                    LLVMValueRef dst = result;
                    if (i) {
                        LLVMValueRef indices[] = {LLVMConstInt(i32_type, i, true)};
                        dst = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element), dst, indices, len(indices), "");
                    }

                    LLVMValueRef src =
                        LLVMBuildGEP2(c->llvm_builder, compile_type(c, element), lhs, &indices[i], 1, "");
                    LLVMBuildStore(
                        c->llvm_builder, LLVMBuildLoad2(c->llvm_builder, compile_type(c, element), src, ""), dst);
                }
            } else {
                lhs = compile_vector_load(c, lhs, compile_type(c, element), member->lhs->type.spec.array.count, lhs);
                lhs = LLVMBuildShuffleVector(
                    c->llvm_builder,
                    lhs,
                    LLVMGetUndef(LLVMTypeOf(lhs)),
                    LLVMConstVector(indices, n->token.sv.count),
                    "");
                compile_vector_store(c, result, lhs, compile_type(c, element), n->token.sv.count, result);
            }

            arena_reset(&temp_arena, indices);
        }

        return ref ? result : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), result, "");
    }

    if (member->lhs->type.kind == TYPE_UNION && member->lhs->type.spec.unionn->definition->is_c_union) {
        return ref ? lhs : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), lhs, "");
    }

    if (member->is_trait) {
        cg_set(c, member, LLVMBuildLoad2(c->llvm_builder, c->llvm_trait_type, lhs, ""));

        LLVMTypeRef  ptr_type = LLVMPointerTypeInContext(c->llvm_context, 0);
        LLVMValueRef impl =
            LLVMBuildLoad2(c->llvm_builder, ptr_type, LLVMBuildStructGEP2(c->llvm_builder, lhs_type, lhs, 2, ""), "");

        // Impl check
        if (c->optimization_level != O3) {
            LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

            LLVMValueRef check = LLVMBuildICmp(c->llvm_builder, LLVMIntNE, impl, LLVMConstNull(ptr_type), "");
            LLVMBuildCondBr(c->llvm_builder, check, success, failure);

            // Failure
            LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
            compile_panic(
                c, get_leftmost_token_of_node(n).pos, CONTRACT_PANIC_NULL_TRAIT_METHOD_ACCESS, NULL, NULL, NULL);

            // Success
            LLVMPositionBuilderAtEnd(c->llvm_builder, success);
        }

        LLVMValueRef indices[] = {LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), member->trait_method, true)};
        return LLVMBuildLoad2(
            c->llvm_builder, ptr_type, LLVMBuildGEP2(c->llvm_builder, ptr_type, impl, indices, len(indices), ""), "");
    }

    if (member->rhs) {
        // Check if tag matches
        if (c->optimization_level != O3) {
            LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

            LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);
            if (member->lhs->type.kind == TYPE_TRAIT) {
                LLVMValueRef actual = compile_load_if_not_null(c, lhs);
                LLVMValueRef expected = compile_type_info(c, &n->type);

                LLVMValueRef check = LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, actual, expected, "");
                LLVMBuildCondBr(c->llvm_builder, check, success, failure);

                // Failure
                LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
                compile_panic(
                    c,
                    member->dot.pos,
                    CONTRACT_PANIC_TRAIT_TYPE_MISMATCH,
                    LLVMBuildPtrToInt(c->llvm_builder, actual, i64, ""),
                    LLVMBuildPtrToInt(c->llvm_builder, expected, i64, ""),
                    NULL);
            } else if (member->lhs->type.kind == TYPE_ERROR) {
                LLVMValueRef lhs_value = lhs;
                if (LLVMGetTypeKind(LLVMTypeOf(lhs_value)) == LLVMPointerTypeKind) {
                    lhs_value = LLVMBuildLoad2(c->llvm_builder, i64, lhs_value, "");
                }

                LLVMTypeRef  i32 = LLVMInt32TypeInContext(c->llvm_context);
                LLVMValueRef actual = compile_cast(
                    c, LLVMBuildLShr(c->llvm_builder, lhs_value, LLVMConstInt(i64, 32, false), ""), i32, false, false);
                LLVMValueRef expected = LLVMConstInt(i32, n->type.spec.enumm.definition->error_enums_list_index, true);

                LLVMValueRef check = LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, actual, expected, "");
                LLVMBuildCondBr(c->llvm_builder, check, success, failure);

                // Failure
                LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
                compile_panic(
                    c,
                    member->dot.pos,
                    CONTRACT_PANIC_ERROR_TYPE_MISMATCH,
                    compile_cast(c, actual, i64, false, true),
                    compile_cast(c, expected, i64, false, true),
                    NULL);
            } else if (member->union_index) {
                LLVMValueRef actual = LLVMBuildLoad2(c->llvm_builder, i64, lhs, "");
                LLVMValueRef expected = LLVMConstInt(i64, member->union_index, true);

                LLVMValueRef check = LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, actual, expected, "");
                LLVMBuildCondBr(c->llvm_builder, check, success, failure);

                // Failure
                LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
                compile_panic(
                    c,
                    member->dot.pos,
                    CONTRACT_PANIC_UNION_TYPE_MISMATCH,
                    actual,
                    expected,
                    LLVMBuildPtrToInt(c->llvm_builder, compile_type_info(c, &member->lhs->type), i64, ""));
            } else {
                unreachable();
            }

            // Success
            LLVMPositionBuilderAtEnd(c->llvm_builder, success);
        }

        LLVMValueRef payload = lhs;
        if (member->lhs->type.kind != TYPE_ERROR) {
            payload = LLVMBuildStructGEP2(c->llvm_builder, lhs_type, lhs, 1, "");
        }

        if (member->lhs->type.kind == TYPE_TRAIT) {
            payload = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), payload, "");
        }

        if (ref) {
            return payload;
        }
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), payload, "");
    }

    if (member->lhs->type.kind == TYPE_ARRAY) {
        switch (member->field_index) {
        case 0:
            return lhs;

        case 1:
            return LLVMConstInt(compile_type(c, &n->type), member->lhs->type.spec.array.count, type_is_signed(n->type));

        default:
            unreachable();
        }
    }

    LLVMValueRef ptr = LLVMBuildStructGEP2(c->llvm_builder, lhs_type, lhs, member->field_index, "");
    if (ref) {
        return ptr;
    }
    return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), ptr, "");
}

LLVMValueRef compile_expr_interpolation(Compiler *c, Node_Interpolation *interpolation, bool ref) {
    Node *n = (Node *) interpolation;
    assert(!interpolation->is_constant);

    if (interpolation->do_not_allocate) {
        if (interpolation->children_count > 1) {
            LLVMValueRef marker = LLVMConstInt(
                compile_type(c, &c->interpolation_marker_type),
                interpolation->children_count - 1, // Do not count the marker
                type_is_signed(c->interpolation_marker_type));

            LLVMValueRef memory = compile_alloca(c, compile_type(c, &c->format_type));
            LLVMBuildStore(c->llvm_builder, compile_type_info(c, &c->interpolation_marker_type), memory);
            LLVMBuildStore(
                c->llvm_builder,
                marker,
                LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &c->format_type), memory, 1, ""));

            da_push(&c->group_values, LLVMBuildLoad2(c->llvm_builder, compile_type(c, &c->format_type), memory, ""));
        }

        ll_foreach(it, &interpolation->children) {
            da_push(&c->group_values, compile_expr(c, it, false));
        }
        return NULL;
    }

    LLVMTypeRef  element_type = compile_type(c, &c->format_type);
    LLVMValueRef memory = compile_alloca(c, LLVMArrayType(element_type, interpolation->children_count));

    size_t iota = 0;
    ll_foreach(it, &interpolation->children) {
        LLVMValueRef value = compile_expr(c, it, false);
        LLVMValueRef indices[] = {LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), iota++, true)};
        LLVMValueRef ptr = LLVMBuildGEP2(c->llvm_builder, element_type, memory, indices, len(indices), "");
        LLVMBuildStore(c->llvm_builder, value, ptr);
    }

    LLVMValueRef slice = compile_alloca(c, c->llvm_slice_type);
    LLVMBuildStore(c->llvm_builder, memory, slice);
    LLVMBuildStore(
        c->llvm_builder,
        LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), interpolation->children_count, true),
        LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, slice, 1, ""));

    LLVMValueRef value = LLVMBuildLoad2(c->llvm_builder, c->llvm_slice_type, slice, "");
    assert(type_kind_eq(n->type, TYPE_UNION));
    return compile_cast_to_union(c, compile_type(c, &n->type), 1 + interpolation->is_constant, value, ref);
}

LLVMValueRef compile_expr_compound(Compiler *c, Node_Compound *compound, bool ref) {
    Node *n = (Node *) compound;
    Type  n_type = n->type;
    if (n->type.kind == TYPE_SLICE) {
        n_type = (Type) {
            .kind = TYPE_ARRAY,
            .spec.array.count = compound->slice_literal_array_count,
            .spec.array.element = n_type.spec.slice.element,
        };
        compile_type(c, &n_type);
    }

    if (compound->is_not_compound) {
        Node *expr = compound->children.head;
        if (expr && expr->kind == NODE_BINARY && expr->token.kind == TOKEN_SET) {
            expr = ((Node_Binary *) expr)->rhs;
        }

        LLVMValueRef memory = compile_alloca(c, compile_type(c, &n_type));
        LLVMBuildStore(
            c->llvm_builder, expr ? compile_expr(c, expr, false) : LLVMConstNull(compile_type(c, &n_type)), memory);
        if (expr && type_is_union(n->type, true)) {
            const size_t total = compile_sizeof(c, &n->type);
            const size_t stored = compile_sizeof(c, &expr->type);
            const size_t left = total - stored;
            if (left) {
                LLVMTypeRef i8 = LLVMInt8TypeInContext(c->llvm_context);
                LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);

                LLVMValueRef indices[] = {LLVMConstInt(i64, stored, true)};
                LLVMBuildStore(
                    c->llvm_builder,
                    LLVMConstNull(LLVMArrayType(i8, left)),
                    LLVMBuildGEP2(c->llvm_builder, i8, memory, indices, len(indices), ""));
            }
        }
        return ref ? memory : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n_type), memory, "");
    }

    LLVMValueRef memory = compile_alloca(c, compile_type(c, &n_type));
    LLVMBuildStore(c->llvm_builder, LLVMConstNull(compile_type(c, &n_type)), memory);

    size_t ordered_iota = 0;
    for (Node *iter = compound->children.head; iter; iter = iter->next) {
        size_t it_iota = 0;
        Node  *it = iter;
        if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
            Node_Binary *it_binary = (Node_Binary *) it;
            it_iota = it->token.as.integer;
            it = it_binary->rhs;
        } else {
            it_iota = ordered_iota++;
        }

        LLVMValueRef ptr = NULL;
        if (n_type.kind == TYPE_STRUCT) {
            ptr = LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &n_type), memory, it_iota, "");
        } else if (n_type.kind == TYPE_ARRAY) {
            LLVMTypeRef  element_type = compile_type(c, n_type.spec.array.element);
            LLVMValueRef indices[] = {
                LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), it_iota, true),
            };
            ptr = LLVMBuildGEP2(c->llvm_builder, element_type, memory, indices, len(indices), "");
        } else {
            unreachable();
        }

        LLVMValueRef value = compile_expr(c, it, false);
        LLVMBuildStore(c->llvm_builder, value, ptr);
    }

    if (n->type.kind == TYPE_SLICE) {
        LLVMValueRef slice = compile_alloca(c, compile_type(c, &n->type));
        LLVMBuildStore(c->llvm_builder, memory, slice);
        LLVMBuildStore(
            c->llvm_builder,
            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), compound->slice_literal_array_count, true),
            LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &n->type), slice, 1, ""));
        memory = slice;
    }

    if (ref) {
        return memory;
    }
    return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
}

LLVMValueRef compile_expr_call(Compiler *c, Node_Call *call, bool ref) {
    Node *n = (Node *) call;
    if (call->is_monomorphization_of_polymorphic_type) {
        return NULL;
    }

    if (call->is_type_cast) {
        Node *from = call->args.head;
        if (call->type_cast == TYPE_CAST_NOP) {
            return compile_expr(c, from, ref);
        }

        static_assert(COUNT_TYPE_CASTS == 8, "");
        switch (call->type_cast) {
        case TYPE_CAST_NORMAL: {
            LLVMValueRef from_value = compile_expr(c, from, false);
            set_debug_pos(c, n->token.pos);
            return compile_cast(
                c, from_value, compile_type(c, &n->type), type_is_signed(from->type), type_is_signed(n->type));
        }

        case TYPE_CAST_TO_BOOL: {
            LLVMValueRef from_value = compile_expr(c, from, false);
            set_debug_pos(c, n->token.pos);
            return LLVMBuildICmp(
                c->llvm_builder, LLVMIntNE, from_value, LLVMConstNull(compile_type(c, &from->type)), "");
        }

        case TYPE_CAST_TO_TRAIT: {
            LLVMValueRef from_value = compile_expr(c, from, false);
            set_debug_pos(c, call->fn_source->token.pos);
            return compile_cast_to_trait(c, &call->args.head->type, call->type_cast_trait_impl, from_value, ref);
        }

        case TYPE_CAST_TO_UNION: {
            LLVMValueRef from_value = compile_expr(c, from, false);
            set_debug_pos(c, call->fn_source->token.pos);
            return compile_cast_to_union(c, compile_type(c, &n->type), call->type_cast_union_index, from_value, ref);
        }

        case TYPE_CAST_ARRAY_TO_SLICE: {
            LLVMValueRef from_value = compile_expr(c, from, false);
            set_debug_pos(c, call->fn_source->token.pos);

            LLVMValueRef memory = undo_load(from_value);
            assert(from->type.kind == TYPE_ARRAY);

            LLVMValueRef slice = compile_alloca(c, c->llvm_slice_type);
            LLVMBuildStore(c->llvm_builder, memory, slice);
            LLVMBuildStore(
                c->llvm_builder,
                LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), from->type.spec.array.count, true),
                LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, slice, 1, ""));

            return ref ? slice : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), slice, "");
        }

        case TYPE_CAST_POINTER_TO_SLICE: {
            LLVMValueRef data = NULL;
            LLVMValueRef count = NULL;
            Type        *count_type = NULL;
            if (from->type.kind == TYPE_GROUP) {
                const size_t group_values_count_save = c->group_values.count;
                compile_expr(c, from, false);

                assert(c->group_values.count == group_values_count_save + 2);
                count = c->group_values.data[--c->group_values.count];
                data = c->group_values.data[--c->group_values.count];
                count_type = &from->type.spec.group.data[1];
            } else {
                data = compile_expr(c, from, false);
                count = compile_expr(c, from->next, false);
                count_type = &from->next->type;
            }
            set_debug_pos(c, call->fn_source->token.pos);

            if (compile_sizeof(c, count_type) != 8) {
                const bool is_signed = type_is_signed(*count_type);
                count = compile_cast(c, count, LLVMInt64TypeInContext(c->llvm_context), is_signed, true);
            }

            LLVMValueRef slice = compile_alloca(c, c->llvm_slice_type);
            LLVMBuildStore(c->llvm_builder, data, slice);
            LLVMBuildStore(
                c->llvm_builder, count, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, slice, 1, ""));
            return ref ? slice : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), slice, "");
        }

        case TYPE_CAST_CSTRING_TO_STRING: {
            LLVMValueRef ptr = compile_expr(c, from, false);
            LLVMValueRef string = compile_alloca(c, c->llvm_slice_type);
            LLVMBuildStore(c->llvm_builder, ptr, string);

            LLVMTypeRef ptr_type = LLVMPointerTypeInContext(c->llvm_context, 0);
            LLVMTypeRef i64_type = LLVMInt64TypeInContext(c->llvm_context);

            LLVMValueRef      is_null = LLVMBuildICmp(c->llvm_builder, LLVMIntEQ, ptr, LLVMConstNull(ptr_type), "");
            LLVMBasicBlockRef null_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBasicBlockRef not_null_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBasicBlockRef merge_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBuildCondBr(c->llvm_builder, is_null, null_block, not_null_block);

            LLVMPositionBuilderAtEnd(c->llvm_builder, null_block);
            LLVMValueRef null_value = LLVMConstNull(i64_type);
            LLVMBuildBr(c->llvm_builder, merge_block);

            LLVMPositionBuilderAtEnd(c->llvm_builder, not_null_block);
            if (!c->llvm_strlen_fn_value) {
                c->llvm_strlen_fn_type = LLVMFunctionType(i64_type, &ptr_type, 1, false);
                c->llvm_strlen_fn_value =
                    LLVMGetOrInsertFunction(c->llvm_module, "strlen", strlen("strlen"), c->llvm_strlen_fn_type);
            }

            LLVMValueRef not_null_value =
                LLVMBuildCall2(c->llvm_builder, c->llvm_strlen_fn_type, c->llvm_strlen_fn_value, &ptr, 1, "");
            LLVMBuildBr(c->llvm_builder, merge_block);

            LLVMPositionBuilderAtEnd(c->llvm_builder, merge_block);
            LLVMValueRef      phi_values[] = {null_value, not_null_value};
            LLVMBasicBlockRef phi_blocks[] = {null_block, not_null_block};
            LLVMValueRef      count = llvm_build_phi(c, i64_type, phi_values, phi_blocks, len(phi_blocks));

            LLVMBuildStore(
                c->llvm_builder, count, LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, string, 1, ""));
            return ref ? string : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), string, "");
        }

        default:
            unreachable();
        }
    }

    const void *checkpoint = arena_alloc(&temp_arena, 0);

    Typed_LLVM_Value fn = {0};
    fn.value = compile_expr(c, call->fn, false);
    fn.type = &call->fn->type;
    const Type_Fn *fn_spec = fn.type->spec.fn;

    size_t args_count = fn_spec->args_count;
    if (fn_spec->variadics_kind == VARIADICS_UNTYPED) {
        args_count = max(args_count, call->args_count);
    }
    Typed_LLVM_Value *args = arena_alloc(&temp_arena, args_count * sizeof(*args));

    size_t args_iota = 0;
    if (call->fn->kind == NODE_MEMBER) {
        Node_Member *member = (Node_Member *) call->fn;
        if ((member->method || member->is_trait) && !member->lhs->type.is_meta) {
            assert(cg_get(c, member));
            args[args_iota].value = cg_get(c, member);

            assert(fn_spec->args_count);
            args[args_iota].type = &fn_spec->args[0].type;
            args_iota++;
        }
    }

    LLVMTypeRef  variadics_type = NULL;
    LLVMValueRef variadics_memory = NULL;
    if (fn_spec->variadics_kind == VARIADICS_TYPED && !call->is_typed_variadics_direct) {
        Type *type = &fn_spec->args[fn_spec->variadics_index].type;
        assert(type->kind == TYPE_SLICE);
        variadics_type = compile_type(c, type->spec.slice.element);

        if (call->typed_variadics_count) {
            variadics_memory = compile_alloca(c, LLVMArrayType(variadics_type, call->typed_variadics_count));
        } else {
            variadics_memory = LLVMConstNull(LLVMPointerTypeInContext(c->llvm_context, 0));
        }

        LLVMValueRef variadics_slice = compile_alloca(c, c->llvm_slice_type);
        LLVMBuildStore(c->llvm_builder, variadics_memory, variadics_slice);
        LLVMBuildStore(
            c->llvm_builder,
            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), call->typed_variadics_count, true),
            LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, variadics_slice, 1, ""));

        Typed_LLVM_Value arg = {0};
        arg.type = type;
        arg.value = LLVMBuildLoad2(c->llvm_builder, c->llvm_slice_type, variadics_slice, "");
        args[fn_spec->variadics_index] = arg;
    }

    for (Node *arg = call->args.head; arg; arg = arg->next) {
        if (arg->kind == NODE_BINARY && arg->token.kind == TOKEN_SET) {
            const size_t index = arg->token.as.integer;

            LLVMValueRef expr = compile_expr(c, ((Node_Binary *) arg)->rhs, false);
            args[index].type = &fn_spec->args[index].type;
            args[index].value = expr;

            // No point in advancing iota further, since the parser guarantees there will be no more positional
            // arguments
            continue;
        }

        if (arg->kind == NODE_UNARY && arg->token.kind == TOKEN_SPREAD) {
            Node_Unary *unary = (Node_Unary *) arg;

            LLVMValueRef expr = compile_expr(c, unary->value, false);
            args[args_iota].type = &unary->value->type;
            args[args_iota].value = expr;
            args_iota++;
            continue;
        }

        const size_t group_values_count_save = c->group_values.count;

        LLVMValueRef expr = compile_expr(c, arg, false);
        if (c->group_values.count == group_values_count_save) {
            Typed_LLVM_Value tv = {0};
            tv.type = &arg->type;
            tv.value = expr;
            if (variadics_memory && args_iota >= fn_spec->variadics_index) {
                LLVMValueRef indices[] = {
                    LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), args_iota - fn_spec->variadics_index, true),
                };

                LLVMValueRef dst =
                    LLVMBuildGEP2(c->llvm_builder, variadics_type, variadics_memory, indices, len(indices), "");
                LLVMBuildStore(c->llvm_builder, tv.value, dst);
            } else {
                args[args_iota] = tv;
            }
            args_iota++;
        } else {
            Type  *types = NULL;
            size_t count = c->group_values.count - group_values_count_save;
            if (arg->type.kind == TYPE_GROUP) {
                Type_Group *group = &arg->type.spec.group;
                types = group->data;
                assert(count == group->count);
            } else {
                assert(arg->kind == NODE_INTERPOLATION);
                Node_Interpolation *interpolation = (Node_Interpolation *) arg;
                assert(count == interpolation->children_count);
            }

            for (size_t i = 0; i < count; i++) {
                Typed_LLVM_Value tv = {0};
                tv.type = types ? &types[i] : &c->format_type;
                tv.value = c->group_values.data[group_values_count_save + i];
                if (variadics_memory && args_iota >= fn_spec->variadics_index) {
                    LLVMValueRef indices[] = {
                        LLVMConstInt(
                            LLVMInt64TypeInContext(c->llvm_context), args_iota - fn_spec->variadics_index, true),
                    };

                    LLVMValueRef dst =
                        LLVMBuildGEP2(c->llvm_builder, variadics_type, variadics_memory, indices, len(indices), "");
                    LLVMBuildStore(c->llvm_builder, tv.value, dst);
                } else {
                    args[args_iota] = tv;
                }
                args_iota++;
            }
        }

        c->group_values.count = group_values_count_save;
    }

    const Pos location = get_leftmost_token_of_node((Node *) call).pos;
    compile_optional_arguments(c, args, fn_spec, location);

    const bool   is_group = n->type.kind == TYPE_GROUP;
    LLVMValueRef result = compile_call(c, fn, args, args_count, ref || is_group);
    if (fn_spec->is_noreturn && c->optimization_level != O3) {
        compile_panic(c, location, CONTRACT_PANIC_UNREACHABLE, NULL, NULL, NULL);
        LLVMPositionBuilderAtEnd(c->llvm_builder, LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, ""));
    }

    if (is_group) {
        assert(!ref);
        compile_type(c, &n->type);
        Type_Group *spec = &n->type.spec.group;
        for (size_t i = 0; i < spec->count; i++) {
            LLVMValueRef ptr = LLVMBuildStructGEP2(c->llvm_builder, compile_type(c, &n->type), result, i, "");
            da_push(&c->group_values, LLVMBuildLoad2(c->llvm_builder, compile_type(c, &spec->data[i]), ptr, ""));
        }
        result = NULL;
    }

    arena_reset(&temp_arena, checkpoint);
    return result;
}

LLVMValueRef compile_expr_index(Compiler *c, Node_Index *index, bool ref) {
    Node *n = (Node *) index;
    if (index->overload) {
        const void *checkpoint = arena_alloc(&temp_arena, 0);

        LLVMValueRef lhs = compile_expr(c, index->lhs, false);
        LLVMValueRef a = compile_expr(c, index->a, false);
        LLVMValueRef b = compile_expr(c, index->b, false);

        Typed_LLVM_Value fn = {0};
        fn.value = compile_fn(c, index->overload);
        fn.type = &index->overload->node.type;

        const Type_Fn    *fn_spec = fn.type->spec.fn;
        Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));

        const Type *expected_type = &fn_spec->args[0].type;
        if (expected_type->ref > index->lhs->type.ref) {
            lhs = undo_load(lhs);
        } else if (expected_type->ref < index->lhs->type.ref) {
            for (size_t i = expected_type->ref; i + 1 < index->lhs->type.ref; i++) {
                lhs = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), lhs, "");
            }
            lhs = LLVMBuildLoad2(c->llvm_builder, compile_type(c, expected_type), lhs, "");
        }

        args[0].value = lhs;
        args[0].type = &fn_spec->args[0].type;

        if (a) {
            args[1].value = a;
            args[1].type = &fn_spec->args[1].type;
        }

        if (index->is_ranged) {
            if (b) {
                args[2].value = b;
                args[2].type = &fn_spec->args[2].type;
            }
        } else {
            args[2].value = LLVMConstInt(LLVMInt1TypeInContext(c->llvm_context), index->is_assign, true);
            args[2].type = &fn_spec->args[2].type;
        }

        compile_optional_arguments(c, args, fn_spec, get_leftmost_token_of_node(n).pos);
        if (index->is_ranged) {
            LLVMValueRef value = compile_call(c, fn, args, fn_spec->args_count, ref);
            arena_reset(&temp_arena, checkpoint);
            return value;
        } else {
            LLVMValueRef ptr = compile_call(c, fn, args, fn_spec->args_count, false);
            arena_reset(&temp_arena, checkpoint);
            if (ref) {
                return ptr;
            }
            return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), ptr, "");
        }
    }

    Type  element_type_buffer = {0};
    Type *element_type = &element_type_buffer;

    static_assert(COUNT_TYPES == 32, "");
    switch (index->lhs->type.kind) {
    case TYPE_ARRAY:
        element_type = index->lhs->type.spec.array.element;
        break;

    case TYPE_DYNAMIC_ARRAY:
        element_type = index->lhs->type.spec.dynamic_array.element;
        break;

    case TYPE_SLICE:
        element_type = index->lhs->type.spec.slice.element;
        break;

    case TYPE_STRING:
        element_type_buffer.kind = TYPE_U8;
        break;

    default:
        unreachable();
        break;
    }

    LLVMValueRef lhs = NULL;
    if (index->lhs->type.ref) {
        lhs = compile_expr(c, index->lhs, false);
        for (size_t i = 1; i < index->lhs->type.ref; i++) {
            lhs = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), lhs, "");
        }
    } else {
        lhs = compile_expr(c, index->lhs, true);
    }

    LLVMValueRef a = compile_expr(c, index->a, false);
    if (a) {
        a = compile_cast(c, a, LLVMInt64TypeInContext(c->llvm_context), type_is_signed(index->a->type), true);
    }

    compile_type(c, element_type);
    if (index->is_ranged) {
        if (!a) {
            a = LLVMConstNull(LLVMInt64TypeInContext(c->llvm_context));
        }

        LLVMValueRef b = compile_expr(c, index->b, false);
        if (b) {
            b = compile_cast(c, b, LLVMInt64TypeInContext(c->llvm_context), type_is_signed(index->b->type), true);
        }

        set_debug_pos(c, n->token.pos);

        LLVMValueRef ptr = NULL;
        LLVMValueRef count = NULL;
        if (index->lhs->type.kind == TYPE_ARRAY) {
            ptr = lhs;
            count = LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), index->lhs->type.spec.array.count, true);

            if (!b) {
                b = count;
            }
        } else if (
            index->lhs->type.kind == TYPE_DYNAMIC_ARRAY ||                               //
            index->lhs->type.kind == TYPE_SLICE || index->lhs->type.kind == TYPE_STRING) //
        {
            ptr = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), lhs, "");
            count = LLVMBuildLoad2(
                c->llvm_builder,
                LLVMInt64TypeInContext(c->llvm_context),
                LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, lhs, 1, ""),
                "");

            if (!b) {
                b = count;
            }
        } else {
            unreachable();
        }

        // Check if bounds are ascending
        if (c->optimization_level != O3) {
            LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
            LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

            LLVMValueRef check = LLVMBuildICmp(c->llvm_builder, LLVMIntSLE, a, b, "");
            LLVMBuildCondBr(c->llvm_builder, check, success, failure);

            // Failure
            LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
            compile_panic(c, n->token.pos, CONTRACT_PANIC_RANGE_BEGIN_MORE_THAN_END, a, b, NULL);

            // Success
            LLVMPositionBuilderAtEnd(c->llvm_builder, success);
        }

        if (count) {
            // Bounds check
            if (c->optimization_level != O3) {
                LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
                LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

                LLVMValueRef check_begin_of_a =
                    LLVMBuildICmp(c->llvm_builder, LLVMIntSGE, a, LLVMConstNull(LLVMTypeOf(a)), "");
                LLVMValueRef check_end_of_a = LLVMBuildICmp(c->llvm_builder, LLVMIntSLE, a, count, "");
                LLVMValueRef check_a = LLVMBuildAnd(c->llvm_builder, check_begin_of_a, check_end_of_a, "");

                LLVMValueRef check_begin_of_b =
                    LLVMBuildICmp(c->llvm_builder, LLVMIntSGE, b, LLVMConstNull(LLVMTypeOf(b)), "");
                LLVMValueRef check_end_of_b = LLVMBuildICmp(c->llvm_builder, LLVMIntSLE, b, count, "");
                LLVMValueRef check_b = LLVMBuildAnd(c->llvm_builder, check_begin_of_b, check_end_of_b, "");

                LLVMValueRef check = LLVMBuildAnd(c->llvm_builder, check_a, check_b, "");
                LLVMBuildCondBr(c->llvm_builder, check, success, failure);

                // Failure
                LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
                compile_panic(c, n->token.pos, CONTRACT_PANIC_RANGE_OUT_OF_BOUNDS, a, b, count);

                // Success
                LLVMPositionBuilderAtEnd(c->llvm_builder, success);
            }
        }

        LLVMValueRef slice_data = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element_type), ptr, &a, 1, "");
        LLVMValueRef slice_count = LLVMBuildSub(c->llvm_builder, b, a, "");
        LLVMValueRef slice_struct = compile_alloca(c, compile_type(c, &n->type));
        LLVMBuildStore(c->llvm_builder, slice_data, slice_struct);
        LLVMBuildStore(
            c->llvm_builder,
            slice_count,
            LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, slice_struct, 1, ""));

        if (ref) {
            return slice_struct;
        }

        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), slice_struct, "");
    }

    set_debug_pos(c, n->token.pos);

    // Bounds check
    if (c->optimization_level != O3) {
        LLVMValueRef count = NULL;
        if (index->lhs->type.kind == TYPE_ARRAY) {
            count = LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), index->lhs->type.spec.array.count, true);
        } else if (
            index->lhs->type.kind == TYPE_DYNAMIC_ARRAY ||                               //
            index->lhs->type.kind == TYPE_SLICE || index->lhs->type.kind == TYPE_STRING) //
        {
            // The first two bytes of these bytes involved all resemble a slice
            count = LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, lhs, 1, "");
            count = LLVMBuildLoad2(c->llvm_builder, LLVMInt64TypeInContext(c->llvm_context), count, "");
        } else {
            unreachable();
        }

        LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
        LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

        LLVMValueRef check_begin_of_a = LLVMBuildICmp(c->llvm_builder, LLVMIntSGE, a, LLVMConstNull(LLVMTypeOf(a)), "");
        LLVMValueRef check_end_of_a = LLVMBuildICmp(c->llvm_builder, LLVMIntSLT, a, count, "");
        LLVMValueRef check = LLVMBuildAnd(c->llvm_builder, check_begin_of_a, check_end_of_a, "");

        LLVMBuildCondBr(c->llvm_builder, check, success, failure);

        // Failure
        LLVMPositionBuilderAtEnd(c->llvm_builder, failure);
        compile_panic(c, n->token.pos, CONTRACT_PANIC_INDEX_OUT_OF_BOUNDS, a, count, NULL);

        // Success
        LLVMPositionBuilderAtEnd(c->llvm_builder, success);
    }

    LLVMValueRef ptr = NULL;
    if (index->lhs->type.kind == TYPE_ARRAY) {
        ptr = lhs;
    } else if (
        index->lhs->type.kind == TYPE_DYNAMIC_ARRAY ||                               //
        index->lhs->type.kind == TYPE_SLICE || index->lhs->type.kind == TYPE_STRING) //
    {
        ptr = LLVMBuildLoad2(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), lhs, "");
    } else {
        unreachable();
    }
    ptr = LLVMBuildGEP2(c->llvm_builder, compile_type(c, element_type), ptr, &a, 1, "");

    if (ref) {
        return ptr;
    }
    return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), ptr, "");
}

LLVMValueRef compile_expr_if(Compiler *c, Node_If *iff, bool ref) {
    Node *n = (Node *) iff;
    if (iff->is_compile_time) {
        return compile_expr(c, iff->compile_time_real, ref);
    }

    // Condition
    LLVMValueRef condition = compile_expr(c, iff->condition, false);

    LLVMBasicBlockRef consequence_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef antecedence_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBasicBlockRef merge_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
    LLVMBuildCondBr(c->llvm_builder, condition, consequence_block, antecedence_block);

    // True
    LLVMPositionBuilderAtEnd(c->llvm_builder, consequence_block);
    LLVMValueRef consequence = compile_expr(c, iff->consequence, ref);
    consequence_block = LLVMGetInsertBlock(c->llvm_builder);
    LLVMSetCurrentDebugLocation2(c->llvm_builder, NULL);
    LLVMBuildBr(c->llvm_builder, merge_block);

    // False
    LLVMPositionBuilderAtEnd(c->llvm_builder, antecedence_block);
    LLVMValueRef antecedence = compile_expr(c, iff->antecedence, ref);
    antecedence_block = LLVMGetInsertBlock(c->llvm_builder);
    LLVMSetCurrentDebugLocation2(c->llvm_builder, NULL);
    LLVMBuildBr(c->llvm_builder, merge_block);

    // Merge
    LLVMPositionBuilderAtEnd(c->llvm_builder, merge_block);
    LLVMValueRef      phi_values[] = {consequence, antecedence};
    LLVMBasicBlockRef phi_blocks[] = {consequence_block, antecedence_block};
    return llvm_build_phi(c, compile_type(c, &n->type), phi_values, phi_blocks, len(phi_blocks));
}

static_assert(COUNT_NODES == 35, "");
LLVMValueRef compile_expr_impl(Compiler *c, Node *n, bool ref) {
    if (!n) {
        return NULL;
    }

    if (n->type.kind == TYPE_MODULE) {
        return NULL;
    }

    if (n->type.kind != TYPE_GROUP) {
        compile_type(c, &n->type);
    }

    if (n->emit_type_info) {
        return compile_type_info(c, n->emit_type_info);
    }

    switch (n->kind) {
    case NODE_ATOM:
        return compile_expr_atom(c, (Node_Atom *) n, ref);

    case NODE_EMBED: {
        Node_Embed *embed = (Node_Embed *) n;
        assert(embed->read);

        LLVMValueRef memory = cg_get(c, embed);
        if (!memory) {
            bool        owner = false;
            const char *symbol = shared_symbol(c, embed, "__glos.embed", false, &owner);
            if (owner) {
                memory = compile_const_value_into_memory(c, compile_string_into_const_value(c, embed->contents));
                publish_shared_global(memory, symbol);
            } else {
                memory = declare_shared_global(c, symbol, false);
            }
            cg_set(c, embed, memory);
        }

        if (ref) {
            return memory;
        }
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
    } break;

    case NODE_GROUP: {
        Node_Group *group = (Node_Group *) n;
        ll_foreach(it, &group->nodes) {
            LLVMValueRef value = compile_expr(c, it, ref);
            if (it->type.kind != TYPE_GROUP) {
                da_push(&c->group_values, value);
            }
        }
        return NULL;
    }

    case NODE_THROW:
        return compile_expr_throw(c, (Node_Throw *) n, ref);

    case NODE_UNARY:
        return compile_expr_unary(c, (Node_Unary *) n, ref);

    case NODE_BINARY:
        return compile_expr_binary(c, (Node_Binary *) n);

    case NODE_MEMBER:
        return compile_expr_member(c, (Node_Member *) n, ref);

    case NODE_IMPORT:
        unreachable();

    case NODE_DISTINCT:
        unreachable();

    case NODE_POLYMORPH:
        unreachable();

    case NODE_INTERPOLATION:
        return compile_expr_interpolation(c, (Node_Interpolation *) n, ref);

    case NODE_FN:
        return compile_fn(c, (Node_Fn *) n);

    case NODE_COMPOUND:
        return compile_expr_compound(c, (Node_Compound *) n, ref);

    case NODE_CALL:
        return compile_expr_call(c, (Node_Call *) n, ref);

    case NODE_RANGE:
        unreachable();

    case NODE_INDEX:
        return compile_expr_index(c, (Node_Index *) n, ref);

    case NODE_INDEXABLE:
        unreachable();

    case NODE_IF:
        return compile_expr_if(c, (Node_If *) n, ref);

    default:
        unreachable();
        break;
    }
}

static LLVMValueRef compile_auto_cast(Compiler *c, Node *n, LLVMValueRef result, Auto_Cast *auto_cast, bool ref) {
    static_assert(COUNT_AUTO_CASTS == 7, "");
    switch (auto_cast->kind) {
    case AUTO_CAST_SAME:
        return result;

    case AUTO_CAST_TO_TRAIT: {
        result = compile_cast_to_trait(c, &auto_cast->from, auto_cast->trait_impl, result, ref);
        n->type = auto_cast->to;
        compile_type(c, &n->type);
        return result;
    }

    case AUTO_CAST_TO_UNION: {
        n->type = auto_cast->to;
        compile_type(c, &n->type);
        return compile_cast_to_union(c, compile_type(c, &n->type), auto_cast->union_index, result, ref);
    }

    case AUTO_CAST_ARRAY_TO_SLICE: {
        assert(auto_cast->from.kind == TYPE_ARRAY);

        LLVMValueRef slice = compile_alloca(c, c->llvm_slice_type);
        if (auto_cast->from.spec.array.count) {
            LLVMBuildStore(c->llvm_builder, undo_load(result), slice);
        } else {
            LLVMBuildStore(c->llvm_builder, LLVMConstNull(LLVMPointerTypeInContext(c->llvm_context, 0)), slice);
        }

        LLVMBuildStore(
            c->llvm_builder,
            LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), auto_cast->from.spec.array.count, true),
            LLVMBuildStructGEP2(c->llvm_builder, c->llvm_slice_type, slice, 1, ""));

        n->type = auto_cast->to;
        compile_type(c, &n->type);

        if (ref) {
            return slice;
        }
        return LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), slice, "");
    }

    case AUTO_CAST_DYNAMIC_ARRAY_TO_SLICE: {
        assert(auto_cast->from.kind == TYPE_DYNAMIC_ARRAY);
        LLVMValueRef slice = compile_alloca(c, c->llvm_slice_type);
        LLVMBuildStore(
            c->llvm_builder, LLVMBuildLoad2(c->llvm_builder, c->llvm_slice_type, undo_load(result), ""), slice);

        n->type = auto_cast->to;
        compile_type(c, &n->type);
        return ref ? slice : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), slice, "");
    }

    case AUTO_CAST_SPLAT: {
        LLVMValueRef memory = compile_alloca(c, compile_type(c, &auto_cast->to));
        if (auto_cast->splat_count) {
            if (auto_cast->splat_count == 1) {
                LLVMBuildStore(c->llvm_builder, result, memory);
            } else if (type_is_compound(auto_cast->from)) {
                LLVMTypeRef i64_type = LLVMInt64TypeInContext(c->llvm_context);
                for (size_t i = 0; i < auto_cast->splat_count; i++) {
                    LLVMValueRef dst = memory;
                    if (i) {
                        LLVMValueRef indices[] = {LLVMConstInt(i64_type, i, true)};
                        dst = LLVMBuildGEP2(
                            c->llvm_builder, compile_type(c, &auto_cast->from), memory, indices, len(indices), "");
                    }
                    LLVMBuildStore(c->llvm_builder, result, dst);
                }
            } else {
                const void *checkpoint = arena_alloc(&temp_arena, 0);
                if (LLVMIsConstant(result)) {
                    LLVMValueRef *elements = arena_alloc(&temp_arena, auto_cast->splat_count * sizeof(*elements));
                    for (size_t i = 0; i < auto_cast->splat_count; ++i) {
                        elements[i] = result;
                    }
                    result = LLVMConstVector(elements, auto_cast->splat_count);
                } else {
                    LLVMTypeRef  i32_type = LLVMInt32TypeInContext(c->llvm_context);
                    LLVMValueRef zero = LLVMConstInt(i32_type, 0, 0);

                    LLVMValueRef undef_vector =
                        LLVMGetUndef(LLVMVectorType(compile_type(c, &auto_cast->from), auto_cast->splat_count));
                    LLVMValueRef inserted = LLVMBuildInsertElement(c->llvm_builder, undef_vector, result, zero, "");

                    LLVMValueRef *elements = arena_alloc(&temp_arena, auto_cast->splat_count * sizeof(*elements));
                    for (size_t i = 0; i < auto_cast->splat_count; ++i) {
                        elements[i] = zero;
                    }

                    LLVMValueRef mask = LLVMConstVector(elements, auto_cast->splat_count);
                    result = LLVMBuildShuffleVector(c->llvm_builder, inserted, undef_vector, mask, "");
                }

                compile_vector_store(
                    c, memory, result, compile_type(c, &auto_cast->from), auto_cast->splat_count, memory);
                arena_reset(&temp_arena, checkpoint);
            }
        }

        n->type = auto_cast->to;
        return ref ? memory : LLVMBuildLoad2(c->llvm_builder, compile_type(c, &n->type), memory, "");
    }

    default:
        unreachable();
    }
}

LLVMValueRef compile_expr(Compiler *c, Node *n, bool ref) {
    if (!n) {
        return NULL;
    }

    if (!n->auto_casts) {
        return compile_expr_impl(c, n, ref);
    }

    if (n->auto_casts_count == 1) {
        n->type = n->auto_casts[0].from;
    } else {
        assert(n->type.kind == TYPE_GROUP);
        Type_Group *spec = &n->type.spec.group;
        for (size_t i = 0; i < spec->count; i++) {
            Auto_Cast *it = &n->auto_casts[i];
            if (it->kind != AUTO_CAST_NONE) {
                spec->data[i] = n->auto_casts[i].from;
            }
        }
    }

    const size_t group_values_start = c->group_values.count;
    const Type   n_type_save = n->type;

    LLVMValueRef result = compile_expr_impl(c, n, false);
    if (n->type.kind == TYPE_GROUP) {
        for (size_t i = group_values_start; i < c->group_values.count; i++) {
            Auto_Cast *it = &n->auto_casts[i - group_values_start];
            if (it->kind != AUTO_CAST_NONE) {
                c->group_values.data[i] = compile_auto_cast(c, n, c->group_values.data[i], it, ref);
                n->type = n_type_save;
            }
        }

        Type_Group *spec = &n->type.spec.group;
        for (size_t i = 0; i < spec->count; i++) {
            Auto_Cast *it = &n->auto_casts[i];
            if (it->kind != AUTO_CAST_NONE) {
                spec->data[i] = n->auto_casts[i].to;
            }
        }
    } else {
        result = compile_auto_cast(c, n, result, &n->auto_casts[0], ref);
    }
    return result;
}
