#include "../error.h"
#include "compiler.h"

static_assert(COUNT_TYPES == 32, "");
bool type_is_compound(Type type) {
    if (type.ref) {
        return false;
    }

    switch (type.kind) {
    case TYPE_TRAIT:
    case TYPE_UNION:
    case TYPE_STRUCT:
    case TYPE_ARRAY:
    case TYPE_DYNAMIC_ARRAY:
    case TYPE_MAP:
    case TYPE_SLICE:
    case TYPE_STRING:
    case TYPE_GROUP:
        return true;

    case TYPE_POLYMORPH:
        unreachable();

    default:
        return false;
    }
}

LLVMValueRef get_load_ptr(LLVMValueRef value) {
    assert(LLVMGetInstructionOpcode(value) == LLVMLoad);
    return LLVMGetOperand(value, 0);
}

LLVMValueRef undo_load(LLVMValueRef value) {
    assert(LLVMGetFirstUse(value) == NULL);
    LLVMValueRef ptr = get_load_ptr(value);
    LLVMInstructionEraseFromParent(value);
    return ptr;
}

LLVMValueRef
llvm_build_phi(Compiler *c, LLVMTypeRef type, LLVMValueRef *values, LLVMBasicBlockRef *blocks, size_t count) //
{
    bool all_loads = true;
    for (size_t i = 0; i < count; i++) {
        if (LLVMGetInstructionOpcode(values[i]) != LLVMLoad) {
            all_loads = false;
            break;
        }
    }

    if (all_loads) {
        LLVMValueRef phi = LLVMBuildPhi(c->llvm_builder, LLVMPointerTypeInContext(c->llvm_context, 0), "");
        for (size_t i = 0; i < count; i++) {
            values[i] = undo_load(values[i]);
        }
        LLVMAddIncoming(phi, values, blocks, count);
        return LLVMBuildLoad2(c->llvm_builder, type, phi, "");
    }

    LLVMValueRef phi = LLVMBuildPhi(c->llvm_builder, type, "");
    LLVMAddIncoming(phi, values, blocks, count);
    return phi;
}

const char *temp_nested_fn_name(Node_Fn *fn, Module *module) {
    const size_t start = default_sb.count;
    sb_push_fn_name(&default_sb, fn, module);
    return arena_sb_to_cstr(&temp_arena, &default_sb, start);
}

LLVMMetadataRef get_debug_file(Compiler *c, const char *path) {
    if (!c->llvm_debug_files.hasheq) {
        c->llvm_debug_files.hasheq = ht_hasheq_cstr;
    }

    LLVMMetadataRef *metadatap = ht_get(&c->llvm_debug_files, path);
    if (metadatap) {
        return *metadatap;
    }

    LLVMMetadataRef metadata = LLVMDIBuilderCreateFile(c->llvm_debug_builder, path, strlen(path), ".", strlen("."));
    ht_set(&c->llvm_debug_files, path, metadata);
    return metadata;
}

LLVMMetadataRef get_scope_of_definition(Compiler *c, Node *node, Node_Fn *defined_in) {
    if (!defined_in) {
        return get_debug_file(c, node->token.pos.path);
    }

    assert(defined_in->llvm_debug_scope);
    return defined_in->llvm_debug_scope;
}

void set_debug_pos(Compiler *c, Pos pos) {
    LLVMSetCurrentDebugLocation2(
        c->llvm_builder,
        LLVMDIBuilderCreateDebugLocation(c->llvm_context, pos.row + 1, pos.col + 1, c->llvm_debug_scope, NULL));
}

LLVMValueRef compile_alloca(Compiler *c, LLVMTypeRef type) {
    LLVMMetadataRef debug_pos = LLVMGetCurrentDebugLocation2(c->llvm_builder);

    LLVMBasicBlockRef llvm_current_block_save = LLVMGetInsertBlock(c->llvm_builder);
    if (c->llvm_fn_last_alloca) {
        LLVMValueRef next_inst = LLVMGetNextInstruction(c->llvm_fn_last_alloca);
        if (next_inst) {
            LLVMPositionBuilderBefore(c->llvm_builder, next_inst);
        } else {
            LLVMPositionBuilderAtEnd(c->llvm_builder, LLVMGetFirstBasicBlock(c->llvm_fn));
        }
    } else {
        LLVMBasicBlockRef first_block = LLVMGetFirstBasicBlock(c->llvm_fn);
        LLVMValueRef      first_inst = LLVMGetFirstInstruction(first_block);
        if (first_inst) {
            LLVMPositionBuilderBefore(c->llvm_builder, first_inst);
        } else {
            LLVMPositionBuilderAtEnd(c->llvm_builder, first_block);
        }
    }

    LLVMValueRef alloca = LLVMBuildAlloca(c->llvm_builder, type, "");
    LLVMSetAlignment(alloca, LLVMABIAlignmentOfType(c->llvm_target_data, type));
    c->llvm_fn_last_alloca = alloca;
    LLVMPositionBuilderAtEnd(c->llvm_builder, llvm_current_block_save);

    LLVMSetCurrentDebugLocation2(c->llvm_builder, debug_pos);
    return alloca;
}

