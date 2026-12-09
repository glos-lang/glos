#include "../error.h"
#include "checker.h"
#include <assert.h>

bool check_that_type_is_known_noexit(const Node *n) {
    if (type_is_unknown(n->type)) {
        error_node(EK_ERROR, n, "Cannot infer type of this expression");
        return false;
    }

    return true;
}

void check_that_type_is_known(Compiler *c, const Node *n) {
    if (!check_that_type_is_known_noexit(n)) {
        exit(c, 1);
    }
}

static bool type_assert_noexit_impl(Compiler *c, Node *n, Type expected, bool without_distinct) {
    if ((without_distinct ? type_eq_without_distinct : type_eq)(n->type, expected)) {
        return true;
    }

    if (try_auto_cast(c, n, expected, -1)) {
        return true;
    }

    if (!check_that_type_is_known_noexit(n)) {
        return false;
    }

    error_node(EK_ERROR, n, "Expected %s, got %s", type_to_cstr(expected), type_to_cstr(n->type));
    maybe_show_note_about_underlying_types_being_equal_and_suggest_an_explicit_cast(n, expected);
    return false;
}

bool type_assert_noexit(Compiler *c, Node *n, Type expected) {
    return type_assert_noexit_impl(c, n, expected, false);
}

Type type_assert(Compiler *c, Node *n, Type expected) {
    if (type_assert_noexit(c, n, expected)) {
        return expected;
    }
    exit(c, 1);
}

Type type_assert_without_distinct(Compiler *c, Node *n, Type expected) {
    if (type_assert_noexit_impl(c, n, expected, true)) {
        return expected;
    }
    exit(c, 1);
}

bool type_assert_grouped_noexit(Compiler *c, Node *n, i64 group_index, Type expected, Node *requirement) {
    Type actual = n->type;

    const bool is_group = group_index != -1 && type_kind_eq(actual, TYPE_GROUP);
    if (is_group) {
        actual = n->type.spec.group.data[group_index];
    }

    if (type_eq(actual, expected)) {
        return true;
    }

    if (!is_group) {
        if (try_auto_cast(c, n, expected, -1)) {
            return true;
        }

        if (!check_that_type_is_known_noexit(n)) {
            return false;
        }

        error_node(EK_ERROR, n, "Expected %s, got %s", type_to_cstr(expected), type_to_cstr(actual));
        maybe_show_note_about_underlying_types_being_equal_and_suggest_an_explicit_cast(n, expected);
    } else {
        if (!check_that_type_is_known_noexit(n)) {
            return false;
        }

        if (try_auto_cast(c, n, expected, group_index)) {
            return true;
        }

        const char *postfix = order_postfix(group_index + 1);
        error_node(
            EK_ERROR,
            n,
            "Expected %zd%s value of this to be %s, got %s. The type of this entire expression is %s",
            group_index + 1,
            postfix,
            type_to_cstr(expected),
            type_to_cstr(actual),
            type_to_cstr(n->type));

        if (requirement) {
            error_node(EK_NOTE, requirement, "Required here");
        }
    }

    return false;
}

Type type_assert_grouped(Compiler *c, Node *n, i64 group_index, Type expected, Node *requirement) {
    if (type_assert_grouped_noexit(c, n, group_index, expected, requirement)) {
        return expected;
    }
    exit(c, 1);
}

Type type_assert_node(Compiler *c, Node *a, Node *b) {
    if (type_eq(a->type, b->type)) {
        return a->type;
    }

    // try_auto_cast() performs a type finalization, so avoid that.
    if (type_kind_eq(b->type, TYPE_INT) && type_kind_eq(a->type, TYPE_FLOAT)) {
        if (try_auto_cast(c, b, a->type, -1)) {
            return a->type;
        }
    }

    if (type_kind_eq(a->type, TYPE_INT) && type_kind_eq(b->type, TYPE_FLOAT)) {
        if (try_auto_cast(c, a, b->type, -1)) {
            return b->type;
        }
    }

    if (try_auto_cast(c, b, a->type, -1)) {
        return a->type;
    }

    if (try_auto_cast(c, a, b->type, -1)) {
        return b->type;
    }

    check_that_type_is_known(c, a);
    check_that_type_is_known(c, b);
    error_node(EK_ERROR, a, "Expected %s, got %s", type_to_cstr(b->type), type_to_cstr(a->type));
    maybe_show_note_about_underlying_types_being_equal_and_suggest_an_explicit_cast(a, b->type);
    exit(c, 1);
}

Type type_assert_numeric(Compiler *c, const Node *n, bool pointers_allowed, bool floats_allowed) {
    return type_assert_numeric_grouped(c, n, -1, pointers_allowed, floats_allowed);
}

