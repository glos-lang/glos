#ifndef COMPILER_INTERNAL_H
#define COMPILER_INTERNAL_H

#include "../compiler.h"
#include "../contract.h"
#include <llvm-c/Analysis.h>
#include <llvm-c/Comdat.h>
#include <llvm-c/Core.h>
#include <llvm-c/DebugInfo.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

// Basics //////////////////////////////////////////////////////////////////////////////////////////
#define ABI_DIRECT_TYPES_MAX 2

typedef struct {
    LLVMTypeRef type; // The type that this info is for

    LLVMTypeRef direct_types[ABI_DIRECT_TYPES_MAX];
    size_t      direct_types_count;

    bool is_empty;
} ABI_Info;

typedef struct {
    ABI_Info *args;
    size_t    args_count;

    ABI_Info return_abi;
    Type    *return_type;

    LLVMTypeRef *actual_args;
    size_t       actual_args_count;

    bool   is_variadic;
    size_t variadics_start;
} ABI;

typedef struct {
    Type        *type;
    LLVMValueRef value;
} Typed_LLVM_Value;

#define i64_from_int128(n) (n).low

// Utilities ///////////////////////////////////////////////////////////////////////////////////////
LLVMValueRef get_load_ptr(LLVMValueRef value);
LLVMValueRef undo_load(LLVMValueRef value);

// NOTE: Use this instead of LLVMBuildPhi. Otherwise the assumptions of the compiler will be wrong
LLVMValueRef
llvm_build_phi(Compiler *c, LLVMTypeRef type, LLVMValueRef *values, LLVMBasicBlockRef *blocks, size_t count);

const char     *temp_nested_fn_name(Node_Fn *fn, Module *module);
LLVMMetadataRef get_debug_file(Compiler *c, const char *path);
LLVMMetadataRef get_scope_of_definition(Compiler *c, Node *node, Node_Fn *defined_in);
void            set_debug_pos(Compiler *c, Pos pos);

LLVMValueRef compile_alloca(Compiler *c, LLVMTypeRef type);
LLVMValueRef compile_cast(Compiler *c, LLVMValueRef from, LLVMTypeRef to, bool is_from_signed, bool is_to_signed);
LLVMValueRef compile_ptr_offset(Compiler *c, LLVMValueRef ptr, size_t offset);

Typed_LLVM_Value compile_fn_to_typed_llvm_value(Compiler *c, Node_Fn *fn);
void compile_panic(Compiler *c, Pos pos, Contract_Panic panic, LLVMValueRef v1, LLVMValueRef v2, LLVMValueRef v3);

LLVMValueRef
     compile_vector_load(Compiler *c, LLVMValueRef src, LLVMTypeRef element, size_t count, LLVMValueRef src_begin);
void compile_vector_store(
    Compiler *c, LLVMValueRef dst, LLVMValueRef src, LLVMTypeRef element, size_t count, LLVMValueRef dst_begin);

LLVMValueRef
compile_arith_op(Compiler *c, Type *type, LLVMValueRef a, LLVMValueRef b, Node *n, Operator op, Token_Kind token_kind);

// Shared //////////////////////////////////////////////////////////////////////////////////////////
LLVMValueRef    cg_get(Compiler *c, const void *key);
void            cg_set(Compiler *c, const void *key, LLVMValueRef value);
LLVMMetadataRef cg_get_debug(Compiler *c, const void *key);
void            cg_set_debug(Compiler *c, const void *key, LLVMMetadataRef value);

const char *shared_symbol(Compiler *c, const void *key, const char *base, bool exact, bool *owner);
const char *shared_type_info_symbol(Compiler *c, Type type, bool *owner);

LLVMValueRef declare_shared_global(Compiler *c, const char *name, bool is_thread_local);
void         publish_shared_global(LLVMValueRef global, const char *name);

void queue_push(Codegen_Shared *s, Node_Fn *fn);
bool queue_pop(Codegen_Shared *s, Node_Fn **fn);
void queue_done(Codegen_Shared *s);

// Types ///////////////////////////////////////////////////////////////////////////////////////////
LLVMTypeRef     compile_type(Compiler *c, const Type *type);
LLVMTypeRef     compile_fn_type(Compiler *c, Type type, ABI *abi);
LLVMTypeRef     fn_signature(Compiler *c, Type type);
LLVMMetadataRef get_debug_for_type(Compiler *c, Type *type);

// Runtime Type Information ////////////////////////////////////////////////////////////////////////
typedef struct {
    Type *type;

    size_t      variant_index;
    Type_Info  *type_info;
    const char *symbol;

    LLVMValueRef ti_fields[5];
    size_t       ti_fields_iota;

    LLVMValueRef tiv_fields[3];
    size_t       tiv_fields_iota;

    LLVMValueRef done;
} Type_Info_Compiler;