static inline bool llvm_type_kind_is_float(LLVMTypeKind kind) {
    return kind == LLVMFloatTypeKind || kind == LLVMDoubleTypeKind;
}

LLVMValueRef compile_cast(Compiler *c, LLVMValueRef from, LLVMTypeRef to_type, bool is_from_signed, bool is_to_signed) {
    LLVMTypeRef from_type = LLVMTypeOf(from);
    if (from_type == to_type) {
        return from;
    }

    LLVMTypeKind from_kind = LLVMGetTypeKind(from_type);
    LLVMTypeKind to_kind = LLVMGetTypeKind(to_type);

    // Pointer -> Integer
    if (from_kind == LLVMPointerTypeKind && to_kind == LLVMIntegerTypeKind) {
        return LLVMBuildPtrToInt(c->llvm_builder, from, to_type, "");
    }

    // Integer -> Pointer
    if (from_kind == LLVMIntegerTypeKind && to_kind == LLVMPointerTypeKind) {
        return LLVMBuildIntToPtr(c->llvm_builder, from, to_type, "");
    }

    // Integer -> Integer
    if (from_kind == LLVMIntegerTypeKind && to_kind == LLVMIntegerTypeKind) {
        const size_t from_width = LLVMGetIntTypeWidth(from_type);
        const size_t to_width = LLVMGetIntTypeWidth(to_type);
        if (from_width > to_width) {
            return LLVMBuildTrunc(c->llvm_builder, from, to_type, "");
        } else if (from_width < to_width) {
            // Smaller -> Bigger
            if (is_from_signed) {
                return LLVMBuildSExt(c->llvm_builder, from, to_type, "");
            }
            return LLVMBuildZExt(c->llvm_builder, from, to_type, "");
        } else {
            // Bigger -> Smaller
            return LLVMBuildBitCast(c->llvm_builder, from, to_type, "");
        }
    }

    // Float -> Integer
    if (llvm_type_kind_is_float(from_kind) && to_kind == LLVMIntegerTypeKind) {
        if (is_to_signed) {
            return LLVMBuildFPToSI(c->llvm_builder, from, to_type, "");
        } else {
            return LLVMBuildFPToUI(c->llvm_builder, from, to_type, "");
        }
    }

    // Integer -> Float
    if (from_kind == LLVMIntegerTypeKind && llvm_type_kind_is_float(to_kind)) {
        if (is_from_signed) {
            return LLVMBuildSIToFP(c->llvm_builder, from, to_type, "");
        } else {
            return LLVMBuildUIToFP(c->llvm_builder, from, to_type, "");
        }
    }

    // Float -> FLoat
    if (llvm_type_kind_is_float(from_kind) && llvm_type_kind_is_float(to_kind)) {
        const size_t from_size = LLVMABISizeOfType(c->llvm_target_data, from_type);
        const size_t to_size = LLVMABISizeOfType(c->llvm_target_data, to_type);
        if (from_size > to_size) {
            // Bigger -> Smaller
            return LLVMBuildFPTrunc(c->llvm_builder, from, to_type, "");
        } else if (from_size < to_size) {
            // Smaller -> Bigger
            return LLVMBuildFPExt(c->llvm_builder, from, to_type, "");
        } else {
            unreachable();
        }
    }

    unreachable();
}

LLVMValueRef compile_ptr_offset(Compiler *c, LLVMValueRef ptr, size_t offset) {
    if (!offset) {
        return ptr;
    }

    LLVMValueRef indices[] = {LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), offset, true)};
    return LLVMBuildGEP2(c->llvm_builder, LLVMInt8TypeInContext(c->llvm_context), ptr, indices, len(indices), "");
}