Type type_assert_numeric_grouped(
    Compiler *c, const Node *n, i64 group_index, bool pointers_allowed, bool floats_allowed) //
{
    Type actual = n->type;

    const bool is_group = group_index != -1 && type_kind_eq(actual, TYPE_GROUP);
    if (is_group) {
        actual = n->type.spec.group.data[group_index];
    }

    if (type_is_pointer(actual)) {
        if (pointers_allowed) {
            return actual;
        }

        goto fail;
    }

    if (type_is_float(actual)) {
        if (floats_allowed) {
            return actual;
        }

        goto fail;
    }

    if (type_is_numeric(actual)) {
        return actual;
    }

fail:;
    const char *label = NULL;
    if (floats_allowed) {
        label = pointers_allowed ? "a number or pointer" : "a number";
    } else {
        label = pointers_allowed ? "an integer or pointer" : "an integer";
    }

    if (is_group) {
        const char *postfix = order_postfix(group_index + 1);
        error_node(
            EK_ERROR,
            n,
            "Expected %zd%s value of this to be %s, got %s. The type of this entire expression is %s",
            group_index + 1,
            postfix,
            label,
            type_to_cstr(actual),
            type_to_cstr(n->type));
    } else {
        check_that_type_is_known(c, n);
        error_node(EK_ERROR, n, "Expected %s value, got %s", label, type_to_cstr(actual));
    }

    exit(c, 1);
}

Type type_assert_scalar(Compiler *c, const Node *n) {
    if (type_is_scalar(n->type)) {
        return n->type;
    }

    check_that_type_is_known(c, n);
    error_node(EK_ERROR, n, "Expected scalar value, got %s", type_to_cstr(n->type));
    exit(c, 1);
}

bool type_assert_type_noexit(Compiler *c, const Node *n) {
    if (!check_that_type_is_known_noexit(n)) {
        return false;
    }

    if (n->type.is_meta) {
        return true;
    }

    if (type_eq(n->type, c->type_info_pointer_type) && n->kind == NODE_IF) {
        Node_If *iff = (Node_If *) n;
        if (!iff->is_compile_time && iff->consequence->emit_type_info && iff->antecedence->emit_type_info) {
            error_node(EK_ERROR, n, "This expression is not constant at compile time");
            afprintf(stderr, ANSI_COLOR_YELLOW | ANSI_BOLD, "    Use '#if' here.\n\n");
            return false;
        }
    }

    error_node(EK_ERROR, n, "Expected a type, got %s", type_to_cstr(n->type));
    return false;
}

Type type_assert_type(Compiler *c, const Node *n) {
    if (type_assert_type_noexit(c, n)) {
        return n->type;
    }
    exit(c, 1);
}

void type_assert_type_or_Type(Compiler *c, const Node *n) {
    check_that_type_is_known(c, n);
    if (n->type.is_meta || type_eq(n->type, c->type_info_pointer_type)) {
        return;
    }

    error_node(EK_ERROR, n, "Expected a type, got %s", type_to_cstr(n->type));
    exit(c, 1);
}

static_assert(COUNT_TYPES == 32, "");
static void register_formatter_for_monomorphized_type_in_rtti(Compiler *c, Node *n, const Type *type) {
    assert(!type->is_meta);
    if (!c->type_info_cache.hasheq) {
        c->type_info_cache.hasheq = ht_hasheq_type;
    }

    if (ht_get(&c->type_info_cache, *type)) {
        return;
    }

    // This will be called by the RTTI generator eventually anyway, so it is not wasteful.
    ht_set(&c->type_info_cache, *type, (Type_Info) {0});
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

    case TYPE_F32:
    case TYPE_F64:

    case TYPE_INT:
    case TYPE_FLOAT:

    case TYPE_RAWPTR:
    case TYPE_FN:

    case TYPE_ENUM:
    case TYPE_TRAIT:

    case TYPE_ERROR:
    case TYPE_STRING:
        // For these types, we have to do the mbappe special.
        return;

    case TYPE_UNION: {
        const Type_Union *spec = type->spec.unionn;
        for (size_t i = 0; i < spec->variants_count; i++) {
            register_formatter_for_monomorphized_type_in_rtti(c, n, &spec->variants[i].type);
        }
    } break;

    case TYPE_STRUCT: {
        const Type_Struct *spec = type->spec.structt;
        if (spec->definition->monomorphs.count) {
            Node_Fn *format = monomorphize_hook_for_monomorphized_structure(c, spec->definition, SV_Lit("format"));
            if (format) {
                // We are querying this from the hash map again, because the above function call might have modified it.
                ht_get(&c->type_info_cache, *type)->format = format;
            }
        }

        for (size_t i = 0; i < spec->fields_count; i++) {
            register_formatter_for_monomorphized_type_in_rtti(c, n, &spec->fields[i].type);
        }
    } break;

    case TYPE_ARRAY:
        register_formatter_for_monomorphized_type_in_rtti(c, n, type->spec.array.element);
        break;

    case TYPE_DYNAMIC_ARRAY:
        register_formatter_for_monomorphized_type_in_rtti(c, n, type->spec.dynamic_array.element);
        break;

    case TYPE_MAP:
        register_formatter_for_monomorphized_type_in_rtti(c, n, type->spec.map.key);
        register_formatter_for_monomorphized_type_in_rtti(c, n, type->spec.map.value);
        break;

    case TYPE_SLICE:
        register_formatter_for_monomorphized_type_in_rtti(c, n, type->spec.slice.element);
        break;

    default:
        unreachable();
        break;
    }
}

