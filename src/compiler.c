#include "compiler/compiler.h"
#include "basic.h"
#include "checker.h"
#include "error.h"
#include "lld.h"

#ifdef PLATFORM_X86_64_LINUX
#include <dirent.h>
#endif // PLATFORM_X86_64_LINUX

void link_flags_add_libpath(Link_Flags *ls, SV path)
{
#ifdef PLATFORM_X86_64_WINDOWS
    da_push(ls, arena_sprintf(&default_arena, "/libpath:" SV_Fmt, SV_Arg(path)));
#else
    da_push(ls, arena_sprintf(&default_arena, "-L" SV_Fmt, SV_Arg(path)));
#endif // PLATFORM_X86_64_WINDOWS
}

void link_flags_add_libname(Link_Flags *ls, SV name)
{
#ifdef PLATFORM_X86_64_LINUX
    da_push(ls, arena_sprintf(&default_arena, "-l" SV_Fmt, SV_Arg(name)));
#endif //  PLATFORM_X86_64_LINUX

#ifdef PLATFORM_ARM64_MACOS
    if (sv_has_suffix(name, SV_Lit(".framework"))) {
        da_push(ls, "-framework");
        da_push(ls, arena_sv_to_cstr(&default_arena, sv_strip_suffix(name, SV_Lit(".framework"))));
    } else {
        da_push(ls, arena_sprintf(&default_arena, "-l" SV_Fmt, SV_Arg(name)));
    }
#endif // PLATFORM_ARM64_MACOS

#ifdef PLATFORM_X86_64_WINDOWS
    da_push(ls, arena_sprintf(&default_arena, SV_Fmt ".lib", SV_Arg(name)));
#endif // PLATFORM_X86_64_WINDOWS
}

static void compiler_init_llvm_target_data(Compiler *c)
{
    if (LLVMInitializeNativeTarget() != 0) {
        error_standalone(EK_ERROR, "Failed to initialize native target");
        exit(1);
    }
    LLVMInitializeNativeAsmPrinter();

    c->llvm_context = LLVMContextCreate();
    c->llvm_module = LLVMModuleCreateWithNameInContext("", c->llvm_context);

    char *triple = LLVMGetDefaultTargetTriple();
    LLVMSetTarget(c->llvm_module, triple);

    char *error = NULL;

    LLVMTargetRef target = NULL;
    if (LLVMGetTargetFromTriple(triple, &target, &error)) {
        error_standalone(EK_ERROR, "%s", error);
        exit(1);
    }

    LLVMCodeGenOptLevel opt_level;
    switch (c->optimization_level) {
    case O0:
        opt_level = LLVMCodeGenLevelNone;
        break;

    case O1:
        opt_level = LLVMCodeGenLevelLess;
        break;

    case O2:
        opt_level = LLVMCodeGenLevelDefault;
        break;

    case O3:
        opt_level = LLVMCodeGenLevelAggressive;
        break;

    default:
        unreachable();
        break;
    }

    c->llvm_target_machine =
        LLVMCreateTargetMachine(target, triple, "generic", "", opt_level, LLVMRelocPIC, LLVMCodeModelDefault);
    c->llvm_target_data = LLVMCreateTargetDataLayout(c->llvm_target_machine);

    char *layout = LLVMCopyStringRepOfTargetData(c->llvm_target_data);
    LLVMSetDataLayout(c->llvm_module, layout);
    LLVMDisposeMessage(layout);

    // Initialize the common types
    {
        LLVMTypeRef slice_fields[] = {
            LLVMPointerTypeInContext(c->llvm_context, 0),
            LLVMInt64TypeInContext(c->llvm_context),
        };
        c->llvm_slice_type = LLVMStructTypeInContext(c->llvm_context, slice_fields, len(slice_fields), false);

        LLVMTypeRef trait_fields[] = {
            LLVMPointerTypeInContext(c->llvm_context, 0),
            LLVMPointerTypeInContext(c->llvm_context, 0),
            LLVMPointerTypeInContext(c->llvm_context, 0),
        };
        c->llvm_trait_type = LLVMStructTypeInContext(c->llvm_context, trait_fields, len(trait_fields), false);

        LLVMTypeRef dynamic_array_fields[] = {
            LLVMPointerTypeInContext(c->llvm_context, 0),
            LLVMInt64TypeInContext(c->llvm_context),
            LLVMInt64TypeInContext(c->llvm_context),
            c->llvm_trait_type,
        };
        c->llvm_dynamic_array_or_map_type =
            LLVMStructTypeInContext(c->llvm_context, dynamic_array_fields, len(dynamic_array_fields), false);
    }

    free(triple);
}