Typed_LLVM_Value compile_fn_to_typed_llvm_value(Compiler *c, Node_Fn *fn) {
    Typed_LLVM_Value tv = {0};
    tv.type = &fn->node.type;
    tv.value = compile_fn(c, fn);
    return tv;
}

void compile_panic(Compiler *c, Pos pos, Contract_Panic panic, LLVMValueRef v1, LLVMValueRef v2, LLVMValueRef v3) {
    Typed_LLVM_Value fn = compile_fn_to_typed_llvm_value(c, c->builtin__runtime_panic);

    LLVMTypeRef  i64 = LLVMInt64TypeInContext(c->llvm_context);
    LLVMValueRef zero = LLVMConstNull(i64);

    LLVMValueRef location = compile_alloca(c, c->source_code_location_type.llvm);
    LLVMBuildStore(c->llvm_builder, compile_string_into_const_value(c, sv_from_cstr(pos.path)), location);
    LLVMBuildStore(
        c->llvm_builder,
        LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), pos.row + 1, true),
        LLVMBuildStructGEP2(c->llvm_builder, c->source_code_location_type.llvm, location, 1, ""));

    LLVMBuildStore(
        c->llvm_builder,
        LLVMConstInt(LLVMInt64TypeInContext(c->llvm_context), pos.col + 1, true),
        LLVMBuildStructGEP2(c->llvm_builder, c->source_code_location_type.llvm, location, 2, ""));

    LLVMValueRef args[] = {
        LLVMConstInt(i64, panic, true),
        v1 ? v1 : zero,
        v2 ? v2 : zero,
        v3 ? v3 : zero,
        location,
    };

    set_debug_pos(c, pos);
    LLVMBuildCall2(c->llvm_builder, fn.type->llvm, fn.value, args, len(args), "");
    LLVMBuildUnreachable(c->llvm_builder);
}

typedef struct {
    LLVMValueRef (*i)(LLVMBuilderRef, LLVMValueRef, LLVMValueRef, const char *);
    LLVMValueRef (*u)(LLVMBuilderRef, LLVMValueRef, LLVMValueRef, const char *);
    LLVMValueRef (*f)(LLVMBuilderRef, LLVMValueRef, LLVMValueRef, const char *);
} Binary_Op;

typedef struct {
    LLVMIntPredicate  i;
    LLVMIntPredicate  u;
    LLVMRealPredicate f;
} Binary_Cmp;

LLVMValueRef
compile_vector_load(Compiler *c, LLVMValueRef src, LLVMTypeRef element, size_t count, LLVMValueRef src_begin) //
{
    LLVMTypeRef vector = LLVMVectorType(element, count);
    if (LLVMIsAAllocaInst(src_begin) || (LLVMIsAGlobalVariable(src_begin) && !LLVMIsDeclaration(src_begin))) {
        LLVMSetAlignment(src_begin, LLVMABIAlignmentOfType(c->llvm_target_data, vector));
        return LLVMBuildLoad2(c->llvm_builder, vector, src, "");
    }

    src = LLVMBuildLoad2(c->llvm_builder, LLVMArrayType(element, count), src, "");
    LLVMValueRef dst = LLVMConstNull(vector);
    LLVMTypeRef  i64 = LLVMInt64TypeInContext(c->llvm_context);
    for (size_t i = 0; i < count; i++) {
        dst = LLVMBuildInsertElement(
            c->llvm_builder, dst, LLVMBuildExtractValue(c->llvm_builder, src, i, ""), LLVMConstInt(i64, i, true), "");
    }
    return dst;
}

void compile_vector_store(
    Compiler *c, LLVMValueRef dst, LLVMValueRef src, LLVMTypeRef element, size_t count, LLVMValueRef dst_begin) //
{
    if (LLVMIsAAllocaInst(dst_begin) || (LLVMIsAGlobalVariable(dst_begin) && !LLVMIsDeclaration(dst_begin))) {
        LLVMSetAlignment(dst_begin, LLVMABIAlignmentOfType(c->llvm_target_data, LLVMTypeOf(src)));
        LLVMBuildStore(c->llvm_builder, src, dst);
        return;
    }

    LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);
    for (size_t i = 0; i < count; i++) {
        LLVMValueRef it_src = LLVMBuildExtractElement(c->llvm_builder, src, LLVMConstInt(i64, i, true), "");
        LLVMValueRef it_dst = dst;
        if (i) {
            LLVMValueRef indices[] = {LLVMConstInt(i64, i, true)};
            it_dst = LLVMBuildGEP2(c->llvm_builder, element, it_dst, indices, len(indices), "");
        }
        LLVMBuildStore(c->llvm_builder, it_src, it_dst);
    }
}

