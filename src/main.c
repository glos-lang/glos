#include "basic.h"
#include "checker.h"
#include "compiler.h"
#include "error.h"
#include "parser.h"
#include <stdio.h>
#include <stdlib.h>

static void usage(FILE *f) {
    afprintf(f, ANSI_COLOR_CYAN | ANSI_BOLD, "Usage:\n");
    afprintf(f, ANSI_COLOR_GREEN | ANSI_BOLD, "    glos");
    fprintf(
        f,
        " [FLAGS...] INPUT\n"
        "\n");

    afprintf(f, ANSI_COLOR_CYAN | ANSI_BOLD, "Flags:\n");

    static const struct {
        const char *flag;
        const char *desc;
    } flags[] = {
        {"h", "             Show this message"},
        {"r", "             Run the program"},
        {"R", "             Run the program in the parent directory of the input"},
        {"o", "OUTPUT       Set the output path"},
        {"O", "LEVEL        Set the optimization level [0: None (Default), 1: Less, 2: Medium, 3: Aggressive]"},
        {"j", "JOBS         Set the number of code generation threads [Default: all cores, 1 for -O2 and -O3]"},
        {"L", "PATH         Add a library search path"},
        {"l", "NAME         Add a library"},
        {"-", "             End of compiler options. All following arguments are passed to the program if ran"},
    };

    for (size_t i = 0; i < len(flags); i++) {
        afprintf(f, ANSI_COLOR_MAGENTA, "    -%s", flags[i].flag);
        afprintf(f, ANSI_COLOR_DEFAULT, " %s\n", flags[i].desc);
    }
}

static const char *shift(int *argc, char ***argv, const char *expected) {
    if (*argc <= 0) {
        error_standalone(EK_ERROR, "%s not provided\n", expected);
        usage(stderr);
        exit(1);
    }

    (*argc)--;
    return *(*argv)++;
}

static const char *get_path_last(const char *path) {
    SV sv = sv_from_cstr(path);
    if (sv.count && sv.data[sv.count - 1] == '/') {
        sv.count--;
    }

    for (size_t i = sv.count; i > 0; i--) {
        if (sv.data[i - 1] == '/') {
            return path + i;
        }
    }

    return NULL;
}

static const char *get_temp_file_path(void) {
#ifdef PLATFORM_X86_64_WINDOWS
    static char dir[MAX_PATH + 1];
    static char path[MAX_PATH + 1];

    DWORD count = GetTempPathA(sizeof(dir), dir);
    if (count == 0 || count >= sizeof(dir)) {
        return NULL;
    }

    if (GetTempFileNameA(dir, "glos", 0, path) == 0) {
        return NULL;
    }

    unixify_path_separators_inplace(path, strlen(path));
    return path;
#else
    static char path[] = "/tmp/glos_XXXXXX";

    int fd = mkstemp(path);
    if (fd < 0) {
        return NULL;
    }

    close(fd);
    return path;
#endif // PLATFORM_X86_64_WINDOWS
}

static const char *get_std_path(Arena *a, SV sv) {
    for (size_t i = sv.count; i; i--) {
        if (sv.data[i - 1] == '/') {
            sv.count = i;
            break;
        }
    }

    return arena_sprintf(a, SV_Fmt "std", SV_Arg(sv));
}

static Module *import_std_module(Compiler *c, SV name) {
    const SV    root = c->parser->std;
    const char *absolute_path = get_absolute_path(root, name, &default_arena);
    assert(directory_exists(absolute_path));

    Module *module = module_get(c->parser, absolute_path);
    if (module->name.count) {
        arena_reset(&default_arena, absolute_path);
        return module;
    }
    module->name = name;

    c->parser->module_current = module;
    switch (parse_directory(c->parser, module->relative_path)) {
    case PARSE_OK:
        // Pass
        break;

    case PARSE_FAILURE:
        error_standalone(EK_ERROR, "Could not read directory '%s'", module->relative_path);
        exit(1);
        break;

    case PARSE_EMPTY_DIRECTORY:
        error_standalone(EK_ERROR, "Directory '%s' does not contain any glos files", module->relative_path);
        exit(1);
        break;

    default:
        unreachable();
    }
    c->parser->module_current = NULL;

    return module;
}