size_t compile_sizeof(Compiler *c, Type *type)
{
    if (!c->llvm_target_data) {
        compiler_init_llvm_target_data(c);
    }

    compile_type(c, type);
    if (!LLVMTypeIsSized(compile_type(c, type))) {
        return 0;
    }
    return LLVMABISizeOfType(c->llvm_target_data, compile_type(c, type));
}

size_t compile_offsetof(Compiler *c, Type *type, size_t index)
{
    if (!c->llvm_target_data) {
        compiler_init_llvm_target_data(c);
    }

    compile_type(c, type);
    assert(type->kind == TYPE_STRUCT);
    return type->spec.structt->fields[index].offset;
}

// Debug info builder, compile unit and module flags. Every module needs its own
static void worker_init_module(Compiler *c)
{
    c->llvm_builder = LLVMCreateBuilderInContext(c->llvm_context);
    c->llvm_debug_builder = LLVMCreateDIBuilder(c->llvm_module);

    c->llvm_debug_compile_unit = LLVMDIBuilderCreateCompileUnit(
        c->llvm_debug_builder,
        LLVMDWARFSourceLanguageC,
        get_debug_file(c, c->main_fn->node.token.pos.path),
        "glos",
        4,
        false,
        "",
        0,
        0,
        "",
        0,
        LLVMDWARFEmissionFull,
        0,
        0,
        0,
        "",
        0,
        "",
        0);

#ifdef PLATFORM_X86_64_WINDOWS
    LLVMTypeRef i32 = LLVMInt32TypeInContext(c->llvm_context);

    LLVMAddModuleFlag(
        c->llvm_module, LLVMModuleFlagBehaviorWarning, "CodeView", 8, LLVMValueAsMetadata(LLVMConstInt(i32, 1, 0)));

    LLVMAddModuleFlag(
        c->llvm_module,
        LLVMModuleFlagBehaviorWarning,
        "Debug Info Version",
        18,
        LLVMValueAsMetadata(LLVMConstInt(i32, LLVMDebugMetadataVersion(), 0)));
#endif // PLATFORM_X86_64_WINDOWS
}

// Create a compiler with its own LLVM context and module. The results of the analysis are shared with
// `program`, and must not be modified by the workers
static void worker_init(Compiler *w, const Compiler *program, Codegen_Shared *shared)
{
    *w = *program;
    w->program = program;
    w->shared = shared;

    w->llvm_context = NULL;
    w->llvm_target_data = NULL;
    w->llvm_strlen_fn_type = NULL;
    w->llvm_strlen_fn_value = NULL;

    memset(&w->llvm_values, 0, sizeof(w->llvm_values));
    memset(&w->llvm_types, 0, sizeof(w->llvm_types));
    memset(&w->llvm_debug_types, 0, sizeof(w->llvm_debug_types));
    memset(&w->llvm_debug_files, 0, sizeof(w->llvm_debug_files));
    memset(&w->type_info_cache, 0, sizeof(w->type_info_cache));
    memset(&w->arg_values, 0, sizeof(w->arg_values));
    memset(&w->group_values, 0, sizeof(w->group_values));
    memset(&w->defers, 0, sizeof(w->defers));
    memset(&w->inline_fns, 0, sizeof(w->inline_fns));

    compiler_init_llvm_target_data(w);
    worker_init_module(w);
}