static LLVMValueRef compile_arith_op_for_array_element(
    Compiler     *c,
    LLVMValueRef  a,
    LLVMValueRef  b,
    LLVMValueRef  iota,
    size_t        iota_elements,
    size_t        iota_window,
    Type         *element,
    Operator      op,
    Binary_Op     bop,
    Binary_Cmp    bcmp,
    LLVMValueRef *result,
    Node         *n,
    Token_Kind    token_kind) //
{
    LLVMValueRef iota_result = NULL;

    LLVMValueRef iota_a = a;
    if (op.flat_array_count > iota_window) {
        iota_a = LLVMBuildGEP2(c->llvm_builder, element->llvm, iota_a, &iota, 1, "");
    }

    if (op.fn) {
        iota_a = LLVMBuildLoad2(c->llvm_builder, LLVMArrayType(element->llvm, iota_elements), iota_a, "");
    } else {
        iota_a = compile_vector_load(c, iota_a, element->llvm, iota_elements, a);
    }

    if (b) {
        LLVMValueRef iota_b = b;
        if (op.flat_array_count > iota_window) {
            iota_b = LLVMBuildGEP2(c->llvm_builder, element->llvm, iota_b, &iota, 1, "");
        }

        if (op.fn) {
            iota_b = LLVMBuildLoad2(c->llvm_builder, LLVMArrayType(element->llvm, iota_elements), iota_b, "");
        } else {
            iota_b = compile_vector_load(c, iota_b, element->llvm, iota_elements, b);
        }

        if (op.fn) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            Typed_LLVM_Value fn = {0};
            fn.value = compile_fn(c, op.fn);
            fn.type = &op.fn->node.type;

            const Type_Fn    *fn_spec = fn.type->spec.fn;
            Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));

            args[0].value = iota_a;
            args[0].type = &fn_spec->args[0].type;

            args[1].value = iota_b;
            args[1].type = &fn_spec->args[1].type;

            set_debug_pos(c, n->token.pos);
            compile_optional_arguments(c, args, fn_spec, get_leftmost_token_of_node(n).pos);
            iota_result = compile_call(c, fn, args, fn_spec->args_count, false);
            arena_reset(&temp_arena, checkpoint);

            if (bcmp.i) {
                iota_result =
                    LLVMBuildICmp(c->llvm_builder, bcmp.i, iota_result, LLVMConstNull(LLVMTypeOf(iota_result)), "");
            }
        } else if (bop.i) {
            if (type_is_float(*element)) {
                iota_result = bop.f(c->llvm_builder, iota_a, iota_b, "");
            } else if (bop.u && !type_is_signed(*element)) {
                iota_result = bop.u(c->llvm_builder, iota_a, iota_b, "");
            } else {
                iota_result = bop.i(c->llvm_builder, iota_a, iota_b, "");
            }
        } else if (bcmp.i) {
            if (type_is_float(*element)) {
                iota_result = LLVMBuildFCmp(c->llvm_builder, bcmp.f, iota_a, iota_b, "");
            } else if (bcmp.u && !type_is_signed(*element)) {
                iota_result = LLVMBuildICmp(c->llvm_builder, bcmp.u, iota_a, iota_b, "");
            } else {
                iota_result = LLVMBuildICmp(c->llvm_builder, bcmp.i, iota_a, iota_b, "");
            }

            if (!c->llvm_vector_reduce_and_intrinsic) {
                c->llvm_vector_reduce_and_intrinsic =
                    LLVMLookupIntrinsicID("llvm.vector.reduce.and", strlen("llvm.vector.reduce.and"));
            }

            LLVMTypeRef arg_types[] = {
                LLVMVectorType(LLVMInt1TypeInContext(c->llvm_context), iota_elements),
            };
            LLVMValueRef fn_value = LLVMGetIntrinsicDeclaration(
                c->llvm_module, c->llvm_vector_reduce_and_intrinsic, arg_types, len(arg_types));
            LLVMTypeRef fn_type = LLVMGlobalGetValueType(fn_value);

            LLVMValueRef arg_values[] = {iota_result};
            iota_result = LLVMBuildCall2(c->llvm_builder, fn_type, fn_value, arg_values, len(arg_values), "");
        } else {
            unreachable();
        }
    } else {
        if (op.fn) {
            const void *checkpoint = arena_alloc(&temp_arena, 0);

            Typed_LLVM_Value fn = {0};
            fn.value = compile_fn(c, op.fn);
            fn.type = &op.fn->node.type;

            const Type_Fn    *fn_spec = fn.type->spec.fn;
            Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));

            if (token_kind == TOKEN_SUB) {
                args[0].type = &fn_spec->args[0].type;
                args[0].value = compile_alloca(c, args[0].type->llvm);
                LLVMBuildStore(c->llvm_builder, LLVMConstNull(args[0].type->llvm), args[0].value);
                args[0].value = LLVMBuildLoad2(c->llvm_builder, args[0].type->llvm, args[0].value, "");

                args[1].type = &fn_spec->args[1].type;
                args[1].value = iota_a;
            } else if (token_kind == TOKEN_BNOT) {
                args[0].type = &fn_spec->args[0].type;
                args[0].value = iota_a;
            } else {
                unreachable();
            }

            set_debug_pos(c, n->token.pos);
            compile_optional_arguments(c, args, fn_spec, get_leftmost_token_of_node(n).pos);
            iota_result = compile_call(c, fn, args, fn_spec->args_count, false);
            arena_reset(&temp_arena, checkpoint);
        } else {
            if (token_kind == TOKEN_SUB) {
                if (type_is_float(*element)) {
                    iota_result = LLVMBuildFNeg(c->llvm_builder, iota_a, "");
                } else {
                    iota_result = LLVMBuildNeg(c->llvm_builder, iota_a, "");
                }
            } else if (token_kind == TOKEN_BNOT) {
                iota_result = LLVMBuildNot(c->llvm_builder, iota_a, "");
            } else {
                unreachable();
            }
        }
    }

    if (bop.i || token_kind == TOKEN_BNOT) {
        LLVMValueRef iota_store = *result;
        if (op.flat_array_count > iota_window) {
            iota_store = LLVMBuildGEP2(c->llvm_builder, element->llvm, iota_store, &iota, 1, "");
        }

        if (op.fn) {
            LLVMBuildStore(c->llvm_builder, iota_result, iota_store);
        } else {
            compile_vector_store(c, iota_store, iota_result, element->llvm, iota_elements, *result);
        }
    } else if (bcmp.i) {
        *result = LLVMBuildAnd(c->llvm_builder, *result, iota_result, "");
    } else {
        unreachable();
    }

    return iota_result;
}

