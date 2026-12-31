#ifndef COMPILER_H
#define COMPILER_H

#include "context.h"
#include "node.h"
#include "parser.h"
#include "thread.h"

#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

typedef DA(const char *) Link_Flags;

void link_flags_add_libpath(Link_Flags *ls, SV path);
void link_flags_add_libname(Link_Flags *ls, SV name);

typedef struct {
    Node_Fn *hash;
    Node_Fn *compare;
} Map_Operator;

typedef struct {
    uintptr_t uid;
    SV        name;

    // The following does not contribute to the hash
    Node      *receiver_node;
    Node_Atom *distinct;
} Method_Spec;

typedef struct {
    Node_Polymorph *from;
    Type            type;
    Const_Value     value;
    Node_Polymorph *to_polymorph;
} Monomorph_Parameter;

typedef struct {
    Node *from; // The node that was monomorphized from
    Node *into; // The node that was monomorphized into

    Node    *site;    // The site of the monomorphization
    Node_Fn *site_fn; // The function in which the monomorphization occured
} Monomorphization;

typedef struct {
    Node        *from;
    Type        *param_types;
    Const_Value *param_values;
    size_t       params_count;
} Monomorph_Spec;

// ```
// foo :: (x: $T) {}
//
// main :: () {
//
//     |-----| -> expr
//     foo(69)
//     |-|
//      ^-- node, is_fn, is_method
// }
// ```
typedef struct {
    Node *expr; // The entire expression at the call site
    Node *node; // The thing being monomorphized at the call site
    bool  is_method;
} Monomorphizing_Site;

typedef struct {
    LLVMValueRef value;
    Node_Fn     *format;
} Type_Info;

// Shared by all the codegen workers. Everything here is protected by `lock`
typedef struct {
    Mutex lock;
    Cond  changed;

    DA(Node_Fn *) queue; // Functions which need a body
    size_t head;
    size_t pending; // Queued + being compiled

    HT(const void *, const char *) symbols;
    HT(Type, const char *) type_infos;
    HT(const char *, bool) names;
    size_t names_iota;
    Arena  arena;
} Codegen_Shared;

typedef enum {
    O0,
    O1,
    O2,
    O3,
} Optimization_Level;

typedef struct Compiler Compiler;
struct Compiler {
    // Provided by the driver
    size_t             jobs; // Number of codegen threads, 0 means default
    bool               run;
    Optimization_Level optimization_level;

    Type main_fn_type;
    Type u8_slice_type;

    DA(Type_Struct_Field) struct_fields;
    DA(Type_Trait_Method) trait_methods;

    DA(Node *) designated_initializers;

    Type interpolation_type;
    Type interpolation_marker_type;

    HT(Type, Map_Operator) map_operators;

    DA(Node *) partial_stack;

    HT(Method_Spec, Node_Fn *) methods_table;
    DA(Node_Fn *) methods_to_check;

    Type ordering_type;
    Type equivalence_type;

    Node *current_comptime_conditional_stmt;

    HT(Monomorph_Spec, Node *) monomorph_intern;
    HT(void *, void *) monomorph_replacements;

    struct {
        DA_Fields(Monomorph_Parameter);
        size_t begin;
    } monomorph_parameters;
    DA(Monomorphization) monomorphization_stack;

    // Before the monomorphization begins, aka, during the parameter inference
    Monomorphizing_Site monomorphizing_site;

    bool dont_allow_polymorphs;

    Node_Atom *error_enums_var;
    DA(Node_Enum *) error_enums_list;

    // These are used both by the analyzer and the compiler
    Context context;

    Parser  *parser;
    Modules *modules;
    Node_Fn *main_fn;

    Module *main_module;
    Module *builtin_module;
    Module *fmt_module;
    Module *hash_module;
    Module *C_module;

    Type type_info_type;         // This holds `Type_Info`
    Type type_info_pointer_type; // This holds `&Type_Info`

    size_t            type_info_variants[COUNT_TYPES];
    const Type_Union *type_info_variants_union;

    Type source_code_location_type;
    Type format_type;
    Type hasher_type;

    Type        allocator_type;
    Const_Value default_allocator;

    Node_Fn *builtin__runtime_panic; // builtin.runtime_panic()
    Node_Fn *hash__Hasher__bytes;    // hash.Hasher.bytes()
    Node_Fn *hash__Hasher__float32;  // hash.Hasher.float32()
    Node_Fn *hash__Hasher__float64;  // hash.Hasher.float64()
    Node_Fn *hash__Hasher__finish;   // hash.Hasher.finish()
    Node_Fn *C__memcmp;              // C.memcmp()

    // Rest all are only used by compiler
    Cmd        *cmd;
    Link_Flags *link_flags;

    DA(Node *) defers;
    size_t defers_start;
    size_t loop_defers_start;

    DA(LLVMValueRef) arg_values;
    DA(LLVMValueRef) group_values;

    LLVMContextRef       llvm_context;
    LLVMModuleRef        llvm_module;
    LLVMTargetDataRef    llvm_target_data;
    LLVMTargetMachineRef llvm_target_machine;

    LLVMBuilderRef llvm_builder;
    LLVMValueRef   llvm_fn;
    LLVMValueRef   llvm_fn_last_alloca;

    unsigned int llvm_attribute_sret;
    unsigned int llvm_attribute_byval;
    unsigned int llvm_attribute_inlinehint;

    LLVMBasicBlockRef llvm_loop_break;
    LLVMBasicBlockRef llvm_loop_continue;

    LLVMDIBuilderRef llvm_debug_builder;
    LLVMMetadataRef  llvm_debug_compile_unit;
    LLVMMetadataRef  llvm_debug_scope;

    HT(const char *, LLVMMetadataRef) llvm_debug_files;

    HT(Type, Type_Info) type_info_cache;

    // Slice :: struct {
    //     data:  rawptr
    //     count: s64
    // }
    LLVMTypeRef llvm_slice_type;

    // Trait :: struct {
    //     type: Type
    //     data: rawptr
    //     impl: &[N]Trait_Method
    // }
    LLVMTypeRef llvm_trait_type;

    // Dynamic_Array_Or_Map :: struct {
    //     data:      rawptr
    //     count:     s64
    //     capacity:  s64
    //     allocator: Allocator
    // }
    LLVMTypeRef llvm_dynamic_array_or_map_type;

    // strlen
    LLVMTypeRef  llvm_strlen_fn_type;
    LLVMValueRef llvm_strlen_fn_value;

    // llvm.vector.reduce.and
    unsigned int llvm_vector_reduce_and_intrinsic;

    // LLVM handles belonging to this worker's context and module
    HT(const void *, LLVMValueRef) llvm_values;
    HT(const void *, LLVMTypeRef) llvm_types;
    HT(const void *, LLVMMetadataRef) llvm_debug_types;

    // Parallel code generation (only set in the workers)
    Codegen_Shared *shared;
    const Compiler *program;    // The compiler which ran the analysis, read only
    DA(Node_Fn *) inline_fns;   // Inline functions which this module still has to define
    Arena       wrappers_arena; // Trait method wrappers, which live as long as the program
    const char *object_path;
};

size_t compile_sizeof(Compiler *c, Type *type);
size_t compile_offsetof(Compiler *c, Type *type, size_t index);
void   compiler_build(Compiler *c, const char *output_path);

#endif // COMPILER_H