// Codegen temporarily modifies the AST of the body it is compiling. Inline functions are compiled once per
// module, so only one thread at a time may be doing that
static Mutex inline_lock = MUTEX_INIT;

static void define_inline_fns(Compiler *c)
{
    // Defining one may append more
    for (size_t i = 0; i < c->inline_fns.count; i++) {
        mutex_lock(&inline_lock);
        define_fn(c, c->inline_fns.data[i]);
        mutex_unlock(&inline_lock);
    }
    c->inline_fns.count = 0;
}

static void worker_emit_object(Compiler *c)
{
    LLVMDIBuilderFinalize(c->llvm_debug_builder);
    LLVMDisposeDIBuilder(c->llvm_debug_builder);

    if (LLVMGetFirstFunction(c->llvm_module) || LLVMGetFirstGlobal(c->llvm_module)) {
        char passes[16];
        snprintf(passes, sizeof(passes), "default<O%d>", c->optimization_level);

        LLVMPassBuilderOptionsRef pass_builder_options = LLVMCreatePassBuilderOptions();
        LLVMRunPasses(c->llvm_module, passes, c->llvm_target_machine, pass_builder_options);
        LLVMDisposePassBuilderOptions(pass_builder_options);

        // LLVMPrintModuleToFile(c->llvm_module, "main.ll", NULL);
        char *error = NULL;
        // if (LLVMVerifyModule(c->llvm_module, LLVMReturnStatusAction, &error)) {
        //     error_standalone(EK_ERROR, "%s", error);
        //     exit(1);
        // }

        if (LLVMTargetMachineEmitToFile(
                c->llvm_target_machine, c->llvm_module, c->object_path, LLVMObjectFile, &error)) {
            error_standalone(EK_ERROR, "%s", error);
            exit(1);
        }
    } else {
        c->object_path = NULL; // This worker got nothing to do
    }

    LLVMDisposeTargetData(c->llvm_target_data);
    LLVMDisposeTargetMachine(c->llvm_target_machine);
    LLVMDisposeBuilder(c->llvm_builder);
    LLVMDisposeModule(c->llvm_module);
    LLVMContextDispose(c->llvm_context);
}

typedef struct {
    Compiler compiler;
    Thread   thread;
    bool     is_first;
} Worker;

static void worker_main(void *arg)
{
    Worker   *worker = arg;
    Compiler *c = &worker->compiler;

    if (worker->is_first) {
        // The setup done on the main thread may have asked for inline functions
        define_inline_fns(c);
        queue_done(c->shared);
    }

    Node_Fn *fn = NULL;
    while (queue_pop(c->shared, &fn)) {
        define_fn(c, fn);
        define_inline_fns(c);
        queue_done(c->shared);
    }

    worker_emit_object(c);

    ht_free(&c->llvm_values);
    ht_free(&c->llvm_types);
    ht_free(&c->llvm_debug_types);
    ht_free(&c->llvm_debug_files);
    ht_free(&c->type_info_cache);
    da_free(&c->arg_values);
    da_free(&c->group_values);
    da_free(&c->defers);
    da_free(&c->inline_fns);
    sb_free(&default_sb);
    arena_free(&temp_arena);
}

// Matches the stack size of the main thread, the code generator is recursive
#define CODEGEN_STACK_SIZE (64 * 1024 * 1024)