LLVMValueRef compile_arith_op(
    Compiler *c, Type *type, LLVMValueRef a, LLVMValueRef b, Node *n, Operator op, Token_Kind token_kind) //
{
    LLVMTypeRef operand_type = LLVMTypeOf(a);

    static_assert(COUNT_TOKENS == 95, "");
    static const Binary_Op bops[COUNT_TOKENS] = {
        [TOKEN_ADD] = {.i = LLVMBuildAdd, .f = LLVMBuildFAdd},
        [TOKEN_SUB] = {.i = LLVMBuildSub, .f = LLVMBuildFSub},
        [TOKEN_MUL] = {.i = LLVMBuildMul, .f = LLVMBuildFMul},
        [TOKEN_DIV] = {.i = LLVMBuildSDiv, .u = LLVMBuildUDiv, .f = LLVMBuildFDiv},
        [TOKEN_MOD] = {.i = LLVMBuildSRem, .u = LLVMBuildURem, .f = LLVMBuildFRem},

        [TOKEN_ADD_SET] = {.i = LLVMBuildAdd, .f = LLVMBuildFAdd},
        [TOKEN_SUB_SET] = {.i = LLVMBuildSub, .f = LLVMBuildFSub},
        [TOKEN_MUL_SET] = {.i = LLVMBuildMul, .f = LLVMBuildFMul},
        [TOKEN_DIV_SET] = {.i = LLVMBuildSDiv, .u = LLVMBuildUDiv, .f = LLVMBuildFDiv},
        [TOKEN_MOD_SET] = {.i = LLVMBuildSRem, .u = LLVMBuildURem, .f = LLVMBuildFRem},

        [TOKEN_SHL] = {.i = LLVMBuildShl},
        [TOKEN_SHR] = {.i = LLVMBuildAShr, .u = LLVMBuildLShr},
        [TOKEN_BOR] = {.i = LLVMBuildOr},
        [TOKEN_BAND] = {.i = LLVMBuildAnd},
        [TOKEN_BXOR] = {.i = LLVMBuildXor},

        [TOKEN_SHL_SET] = {.i = LLVMBuildShl},
        [TOKEN_SHR_SET] = {.i = LLVMBuildAShr, .u = LLVMBuildLShr},
        [TOKEN_BOR_SET] = {.i = LLVMBuildOr},
        [TOKEN_BAND_SET] = {.i = LLVMBuildAnd},
        [TOKEN_BXOR_SET] = {.i = LLVMBuildXor},
    };

    static_assert(COUNT_TOKENS == 95, "");
    static const Binary_Cmp bcmps[COUNT_TOKENS] = {
        [TOKEN_GT] = {.i = LLVMIntSGT, .u = LLVMIntUGT, .f = LLVMRealOGT},
        [TOKEN_GE] = {.i = LLVMIntSGE, .u = LLVMIntUGE, .f = LLVMRealOGE},
        [TOKEN_LT] = {.i = LLVMIntSLT, .u = LLVMIntULT, .f = LLVMRealOLT},
        [TOKEN_LE] = {.i = LLVMIntSLE, .u = LLVMIntULE, .f = LLVMRealOLE},
        [TOKEN_EQ] = {.i = LLVMIntEQ, .f = LLVMRealOEQ},
        [TOKEN_NE] = {.i = LLVMIntNE, .f = LLVMRealUNE}, // Usually the convention in languages like C/C++/Rust/...
        [TOKEN_LXOR] = {.i = LLVMIntNE},
    };

    const Binary_Op  bop = bops[token_kind];
    const Binary_Cmp bcmp = bcmps[token_kind];

    LLVMTypeRef i64 = LLVMInt64TypeInContext(c->llvm_context);
    if (op.array_depth) {
        Type *element = type;
        for (size_t i = 0; i < op.array_depth; i++) {
            assert(element->kind == TYPE_ARRAY);
            element = element->spec.array.element;
        }
        compile_type(c, element);

        size_t iota_window = 1;
        if (!op.fn) {
            // 256-bit (32 byte) vector arithmetics is supported on most 64-bit processors.
            iota_window = 32 / LLVMABISizeOfType(c->llvm_target_data, element->llvm);
        }

        a = undo_load(a);
        if (b) {
            b = undo_load(b);
        }

        LLVMValueRef result = NULL;
        if (bcmp.i) {
            bool init = true;
            if (!op.flat_array_count && (token_kind == TOKEN_GT || token_kind == TOKEN_LT)) {
                init = false;
            }
            result = LLVMConstInt(LLVMInt1TypeInContext(c->llvm_context), init, true);
        } else {
            result = compile_alloca(c, operand_type);
        }

        if (op.flat_array_count) {
            LLVMValueRef      iota = NULL;
            LLVMBasicBlockRef exit_block = NULL;
            LLVMBasicBlockRef entry_block = NULL;
            LLVMBasicBlockRef header_block = NULL;

            if (op.flat_array_count > iota_window) {
                exit_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");
                entry_block = LLVMGetInsertBlock(c->llvm_builder);
                header_block = LLVMAppendBasicBlockInContext(c->llvm_context, c->llvm_fn, "");

                LLVMBuildBr(c->llvm_builder, header_block);
                LLVMPositionBuilderAtEnd(c->llvm_builder, header_block);
                iota = LLVMBuildPhi(c->llvm_builder, i64, "");
            } else {
                iota = LLVMConstInt(i64, 0, true);
            }

            LLVMValueRef iota_result = compile_arith_op_for_array_element(
                c,
                a,
                b,
                iota,
                min(op.flat_array_count, iota_window),
                iota_window,
                element,
                op,
                bop,
                bcmp,
                &result,
                n,
                token_kind);

            if (op.flat_array_count > iota_window) {
                LLVMValueRef iota_next = LLVMBuildAdd(c->llvm_builder, iota, LLVMConstInt(i64, iota_window, true), "");
                LLVMValueRef condition = LLVMBuildICmp(
                    c->llvm_builder, LLVMIntSLT, iota_next, LLVMConstInt(i64, op.flat_array_count, true), "");

                // Short-circuit if the comparison became false
                if (bcmp.i) {
                    condition = LLVMBuildAnd(c->llvm_builder, condition, iota_result, "");
                }

                LLVMBasicBlockRef condition_block = LLVMGetInsertBlock(c->llvm_builder);
                LLVMBuildCondBr(c->llvm_builder, condition, header_block, exit_block);

                LLVMValueRef      phi_values[] = {LLVMConstInt(i64, 0, true), iota_next};
                LLVMBasicBlockRef phi_blocks[] = {entry_block, condition_block};
                LLVMAddIncoming(iota, phi_values, phi_blocks, 2);

                LLVMPositionBuilderAtEnd(c->llvm_builder, exit_block);
            }

            if (op.flat_array_count > iota_window && op.flat_array_count % iota_window) {
                compile_arith_op_for_array_element(
                    c,
                    a,
                    b,
                    iota,
                    op.flat_array_count % iota_window,
                    iota_window,
                    element,
                    op,
                    bop,
                    bcmp,
                    &result,
                    n,
                    token_kind);
            }
        }

        return bcmp.i ? result : LLVMBuildLoad2(c->llvm_builder, operand_type, result, "");
    }

    if (op.fn) {
        const void *checkpoint = arena_alloc(&temp_arena, 0);

        Typed_LLVM_Value fn = {0};
        fn.value = compile_fn(c, op.fn);
        fn.type = &op.fn->node.type;

        const Type_Fn    *fn_spec = fn.type->spec.fn;
        Typed_LLVM_Value *args = arena_alloc(&temp_arena, fn_spec->args_count * sizeof(*args));

        if (b) {
            args[0].value = a;
            args[0].type = &fn_spec->args[0].type;

            args[1].value = b;
            args[1].type = &fn_spec->args[1].type;
        } else {
            args[0].type = &fn_spec->args[0].type;
            args[0].value = compile_alloca(c, args[0].type->llvm);
            LLVMBuildStore(c->llvm_builder, LLVMConstNull(args[0].type->llvm), args[0].value);
            args[0].value = LLVMBuildLoad2(c->llvm_builder, args[0].type->llvm, args[0].value, "");

            args[1].type = &fn_spec->args[1].type;
            args[1].value = a;
        }

        set_debug_pos(c, n->token.pos);
        compile_optional_arguments(c, args, fn_spec, get_leftmost_token_of_node(n).pos);
        LLVMValueRef result = compile_call(c, fn, args, fn_spec->args_count, false);
        arena_reset(&temp_arena, checkpoint);
        if (bcmp.i) {
            return LLVMBuildICmp(c->llvm_builder, bcmp.i, result, LLVMConstNull(LLVMTypeOf(result)), "");
        }
        return result;
    }

    if (token_kind == TOKEN_BNOT) {
        return LLVMBuildNot(c->llvm_builder, a, "");
    }

    if (bop.i) {
        if (!b) {
            if (type_is_float(*type)) {
                return LLVMBuildFNeg(c->llvm_builder, a, "");
            } else {
                return LLVMBuildNeg(c->llvm_builder, a, "");
            }
        }

        if (type_is_float(*type)) {
            return bop.f(c->llvm_builder, a, b, "");
        }

        const bool is_pointer_arithmetic = type_is_pointer(*type) || type->kind == TYPE_FN;
        if (is_pointer_arithmetic) {
            a = LLVMBuildPtrToInt(c->llvm_builder, a, i64, "");
            b = LLVMBuildPtrToInt(c->llvm_builder, b, i64, "");
        }
        set_debug_pos(c, n->token.pos);

        LLVMValueRef result = NULL;
        if (bop.u && !type_is_signed(*type)) {
            result = bop.u(c->llvm_builder, a, b, "");
        } else {
            result = bop.i(c->llvm_builder, a, b, "");
        }

        if (is_pointer_arithmetic) {
            result = LLVMBuildIntToPtr(c->llvm_builder, result, type->llvm, "");
        }
        return result;
    }

    if (bcmp.i) {
        if (type_is_float(*type)) {
            return LLVMBuildFCmp(c->llvm_builder, bcmp.f, a, b, "");
        }

        if (bcmp.u && !type_is_signed(*type)) {
            return LLVMBuildICmp(c->llvm_builder, bcmp.u, a, b, "");
        } else {
            return LLVMBuildICmp(c->llvm_builder, bcmp.i, a, b, "");
        }
    }

    return NULL;
}