LLVMValueRef compile_type_info(Compiler *c, Type *type);

// ABI /////////////////////////////////////////////////////////////////////////////////////////////
ABI_Info get_abi_info_for_type(Compiler *c, Type *type, bool is_arg);

void        abi_set_return_type(Compiler *c, ABI *abi, Type *type);
void        abi_set_argument_type(Compiler *c, ABI *abi, size_t index, Type *type);
void        abi_set_variadic_at(ABI *abi, size_t index);
LLVMTypeRef abi_finalize(Compiler *c, ABI *abi);

typedef struct {
    const void *checkpoint;

    LLVMMetadataRef debug_pos;
    size_t          arg_values_start;

    ABI_Info  return_info;
    ABI_Info *args_info;
    size_t    args_count;

    Typed_LLVM_Value fn;
    LLVMTypeRef      fn_type;

    const Type_Fn *fn_spec;
} Call_Compiler;

void         compile_call_begin(Compiler *c, Call_Compiler *call, Typed_LLVM_Value fn, size_t args_count);
void         compile_call_arg(Compiler *c, Call_Compiler *call, size_t arg_index, Typed_LLVM_Value *arg);
LLVMValueRef compile_call_finalize(Compiler *c, Call_Compiler *call, bool raw, bool ref);
LLVMValueRef compile_call(Compiler *c, Typed_LLVM_Value fn, Typed_LLVM_Value *args, size_t args_count, bool ref);

void compile_return(Compiler *c, Node *n, LLVMValueRef value, const size_t group_values_count_save);
void compile_return_error(Compiler *c, Node *n, LLVMValueRef error);

// Constant Values /////////////////////////////////////////////////////////////////////////////////
LLVMValueRef compile_const_value_into_memory(Compiler *c, LLVMValueRef value);
LLVMValueRef compile_string_into_const_value(Compiler *c, SV sv);

LLVMValueRef create_const_slice_from_memory(Compiler *c, LLVMTypeRef element, LLVMValueRef *memory, size_t count);
LLVMValueRef create_const_struct_from_single_value_if_not_already(Compiler *c, LLVMValueRef value);

LLVMValueRef compile_const_value(Compiler *c, Const_Value value, Type type);

// Expressions /////////////////////////////////////////////////////////////////////////////////////
LLVMValueRef compile_trait_impl(Compiler *c, Type_Trait_Impl *impl);
LLVMValueRef compile_ident(Compiler *c, Node *n, Node_Atom *definition, bool ref);
LLVMValueRef compile_fn(Compiler *c, Node_Fn *fn); // Declares only, the body is queued
void         define_fn(Compiler *c, Node_Fn *fn);
void compile_optional_arguments(Compiler *c, Typed_LLVM_Value *args, const Type_Fn *fn_spec, Pos caller_location);

LLVMValueRef compile_expr_atom(Compiler *c, Node_Atom *atom, bool ref);
LLVMValueRef compile_expr_throw(Compiler *c, Node_Throw *throw_, bool ref);
LLVMValueRef compile_expr_unary(Compiler *c, Node_Unary *unary, bool ref);
LLVMValueRef compile_expr_binary(Compiler *c, Node_Binary *binary);
LLVMValueRef compile_expr_member(Compiler *c, Node_Member *member, bool ref);
LLVMValueRef compile_expr_interpolation(Compiler *c, Node_Interpolation *interpolation, bool ref);
LLVMValueRef compile_expr_compound(Compiler *c, Node_Compound *compound, bool ref);
LLVMValueRef compile_expr_call(Compiler *c, Node_Call *call, bool ref);
LLVMValueRef compile_expr_index(Compiler *c, Node_Index *index, bool ref);
LLVMValueRef compile_expr_if(Compiler *c, Node_If *iff, bool ref);
LLVMValueRef compile_expr_impl(Compiler *c, Node *n, bool ref);
LLVMValueRef compile_expr(Compiler *c, Node *n, bool ref);

// Statements //////////////////////////////////////////////////////////////////////////////////////
void compile_var_def(Compiler *c, Node_Atom *it);
void compile_local_var_debug(Compiler *c, Node_Atom *it, LLVMMetadataRef var_debug_type);
void compile_defers(Compiler *c, size_t from, bool rollback);

void compile_stmt_define(Compiler *c, Node_Define *define);
void compile_stmt_block(Compiler *c, Node_Block *block);
void compile_stmt_if(Compiler *c, Node_If *iff);
void compile_stmt_for(Compiler *c, Node_For *forr);
void compile_stmt_switch(Compiler *c, Node_Switch *sw);
void compile_stmt_return(Compiler *c, Node_Return *returnn);
void compile_stmt(Compiler *c, Node *n);

#endif // COMPILER_INTERNAL_H