Type_Trait_Impl *check_type_satisfies_trait(Compiler *c, Type receiver, Type_Trait *trait, Node *n, i64 group_index) {
    Type_Trait_Impl *result = NULL;
    if (receiver.is_meta) {
        error_node(EK_ERROR, n, "A type cannot implement traits");
        exit(c, 1);
    }

    if (trait->methods_count) {
        check_that_methods_can_be_accessed(c, n);
        if (type_kind_eq(receiver, TYPE_TRAIT) && receiver.spec.trait == trait) {
            // Traits are virtual types, and thus cannot have methods. Therefore this can only be a reference error.
            assert(receiver.ref);
            error_node(
                EK_ERROR,
                n,
                "Expected %s, got %s. Perhaps try dereferencing?",
                type_to_cstr((Type) {.kind = TYPE_TRAIT, .spec.trait = trait}),
                type_to_cstr(receiver));
            exit(c, 1);
        }
    }

    ll_foreach(it, &trait->impls) {
        if (!trait->methods_count) {
            return_defer(it);
        }

        if (type_eq(it->type, receiver)) {
            return_defer(it);
        }
    }

    const Type expected = {.kind = TYPE_TRAIT, .spec.trait = trait};

    Type_Trait_Impl impl = {0};
    impl.type = receiver;

    if (trait->methods_count) {
        impl.methods = arena_alloc(&default_arena, trait->methods_count * sizeof(*impl.methods));
        impl.methods_count = trait->methods_count;

        typedef enum {
            OK,
            UNDEFINED,
            WRONG_RECEIVER,
            WRONG_SIGNATURE,
        } Error_Kind;

        typedef struct {
            Error_Kind kind;
            Node_Fn   *fn;
        } Error;

        Error *errors = arena_alloc(&temp_arena, trait->methods_count * sizeof(*errors));
        {
            for (size_t i = 0; i < trait->methods_count; i++) {
                const Type_Trait_Method *it = &trait->methods[i];

                Method_Spec spec = {0};
                if (!get_method_spec(c, n, receiver, it->name, &spec, NULL)) {
                    errors[i] = (Error) {.kind = UNDEFINED};
                    goto finally;
                }

                Node_Fn *fn = get_method(c, spec, n->module);
                if (!fn) {
                    errors[i] = (Error) {.kind = UNDEFINED};
                    goto finally;
                }

                if (fn->polymorphs.count) {
                    Call_Checker cc = {0};
                    cc.expr = n;
                    cc.fn_source = n;
                    cc.fn = (Node *) fn;
                    cc.end = n->token;

                    cc.is_method = true;
                    cc.receiver = n;
                    cc.is_polymorph = true;

                    check_call_arguments(c, &cc, false);
                    assert(cc.fn->kind == NODE_FN);

                    fn = (Node_Fn *) cc.fn;
                }

                assert(it->type.kind == TYPE_FN);
                const Type_Fn *expected_spec = it->type.spec.fn;

                assert(fn->node.type.kind == TYPE_FN);
                const Type_Fn *actual_spec = fn->node.type.spec.fn;

                if (actual_spec->is_noreturn != expected_spec->is_noreturn) {
                    errors[i] = (Error) {.kind = WRONG_SIGNATURE, .fn = fn};
                    goto finally;
                }

                if (!type_eq(actual_spec->args[0].type, receiver)) {
                    errors[i] = (Error) {.kind = WRONG_RECEIVER, .fn = fn};
                    goto finally;
                }

                if (expected_spec->args_count != actual_spec->args_count) {
                    errors[i] = (Error) {.kind = WRONG_SIGNATURE, .fn = fn};
                    goto finally;
                }

                for (size_t j = 0; j < actual_spec->args_count; j++) {
                    if (j == 0) {
                        continue;
                    }

                    if (!type_eq(actual_spec->args[j].type, expected_spec->args[j].type)) {
                        errors[i] = (Error) {.kind = WRONG_SIGNATURE, .fn = fn};
                        goto finally;
                    }
                }

                if (!type_eq(*actual_spec->return_type, *expected_spec->return_type)) {
                    errors[i] = (Error) {.kind = WRONG_SIGNATURE, .fn = fn};
                    goto finally;
                }

            finally:;
                if (errors[i].kind == UNDEFINED && it->fallback) {
                    fn = it->fallback;
                    errors[i].kind = OK;
                }

                if (errors[i].kind == OK) {
                    impl.methods[i].fn = fn;
                }
            }

            bool ok = true;
            bool impl_for_other_type = false;
            if (trait->methods_count && errors[0].kind == WRONG_RECEIVER) {
                impl_for_other_type = true;
                const Type receiver = errors[0].fn->node.type.spec.fn->args[0].type;
                for (size_t i = 1; i < trait->methods_count; i++) {
                    if (errors[i].kind != WRONG_RECEIVER ||
                        !type_eq(errors[i].fn->node.type.spec.fn->args[0].type, receiver)) //
                    {
                        impl_for_other_type = false;
                        break;
                    }
                }
            }

            for (size_t i = 0; i < trait->methods_count; i++) {
                const Error it = errors[i];
                if (it.kind == OK) {
                    continue;
                }

                if (ok) {
                    ok = false;
                    if (group_index == -1) {
                        error_node(
                            EK_ERROR,
                            n,
                            "Type %s does not implement %s",
                            type_to_cstr(receiver),
                            type_to_cstr(expected));
                    } else {
                        const char *postfix = order_postfix(group_index + 1);
                        error_node(
                            EK_ERROR,
                            n,
                            "The %zd%s value of this expression has type %s, which does not implement %s. The type of this entire expression is %s",
                            group_index + 1,
                            postfix,
                            type_to_cstr(receiver),
                            type_to_cstr(expected),
                            type_to_cstr(n->type));
                    }
                }

                if (impl_for_other_type) {
                    const Type impl = it.fn->node.type.spec.fn->args[0].type;
                    ansi_set(stderr, ANSI_COLOR_YELLOW | ANSI_BOLD);
                    fprintf(
                        stderr,
                        "    The trait is implemented for %s, not %s.",
                        type_to_cstr(impl),
                        type_to_cstr(receiver));

                    if (type_eq(type_without_ref(impl), type_without_ref(receiver))) {
                        fprintf(stderr, " Perhaps try %s?", impl.ref > receiver.ref ? "referencing" : "dereferencing");
                    }

                    fprintf(stderr, "\n\n");
                    ansi_reset(stderr);
                    exit(c, 1);
                }

                switch (it.kind) {
                case UNDEFINED:
                    error_parts(
                        EK_NOTE,
                        trait->methods[i].name,
                        trait->methods[i].pos,
                        "The method '" SV_Fmt "' is not defined for type %s",
                        SV_Arg(trait->methods[i].name),
                        type_to_cstr(receiver));
                    break;

                case WRONG_RECEIVER:
                    it.fn->body = NULL;
                    error_node(
                        EK_NOTE,
                        it.fn->args.head,
                        "The method '" SV_Fmt "' has receiver %s, not %s",
                        SV_Arg(it.fn->defined_as->node.token.sv),
                        type_to_cstr(it.fn->node.type.spec.fn->args[0].type),
                        type_to_cstr(receiver));
                    break;

                case WRONG_SIGNATURE: {
                    Type expected = trait->methods[i].type;
                    assert(expected.kind == TYPE_FN);

                    Type_Fn *spec = expected.spec.fn;
                    assert(spec->args_count);

                    const Type arg0_save = spec->args[0].type;
                    spec->args[0].type = receiver;

                    it.fn->body = NULL;
                    error_node(
                        EK_NOTE,
                        (Node *) it.fn,
                        "The method '" SV_Fmt "' has wrong signature",
                        SV_Arg(it.fn->defined_as->node.token.sv));

                    afprintf(
                        stderr,
                        ANSI_COLOR_YELLOW | ANSI_BOLD,
                        "    Expected: %s\n"
                        "    Actual:   %s\n\n",
                        type_to_cstr_raw(trait->methods[i].type),
                        type_to_cstr_raw(it.fn->node.type));

                    spec->args[0].type = arg0_save;
                } break;

                case OK:
                    break;
                }
            }

            if (!ok) {
                error_node(EK_NOTE, (Node *) trait->definition, "Trait defined here");
                exit(c, 1);
            }
        }
        arena_reset(&temp_arena, errors);
    }

    impl.trait = trait;
    impl.next = trait->impls.head;
    trait->impls.head = arena_clone(&default_arena, &impl, sizeof(impl));
    return_defer(trait->impls.head);

defer:
    register_formatter_for_monomorphized_type_in_rtti(c, n, &receiver);
    return result;
}