void compiler_build(Compiler *c, const char *output_path)
{
    const void *checkpoint = arena_alloc(&temp_arena, 0);

    assert(c->cmd);
    assert(c->modules);
    assert(c->main_fn);

    if (!c->llvm_context) {
        compiler_init_llvm_target_data(c);
    }

    c->llvm_attribute_sret = LLVMGetEnumAttributeKindForName("sret", strlen("sret"));
    c->llvm_attribute_byval = LLVMGetEnumAttributeKindForName("byval", strlen("byval"));
    c->llvm_attribute_inlinehint = LLVMGetEnumAttributeKindForName("inlinehint", strlen("inlinehint"));

    size_t jobs = c->jobs;
    if (!jobs) {
        jobs = thread_hardware_count();
    }

#ifdef PLATFORM_X86_64_WINDOWS
    if (c->run) {
        temporary_files_push(temp_replace_suffix(output_path, EXE_FILE_EXTENSION, ".pdb"));
    }
#endif // PLATFORM_X86_64_WINDOWS

    Codegen_Shared shared = {.lock = MUTEX_INIT, .changed = COND_INIT};
    Worker        *workers = calloc(jobs, sizeof(*workers));
    for (size_t i = 0; i < jobs; i++) {
        Compiler *w = &workers[i].compiler;
        worker_init(w, c, &shared);

        const char *suffix = arena_sprintf(&default_arena, ".%zu" OBJ_FILE_EXTENSION, i);
        w->object_path = temp_replace_suffix(output_path, EXE_FILE_EXTENSION, suffix);
        temporary_files_push(w->object_path);
    }

    perf_begin();
    {
        Compiler *first = &workers[0].compiler;
        workers[0].is_first = true;
        shared.pending++; // Released by the first worker once it has finished the setup

        if (c->error_enums_list.count) {
            compile_var_def(first, c->error_enums_var);

            LLVMValueRef *enums = arena_alloc(&default_arena, c->error_enums_list.count * sizeof(*enums));
            for (size_t i = 0; i < c->error_enums_list.count; i++) {
                enums[i] = compile_type_info(first, &c->error_enums_list.data[i]->node.type);
            }

            LLVMValueRef slice = create_const_slice_from_memory(
                first, LLVMPointerTypeInContext(first->llvm_context, 0), enums, c->error_enums_list.count);

            arena_reset(&default_arena, enums);
            LLVMSetInitializer(cg_get(first, c->error_enums_var->definition_spec), slice);
        }

        const Const_Value entry = get_const_definition_value(c, c->builtin_module, sv_from_cstr("runtime_entry"), NULL);
        assert(entry.kind == CONST_VALUE_FN);
        compile_fn(first, entry.as.fn);
    }

    for (size_t i = 0; i < jobs; i++) {
        if (!thread_start(&workers[i].thread, worker_main, &workers[i], CODEGEN_STACK_SIZE)) {
            error_standalone(EK_ERROR, "Could not start a code generation thread");
            exit(1);
        }
    }

    Cmd object_paths = {0};
    for (size_t i = 0; i < jobs; i++) {
        thread_join(workers[i].thread);
        if (workers[i].compiler.object_path) {
            cmd_push(&object_paths, workers[i].compiler.object_path);
        }
        arena_free(&workers[i].compiler.wrappers_arena);
    }
    free(workers);
    da_free(&shared.queue);
    ht_free(&shared.symbols);
    ht_free(&shared.type_infos);
    ht_free(&shared.names);
    arena_free(&shared.arena);
    perf_end("LLVM code generation and object emission");

    LLVMDisposeTargetData(c->llvm_target_data);
    LLVMDisposeTargetMachine(c->llvm_target_machine);
    LLVMDisposeModule(c->llvm_module);
    LLVMContextDispose(c->llvm_context);

    perf_begin();
    {
#ifdef PLATFORM_X86_64_LINUX
        cmd_push(c->cmd, "ld.lld");

        if (file_exists("/lib64/ld-linux-x86-64.so.2")) {
            cmd_push(c->cmd, "-dynamic-linker", "/lib64/ld-linux-x86-64.so.2");
        } else {
            cmd_push(c->cmd, "-dynamic-linker", "/lib/ld-musl-x86_64.so.1");
        }

        cmd_push(c->cmd, "-o", output_path);
        cmd_push_many(c->cmd, object_paths.data, object_paths.count);

        static const char *libc_dirs[] = {
            "/usr/lib/x86_64-linux-gnu",
            "/lib/x86_64-linux-gnu",
            "/usr/lib64",
            "/usr/lib",
            "/lib64",
            "/lib",
        };

        const char *libc_dir = NULL;
        const char *libc_crt1_path = NULL;
        const char *libc_crti_path = NULL;
        const char *libc_crtn_path = NULL;
        for (size_t i = 0; i < len(libc_dirs); i++) {
            const char *it = libc_dirs[i];

            libc_crt1_path = arena_sprintf(&temp_arena, "%s/crt1.o", libc_dirs[i]);
            if (file_exists(libc_crt1_path)) {
                libc_dir = it;
                libc_crti_path = arena_sprintf(&temp_arena, "%s/crti.o", libc_dirs[i]);
                libc_crtn_path = arena_sprintf(&temp_arena, "%s/crtn.o", libc_dirs[i]);
                break;
            }

            arena_reset(&temp_arena, libc_crt1_path);
        }

        if (!libc_dir) {
            error_standalone(EK_ERROR, "Could not find the C runtime objects. Make sure a C SDK is setup properly.");
            exit(1);
        }

        cmd_push(c->cmd, "-L", libc_dir);
        cmd_push(c->cmd, libc_crt1_path, libc_crti_path, libc_crtn_path);

        static const char *gcc_base_dirs[] = {
            "/usr/lib/gcc/x86_64-linux-gnu",
            "/usr/lib/gcc/x86_64-unknown-linux-gnu", // Void Linux (glibc)
            "/usr/lib/gcc/x86_64-linux-musl",        // Void Linux (musl)
            "/usr/lib/gcc/x86_64-pc-linux-gnu",      // Arch, Gentoo
            "/usr/lib/gcc/x86_64-redhat-linux",      // Fedora, RHEL, CentOS
            "/usr/lib/gcc/x86_64-alpine-linux-musl", // Alpine
            "/usr/lib/gcc/x86_64-amazon-linux",      // Amazon Linux
            "/usr/lib/gcc/x86_64-mageia-linux-gnu",  // Mageia
            "/usr/lib/x86_64-redhat-linux",
            "/usr/lib64/gcc/x86_64-linux-gnu",
            "/usr/lib64/gcc/x86_64-redhat-linux",
            "/usr/lib64/gcc/x86_64-suse-linux",      // openSUSE
            "/usr/lib64/gcc/x86_64-slackware-linux", // Slackware
            "/usr/lib/gcc",
            "/usr/lib64/gcc",
        };

        {
            const void *checkpoint = arena_alloc(&temp_arena, 0);
            for (size_t i = 0; i < len(gcc_base_dirs); i++) {
                DIR *dir = opendir(gcc_base_dirs[i]);
                if (!dir) {
                    continue;
                }

                struct dirent *ent = NULL;
                const char    *match = NULL;
                while ((ent = readdir(dir)) != NULL) {
                    if (ent->d_name[0] == '.') {
                        continue;
                    }

                    const char *candidate = arena_sprintf(&temp_arena, "%s/%s/libgcc.a", gcc_base_dirs[i], ent->d_name);
                    if (file_exists(candidate)) {
                        match = candidate;
                        break;
                    }
                    arena_reset(&temp_arena, checkpoint);
                }
                closedir(dir);

                if (match) {
                    cmd_push(c->cmd, match);
                    break;
                }
            }
        }

        cmd_push_many(c->cmd, c->link_flags->data, c->link_flags->count);
        cmd_push(c->cmd, "-lc", "-lm");
#endif // PLATFORM_X86_64_LINUX

#ifdef PLATFORM_ARM64_MACOS
        const char *sdk_path = NULL;
        {
            cmd_push(c->cmd, "xcrun", "--show-sdk-path");
            FILE *f = NULL;
            Proc  proc = cmd_run_async(c->cmd, (Cmd_Stdio) {.out = &f});
            if (proc.id == PROC_INVALID) {
                error_standalone(EK_ERROR, "Could not execute 'xcrun'. Make sure a C SDK is setup properly.");
                exit(1);
            }

            SV sv = {0};
            if (!read_fp(f, &sv, &temp_arena, true)) {
                error_standalone(EK_ERROR, "Could not read standard output of 'xcrun'");
                exit(1);
            }

            const int code = proc_wait(proc);
            if (code) {
                error_standalone(EK_ERROR, "Process 'xcrun' exited abnormally with code %d", code);
                exit(1);
            }

            sv = sv_strip_suffix(sv, SV_Lit("\n"));
            if (sv.count) {
                sdk_path = arena_sv_to_cstr(&temp_arena, sv);
            } else {
                sdk_path = "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk";
            }
        }

        const char *sdk_version = NULL;
        {
            cmd_push(c->cmd, "xcrun", "--show-sdk-version");
            FILE *f = NULL;
            Proc  proc = cmd_run_async(c->cmd, (Cmd_Stdio) {.out = &f});
            if (proc.id == PROC_INVALID) {
                error_standalone(EK_ERROR, "Could not execute 'xcrun'. Make sure a C SDK is setup properly.");
                exit(1);
            }

            SV sv = {0};
            if (!read_fp(f, &sv, &temp_arena, true)) {
                error_standalone(EK_ERROR, "Could not read standard output of 'xcrun'");
                exit(1);
            }

            const int code = proc_wait(proc);
            if (code) {
                error_standalone(EK_ERROR, "Process 'xcrun' exited abnormally with code %d", code);
                exit(1);
            }

            sv = sv_strip_suffix(sv, SV_Lit("\n"));
            if (sv.count) {
                sdk_version = arena_sv_to_cstr(&temp_arena, sv);
            } else {
                sdk_version = "14.0";
            }
        }

        cmd_push(c->cmd, "ld64.lld");
        cmd_push(c->cmd, "-arch", "arm64");
        cmd_push(c->cmd, "-platform_version", "macos", sdk_version, sdk_version);
        cmd_push(c->cmd, "-o", output_path);
        cmd_push_many(c->cmd, object_paths.data, object_paths.count);

        cmd_push(c->cmd, "-syslibroot", sdk_path);
        cmd_push_many(c->cmd, c->link_flags->data, c->link_flags->count);
        cmd_push(c->cmd, "-lSystem", "-lm");
#endif // PLATFORM_ARM64_MACOS

#ifdef PLATFORM_X86_64_WINDOWS
        cmd_push(c->cmd, "lld-link");
        cmd_push(c->cmd, arena_sprintf(&temp_arena, "/out:%s", output_path));
        cmd_push_many(c->cmd, object_paths.data, object_paths.count);

        cmd_push(c->cmd, "/debug", "/defaultlib:libcmt", "/ignore:4099");
        cmd_push_many(c->cmd, c->link_flags->data, c->link_flags->count);
#endif // PLATFORM_X86_64_WINDOWS

        const int code = run_lld(c->cmd->data, c->cmd->count);
        if (code != 0) {
            error_standalone(EK_ERROR, "Linker exited abnormally with code %d", code);
            exit(1);
        }
        c->cmd->count = 0;
    }
    perf_end("Linking object files");

    cmd_free(&object_paths);
    ht_free(&c->llvm_types);
    ht_free(&c->llvm_debug_files);
    ht_free(&c->type_info_cache);

    da_free(&c->error_enums_list);

    ht_free(&c->methods_table);
    da_free(&c->methods_to_check);

    ht_free(&c->map_operators);

    da_free(&c->partial_stack);

    ht_free(&c->monomorph_intern);
    ht_free(&c->monomorph_replacements);
    da_free(&c->monomorph_parameters);
    da_free(&c->monomorphization_stack);

    da_free(&c->context.defines);
    da_free(&c->context.imports);

    da_free(&c->struct_fields);
    da_free(&c->trait_methods);
    da_free(&c->designated_initializers);

    arena_reset(&temp_arena, checkpoint);
}