int main(int argc, char **argv) {
    basic_init();
    atexit(warnings_flush);

    shift(&argc, &argv, NULL); // The program
    if (!argc) {
        usage(stdout);
        exit(0);
    }

    int result = 0;
    Cmd cmd = {0};

    const SV self = get_self_path(&default_arena);
    if (!self.data) {
        error_standalone(EK_ERROR, "Could not get the path of the compiler");
        exit(1);
    }

    const SV cwd = get_cwd(&default_arena);
    if (!cwd.data) {
        error_standalone(EK_ERROR, "Could not get the path of the current working directory");
        exit(1);
    }

    const char *input_path = NULL;
    const char *output_path = NULL;
    Link_Flags  link_flags = {0};
    bool        run_in_parent = false;

    static Compiler compiler = {0};
    while (argc) {
        const char *arg = shift(&argc, &argv, "Input path");
        if (*arg == '-') {
            if (!strcmp(arg, "-h")) {
                usage(stdout);
                exit(0);
            } else if (!strcmp(arg, "-r")) {
                if (output_path) {
                    error_standalone(EK_ERROR, "The '-r' and '-o' flags cannot be combined");
                    exit(1);
                }

                if (compiler.run && run_in_parent) {
                    error_standalone(EK_ERROR, "The '-r' and '-R' flags cannot be combined");
                    exit(1);
                }

                compiler.run = true;
            } else if (!strcmp(arg, "-R")) {
                if (output_path) {
                    error_standalone(EK_ERROR, "The '-r' and '-o' flags cannot be combined");
                    exit(1);
                }

                if (compiler.run && !run_in_parent) {
                    error_standalone(EK_ERROR, "The '-r' and '-R' flags cannot be combined");
                    exit(1);
                }

                compiler.run = true;
                run_in_parent = true;
            } else if (!strcmp(arg, "-o")) {
                if (compiler.run) {
                    error_standalone(EK_ERROR, "The '-r' and '-o' flags cannot be combined");
                    exit(1);
                }

                if (output_path) {
                    error_standalone(EK_ERROR, "Multiple output paths provided");
                    exit(1);
                }

                output_path = shift(&argc, &argv, "Output path");
            } else if (!strcmp(arg, "--")) {
                break;
            } else if (arg[1] == 'O') {
                const char *level = &arg[2];
                if (*level == '\0') {
                    level = shift(&argc, &argv, "Optimization Level");
                }

                if (!strcmp(level, "0")) {
                    compiler.optimization_level = O0;
                } else if (!strcmp(level, "1")) {
                    compiler.optimization_level = O1;
                } else if (!strcmp(level, "2")) {
                    compiler.optimization_level = O2;
                } else if (!strcmp(level, "3")) {
                    compiler.optimization_level = O3;
                } else {
                    error_standalone(EK_ERROR, "Invalid optimization level '%s'\n", level);
                    usage(stderr);
                    exit(1);
                }
            } else if (arg[1] == 'j') {
                const char *value = &arg[2];
                if (*value == '\0') {
                    value = shift(&argc, &argv, "Job count");
                }

                char      *end = NULL;
                const long jobs = strtol(value, &end, 10);
                if (*value == '\0' || *end != '\0' || jobs < 1 || jobs > 256) {
                    error_standalone(EK_ERROR, "Invalid job count '%s'\n", value);
                    usage(stderr);
                    exit(1);
                }
                compiler.jobs = jobs;
            } else if (arg[1] == 'L') {
                const char *libpath = &arg[2];
                if (*libpath == '\0') {
                    libpath = shift(&argc, &argv, "Library path");
                }

                link_flags_add_libpath(&link_flags, sv_from_cstr(libpath));
            } else if (arg[1] == 'l') {
                const char *libname = &arg[2];
                if (*libname == '\0') {
                    libname = shift(&argc, &argv, "Library name");
                }

                link_flags_add_libname(&link_flags, sv_from_cstr(libname));
            } else {
                error_standalone(EK_ERROR, "Invalid flag '%s'\n", arg);
                usage(stderr);
                exit(1);
            }
        } else {
            if (input_path) {
                if (compiler.run) {
                    error_standalone(
                        EK_ERROR,
                        "Multiple input paths provided. When using '-r', pass program arguments after '--'\n");
                } else {
                    error_standalone(EK_ERROR, "Multiple input paths provided\n");
                }

                usage(stderr);
                exit(1);
            }

            input_path = arg;
        }
    }

    if (!input_path) {
        error_standalone(EK_ERROR, "Input path not provided\n");
        usage(stderr);
        exit(1);
    }
    input_path = get_absolute_path(cwd, sv_from_cstr(input_path), &default_arena);

    if (compiler.run) {
        output_path = get_temp_file_path();
        if (!output_path) {
            error_standalone(EK_ERROR, "Could not get temporary file path");
            exit(1);
        }
        temporary_files_push(output_path);
    }

    if (!output_path) {
        if (directory_exists(input_path)) {
            output_path = get_path_last(input_path);
            if (!output_path) {
                error_standalone(EK_ERROR, "ERROR: Could not infer output path. Provide it manually via '-o'");
                exit(1);
            }
        } else {
            output_path =
                arena_sv_to_cstr(&temp_arena, sv_strip_suffix(sv_from_cstr(input_path), sv_from_cstr(".glos")));
        }
    }

#ifdef PLATFORM_X86_64_WINDOWS
    if (!sv_has_suffix(sv_from_cstr(output_path), sv_from_cstr(".exe"))) {
        output_path = arena_sprintf(&temp_arena, "%s.exe", output_path);
    }
#endif // PLATFORM_X86_64_WINDOWS

    if (directory_exists(output_path)) {
        error_standalone(EK_ERROR, "The output path '%s' is a directory", output_path);
        exit(1);
    }

    // Do not overwrite the compiler itself
    {
        const char *output_path_full = get_absolute_path(cwd, sv_from_cstr(output_path), &temp_arena);
        if (sv_match(self, output_path_full)) {
            error_standalone(EK_ERROR, "The output path '%s' is the compiler itself", output_path);
            exit(1);
        }
        arena_reset(&temp_arena, output_path_full);
    }

    Modules       modules = {0};
    Embed_Interns embed_interns = {0};

    Parser parser = {
        .cwd = cwd,
        .std = sv_from_cstr(get_std_path(&default_arena, self)),
        .self = self,
        .modules = &modules,
        .embed_interns = &embed_interns,
    };

    compiler.parser = &parser;
    compiler.modules = &modules;

    compiler.cmd = &cmd;
    compiler.link_flags = &link_flags;

    compiler.main_module = module_get(&parser, input_path);
    compiler.main_module->name = sv_from_cstr("main");

    compiler.main_module->is_file = !directory_exists(input_path);
    if (compiler.main_module->is_file) {
        parser.root = sv_from_cstr(get_parent_dir_path(input_path, &default_arena));
        input_path = get_relative_path(parser.cwd, sv_from_cstr(input_path), &default_arena);
    } else {
        parser.root = sv_from_cstr(input_path);
        input_path = get_relative_path(parser.cwd, parser.root, &default_arena);
    }

    perf_begin();

    // Import the builtin module
    compiler.builtin_module = import_std_module(&compiler, SV_Lit("builtin"));

    // Import the fmt module
    compiler.fmt_module = import_std_module(&compiler, SV_Lit("fmt"));

    // Import the hash module
    compiler.hash_module = import_std_module(&compiler, SV_Lit("hash"));

    // Import the C module
    compiler.C_module = import_std_module(&compiler, SV_Lit("C"));

    // Main module
    parser.module_current = compiler.main_module;
    if (compiler.main_module->is_file) {
        if (parse_file(&parser, input_path) != PARSE_OK) {
            error_standalone(EK_ERROR, "Could not read file '%s'", input_path);
            exit(1);
        }
    } else {
        switch (parse_directory(&parser, input_path)) {
        case PARSE_OK:
            // Pass
            break;

        case PARSE_FAILURE:
            error_standalone(EK_ERROR, "Could not read directory '%s'", input_path);
            exit(1);
            break;

        case PARSE_EMPTY_DIRECTORY:
            error_standalone(EK_ERROR, "Directory '%s' does not contain any glos files", input_path);
            exit(1);
            break;

        default:
            unreachable();
        }
    }

    perf_end("Parsing");

    perf_begin();
    check_nodes(&compiler);
    perf_end("Analysis");

    ll_foreach(it, &modules) {
        SV path = {0};
        if (it == compiler.main_module) {
            path = parser.root;
        } else {
            path = sv_from_cstr(it->absolute_path);
        }
        link_flags_add_libpath(&link_flags, path);
    }

    compiler_build(&compiler, output_path);

#ifdef PROFILING
    fprintf(stderr, "Compiled %zu line(s) of code\n", total_lines_processed);
#endif // PROFILING

    if (compiler.run) {
        if (run_in_parent) {
            set_cwd(sv_from_cstr(get_parent_dir_path(input_path, &default_arena)));
        }

        cmd.count = 0;
        cmd_push(&cmd, output_path);
        cmd_push_many(&cmd, argv, argc);

        const Proc child_proc = cmd_run_async(&cmd, (Cmd_Stdio) {0});
        if (child_proc.id == PROC_INVALID) {
            error_standalone(EK_ERROR, "Could not start process '%s'", output_path);
            exit(1);
        }

        result = cmd_wait(child_proc);
        if (run_in_parent) {
            set_cwd(cwd);
        }
    }

    warnings_flush();
    modules_free(&modules);
    parser_free(&parser);
    arena_free(&default_arena);
    ht_free(&embed_interns);
    cmd_free(&cmd);
    da_free(&link_flags);
    return result;
}
