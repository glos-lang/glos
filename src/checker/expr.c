#include "../error.h"
#include "checker.h"
#include <assert.h>

static void check_whether_member_access_is_valid(Compiler *c, Node_Member *m) {
    if (m->rhs) {
        assert(m->lhs); // A bare '.(Type)' will error out at parse time
        if (!m->lhs->type.ref && m->lhs->type.kind == TYPE_TRAIT) {
            // OK
        } else if (!type_is_union(m->lhs->type, false) && !type_eq(m->lhs->type, (Type) {.kind = TYPE_ERROR})) {
            error_node(EK_ERROR, (Node *) m, "Cannot access variant of %s", type_to_cstr(m->lhs->type));
            exit(c, 1);
        }
    } else {
        if (sv_match(m->node.token.sv, "_")) {
            error_token(EK_ERROR, m->node.token, "Field '_' cannot be accessed");
            exit(c, 1);
        }
    }
}

static_assert(COUNT_TOKENS == 97, "");
static Operator check_assignment_lhs_for_arithmetics(Compiler *c, Node_Binary *binary, Node *n) {
    const Token_Kind op = binary->node.token.kind;
    if (op != TOKEN_SET && n->kind == NODE_INDEX) {
        ((Node_Index *) n)->is_assign = false;
    }

    switch (op) {
    case TOKEN_ADD_SET:
    case TOKEN_SUB_SET:
        if (!type_is_numeric(n->type) && !type_is_pointer(n->type)) {
            return get_operator_overload(
                c, token_kind_to_operator_method_name(op), n, (Node *) binary, binary->node.module);
        }
        break;

    case TOKEN_MUL_SET:
    case TOKEN_DIV_SET:
    case TOKEN_MOD_SET:
        if (type_is_pointer(n->type)) {
            error_node(EK_ERROR, (Node *) binary, "This operation is not valid for pointers");
            error_node(EK_NOTE, n, "The operands are of type %s", type_to_cstr(n->type));
            exit(c, 1);
        }

        if (!type_is_numeric(n->type)) {
            return get_operator_overload(
                c, token_kind_to_operator_method_name(op), n, (Node *) binary, binary->node.module);
        }
        break;

    case TOKEN_SHL_SET:
    case TOKEN_SHR_SET:
    case TOKEN_BOR_SET:
    case TOKEN_BAND_SET:
    case TOKEN_BXOR_SET:
        if (type_is_pointer(n->type)) {
            error_node(EK_ERROR, (Node *) binary, "This operation is not valid for pointers");
            error_node(EK_NOTE, n, "The operands are of type %s", type_to_cstr(n->type));
            exit(c, 1);
        }

        if (!type_is_numeric(n->type)) {
            return get_operator_overload(
                c, token_kind_to_operator_method_name(op), n, (Node *) binary, binary->node.module);
        }
        break;

    default:
        // Pass
        break;
    }

    return (Operator) {0};
}

static void check_assignment(Compiler *c, Node_Binary *binary) {
    check_expr(c, binary->lhs, REF_ASSIGN);
    check_expr(c, binary->rhs, REF_NONE);

    const bool is_lhs_group = type_kind_eq(binary->lhs->type, TYPE_GROUP);
    const bool is_rhs_group = type_kind_eq(binary->rhs->type, TYPE_GROUP);

    const size_t lhs_count = is_lhs_group ? binary->lhs->type.spec.group.count : 1;
    const size_t rhs_count = is_rhs_group ? binary->rhs->type.spec.group.count : 1;
    if (lhs_count != rhs_count) {
        error_number_of_values_mismatch((Node *) binary, lhs_count, rhs_count, NULL, NULL);
    }

    if (is_lhs_group) {
        if (binary->node.token.kind != TOKEN_SET) {
            binary->overloads = arena_alloc(&default_arena, lhs_count * sizeof(*binary->overloads));
        }

        assert(is_rhs_group);
        for (size_t i = 0; i < lhs_count; i++) {
            Node *lhs = get_node_from_group(binary->lhs, i, NULL);
            i64   rhs_group_index = -1;
            Node *rhs = get_node_from_group(binary->rhs, i, &rhs_group_index);

            if (lhs->kind == NODE_ATOM && lhs->token.kind == TOKEN_IDENT && sv_match(lhs->token.sv, "_")) {
                if (binary->node.token.kind != TOKEN_SET) {
                    error_token(EK_ERROR, lhs->token, "Identifier '_' cannot be used as a value");
                    exit(c, 1);
                }
            } else {
                type_assert_grouped(c, rhs, rhs_group_index, lhs->type, lhs);
                if (binary->overloads) {
                    binary->overloads[i] = check_assignment_lhs_for_arithmetics(c, binary, lhs);
                }
            }
        }
    } else {
        if (binary->lhs->kind == NODE_ATOM && binary->lhs->token.kind == TOKEN_IDENT &&
            sv_match(binary->lhs->token.sv, "_")) //
        {
            if (binary->node.token.kind != TOKEN_SET) {
                error_token(EK_ERROR, binary->lhs->token, "Identifier '_' cannot be used as a value");
                exit(c, 1);
            }
        } else {
            type_assert(c, binary->rhs, binary->lhs->type);
            binary->overload = check_assignment_lhs_for_arithmetics(c, binary, binary->lhs);
        }
    }

    binary->node.type = (Type) {.kind = TYPE_VOID};
}

void check_expr_atom(Compiler *c, Node_Atom *atom, Ref_Kind ref, bool *is_ref_valid) {
    Node *n = (Node *) atom;
    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_INT:
        n->type = (Type) {.kind = TYPE_INT};
        break;

    case TOKEN_BOOL:
        n->type = (Type) {.kind = TYPE_BOOL};
        break;

    case TOKEN_CHAR:
        n->type = (Type) {.kind = TYPE_RUNE};
        break;

    case TOKEN_NULL:
        n->type = (Type) {.kind = TYPE_RAWPTR};
        break;

    case TOKEN_FLOAT:
        n->type = (Type) {.kind = TYPE_FLOAT};
        break;

    case TOKEN_IDENT:
        check_ident(c, n, ref);
        *is_ref_valid = true; // check_ident() has already checked whether the reference is valid
        break;

    case TOKEN_STRING:
        n->type = (Type) {.kind = TYPE_STRING};
        break;

    case TOKEN_ISTRING:
        n->type = (Type) {.kind = TYPE_STRING};
        break;

    case TOKEN_DIRECTIVE_LOCATION:
        n->type = c->source_code_location_type;
        break;

    case TOKEN_DIRECTIVE_CALLER_LOCATION:
        error_node(
            EK_ERROR,
            n,
            "Cannot use %s here. It can only be used as the default value for a function argument",
            token_kind_to_cstr(n->token.kind));
        exit(c, 1);
        break;

    case TOKEN_DIRECTIVE_MAIN:
        n->type = c->main_fn_type;
        break;

    case TOKEN_DIRECTIVE_PLATFORM:
        get_platform(c, &n->type);
        break;

    default:
        unreachable();
    }
}

void check_expr_group(Compiler *c, Node_Group *group, Ref_Kind ref, bool *is_ref_valid) {
    Node      *n = (Node *) group;
    Type_Group spec = {0};
    ll_foreach(it, &group->nodes) {
        check_expr(c, it, ref);
        if (type_kind_eq(it->type, TYPE_GROUP)) {
            spec.count += it->type.spec.group.count;
        } else {
            spec.count++;
        }
    }

    spec.data = arena_alloc(&default_arena, spec.count * sizeof(*spec.data));

    size_t iota = 0;
    ll_foreach(it, &group->nodes) {
        if (type_kind_eq(it->type, TYPE_GROUP)) {
            for (size_t i = 0; i < it->type.spec.group.count; i++) {
                spec.data[iota++] = it->type.spec.group.data[i];
            }
        } else {
            spec.data[iota++] = it->type;
        }
    }

    n->type = (Type) {.kind = TYPE_GROUP, .spec.group = spec};
    *is_ref_valid = true;
}

void check_expr_throw(Compiler *c, Node_Throw *throw) {
    Node *n = (Node *) throw;
    check_expr(c, throw->value, REF_NONE);

    {
        Type T = throw->value->type;
        if (type_kind_eq(T, TYPE_GROUP)) {
            T = T.spec.group.data[T.spec.group.count - 1];
        }

        if (!type_eq(T, (Type) {.kind = TYPE_ERROR}) && !type_is_error_enum(T)) {
            error_token(
                EK_ERROR,
                n->token,
                "Cannot use the %s operator on an expression whose last type is not 'error' or 'enum error'",
                token_kind_to_cstr(n->token.kind));
            error_node(EK_NOTE, throw->value, "The type of this expression is %s", type_to_cstr(throw->value->type));
            exit(c, 1);
        }
    }

    throw->fn = c->context.fn->fn;
    if (n->token.kind == TOKEN_QUESTION) {
        bool ok = false;

        const Type_Fn *fn_type = throw->fn->node.type.spec.fn;
        if (fn_type->returns_count) {
            const Type T = fn_type->returns[fn_type->returns_count - 1];
            ok = type_eq(T, (Type) {.kind = TYPE_ERROR}) || type_is_error_enum(T);
        }

        if (!ok) {
            error_token(
                EK_ERROR,
                n->token,
                "Cannot use the %s operator in a function whose last return type is not 'error' or 'enum error'",
                token_kind_to_cstr(n->token.kind));

            afprintf(
                stderr,
                ANSI_COLOR_YELLOW | ANSI_BOLD,
                "    The return type of the current function is %s\n\n",
                type_to_cstr(throw->fn->node.type));
            exit(c, 1);
        }
    }

    n->type = throw->value->type;
    if (type_kind_eq(n->type, TYPE_GROUP)) {
        n->type.spec.group.count--;
        if (n->type.spec.group.count == 1) {
            n->type = *n->type.spec.group.data;
        }
    } else {
        memset(&n->type, 0, sizeof(n->type));
        if (!n->is_stmt) {
            error_node(EK_ERROR, n, "This cannot be used as a value as it does not result in anything");
            exit(c, 1);
        }
    }
}

typedef enum {
    MOH_HASH,
    MOH_COMPARE
} Map_Operator_Hook;

static void error_type_is_not_hashable(Compiler *c, Node *n, const Type *type, Map_Operator_Hook moh) {
    const char *label = "";
    switch (moh) {
    case MOH_HASH:
        label = "hash";
        break;

    case MOH_COMPARE:
        label = "equal";
        break;
    }

    error_node(EK_ERROR, n, "Cannot use the 'map.%s' operator on %s", label, type_to_cstr(n->type));
    if (&n->type != type) {
        afprintf(
            stderr,
            ANSI_COLOR_YELLOW | ANSI_BOLD,
            "    This contains %s, which is not hashable.\n\n",
            type_to_cstr(*type));
    }

    if (!type->is_meta && !type_kind_eq(*type, TYPE_TRAIT)) {
        afprintf(stderr, ANSI_COLOR_YELLOW | ANSI_BOLD, "    You can provide a custom implementation if you want:\n\n");
        switch (moh) {
        case MOH_HASH:
            ansi_set(stderr, ANSI_COLOR_MAGENTA | ANSI_BOLD);
            fprintf(
                stderr,
                "        @hash :: (this: %s, h: %s) {}\n\n",
                type_to_cstr_raw(*type),
                type_to_cstr_raw(type_with_ref(c->hasher_type, 1)));
            ansi_reset(stderr);
            break;

        case MOH_COMPARE:
            pretty_print_oms(OPERATOR_CMP, OMS_CMP, type, true);
            break;
        }
    }
    exit(c, 1);
}

static_assert(COUNT_TYPES == 32, "");
static void check_that_type_is_hashable(Compiler *c, Node *n, const Type *type, Map_Operator_Hook moh) {
    if (type->is_meta) {
        error_type_is_not_hashable(c, n, type, moh);
    }

    if (type->ref) {
        return;
    }

    if (!c->map_operators.hasheq) {
        c->map_operators.hasheq = ht_hasheq_type;
    }

    if (ht_get(&c->map_operators, *type)) {
        return;
    }

    ht_set(&c->map_operators, *type, {0});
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
    case TYPE_STRING:
    case TYPE_ERROR:
        // Pass
        break;

    case TYPE_MAP:
    case TYPE_TRAIT:
    case TYPE_UNION:
        error_type_is_not_hashable(c, n, type, moh);
        break;

    case TYPE_STRUCT: {
        const Type_Struct *spec = type->spec.structt;
        if (spec->definition->monomorphs.count) {
            switch (moh) {
            case MOH_HASH: {
                Node_Fn *hash = monomorphize_hook_for_monomorphized_structure(c, spec->definition, SV_Lit("hash"));
                if (hash) {
                    ht_get(&c->map_operators, *type)->hash = hash;
                }
            } break;

            case MOH_COMPARE: {
                Node_Fn *compare = monomorphize_hook_for_monomorphized_structure(c, spec->definition, SV_Lit("<=>"));
                if (compare) {
                    ht_get(&c->map_operators, *type)->compare = compare;
                }
            } break;
            }
        }

        for (size_t i = 0; i < spec->fields_count; i++) {
            check_that_type_is_hashable(c, n, &spec->fields[i].type, moh);
        }
    } break;

    case TYPE_ARRAY:
        check_that_type_is_hashable(c, n, type->spec.array.element, moh);
        break;

    case TYPE_DYNAMIC_ARRAY:
        check_that_type_is_hashable(c, n, type->spec.dynamic_array.element, moh);
        break;

    case TYPE_SLICE:
        check_that_type_is_hashable(c, n, type->spec.slice.element, moh);
        break;

    default:
        break;
    }
}

void check_expr_unary(Compiler *c, Node_Unary *unary, bool *is_ref_valid) {
    Node *n = (Node *) unary;
    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_SUB:
        check_expr(c, unary->value, REF_NONE);
        if (!type_is_numeric(unary->value->type) && !type_is_pointer(unary->value->type)) {
            unary->overload =
                get_operator_overload(c, token_kind_to_operator_method_name(n->token.kind), unary->value, n, n->module);
        }
        n->type = unary->value->type;
        break;

    case TOKEN_MUL: {
        check_expr(c, unary->value, REF_NONE);
        check_that_type_is_known(c, unary->value);

        if (!unary->value->type.ref || unary->value->type.is_meta) {
            if (type_kind_eq(unary->value->type, TYPE_RAWPTR)) {
                error_node(EK_ERROR, unary->value, "Cannot dereference raw pointer");
                exit(c, 1);
            }

            error_node(
                EK_ERROR, unary->value, "Can only dereference typed pointer, got %s", type_to_cstr(unary->value->type));
            exit(c, 1);
        }

        n->type = unary->value->type;
        type_change_ref(&n->type, -1);
        *is_ref_valid = true;
        n->is_memory = true;
    } break;

    case TOKEN_BAND: {
        check_expr(c, unary->value, REF_ADDR);
        check_that_type_is_known(c, unary->value);
        n->type = unary->value->type;
        type_change_ref(&n->type, +1);
    } break;

    case TOKEN_BNOT:
        check_expr(c, unary->value, REF_NONE);
        if (!type_is_numeric(unary->value->type)) {
            unary->overload =
                get_operator_overload(c, token_kind_to_operator_method_name(n->token.kind), unary->value, n, n->module);
        }
        n->type = unary->value->type;
        break;

    case TOKEN_LNOT:
        check_expr(c, unary->value, REF_NONE);
        n->type = type_assert(c, unary->value, (Type) {.kind = TYPE_BOOL});
        break;

    case TOKEN_SIZEOF:
        check_expr(c, unary->value, REF_NONE);
        check_that_type_is_known(c, unary->value);
        n->type = (Type) {.kind = TYPE_INT};
        break;

    case TOKEN_TYPEOF:
        check_expr(c, unary->value, REF_NONE);
        check_that_type_is_known(c, unary->value);
        finalize_untyped_type(c, unary->value);
        n->type = type_with_meta(unary->value->type);
        break;

    case TOKEN_OFFSETOF: {
        check_expr(c, unary->value, REF_NONE);
        check_that_type_is_known(c, unary->value);
        type_assert_type(c, unary->value);
        if (unary->value->type.kind != TYPE_STRUCT || unary->value->type.ref) {
            error_node_begin(EK_ERROR, unary->value);
            fprintf(stderr, "Expected a structure type, got %s", type_to_cstr(type_without_meta(unary->value->type)));
            if (unary->value->type.kind == TYPE_STRUCT) {
                fprintf(stderr, ". Perhaps try dereferencing?");
            }
            error_finalize();
            exit(c, 1);
        }
        const Type_Struct *spec = unary->value->type.spec.structt;

        bool found = false;
        for (size_t i = 0; i < spec->fields_count; i++) {
            if (sv_eq(unary->field.sv, spec->fields[i].name)) {
                found = true;
                n->token.as.integer = compile_offsetof(c, &unary->value->type, i);
                break;
            }
        }

        if (!found) {
            error_undefined_in(c, &unary->field, &unary->value->type, "field");
        }
        n->type = (Type) {.kind = TYPE_INT};
    } break;

    case TOKEN_DIRECTIVE_ATOMIC:
        check_expr(c, unary->value, REF_NONE);
        check_that_type_is_known(c, unary->value);
        type_assert_scalar(c, unary->value->kind == NODE_BINARY ? ((Node_Binary *) unary->value)->lhs : unary->value);
        n->type = unary->value->type;
        break;

    default:
        unreachable();
    }
}

static bool check_expr_binary_equality(Compiler *c, Node_Binary *binary, Node *lhs, Node *rhs) {
    if (type_is_trait(lhs->type)) {
        binary->trait_check = lhs;
        if (!node_is_null(rhs)) {
            type_assert_type(c, rhs);
            rhs->type.is_meta = false;
            check_type_satisfies_trait(c, rhs->type, lhs->type.spec.trait, rhs, -1);
            binary->trait_check_type = arena_clone(&default_arena, &rhs->type, sizeof(rhs->type));
            rhs->type.is_meta = true;
        }
        return true;
    }

    if (type_is_union(lhs->type, false)) {
        binary->union_check = lhs;
        if (!node_is_null(rhs)) {
            type_assert_type(c, rhs);
            binary->union_check_index = get_union_type_index(c, rhs, lhs->type);
        }
        return true;
    }

    if (type_eq(lhs->type, (Type) {.kind = TYPE_ERROR})) {
        binary->error_check = lhs;
        if (!node_is_null(rhs)) {
            const Type type = type_without_meta(type_assert_type(c, rhs));
            if (!type_is_error_enum(type)) {
                error_node(EK_ERROR, rhs, "Type %s is not an error enumeration", type_to_cstr(type));
                exit(c, 1);
            }
            binary->error_check_index = type.spec.enumm.definition->error_enums_list_index;
        }
        return true;
    }

    if (type_is_error_enum(lhs->type) && node_is_null(rhs)) {
        binary->error_check = lhs;
        return true;
    }

    return false;
}

void check_expr_binary(Compiler *c, Node_Binary *binary, bool check_children) {
    Node *n = (Node *) binary;
    static_assert(COUNT_TOKENS == 97, "");
    switch (n->token.kind) {
    case TOKEN_ADD:
    case TOKEN_SUB:
        if (check_children) {
            check_expr(c, binary->lhs, REF_NONE);
            check_expr(c, binary->rhs, REF_NONE);
            type_assert_node(c, binary->rhs, binary->lhs);
        }

        if (!type_is_numeric(binary->lhs->type) && !type_is_pointer(binary->lhs->type)) {
            binary->overload =
                get_operator_overload(c, token_kind_to_operator_method_name(n->token.kind), binary->lhs, n, n->module);
        }
        n->type = binary->lhs->type;
        break;

    case TOKEN_MUL:
    case TOKEN_DIV:
    case TOKEN_MOD:
        if (check_children) {
            check_expr(c, binary->lhs, REF_NONE);
            check_expr(c, binary->rhs, REF_NONE);
            type_assert_node(c, binary->rhs, binary->lhs);
        }

        if (type_is_pointer(binary->lhs->type)) {
            error_node(EK_ERROR, n, "This operation is not valid for pointers");
            error_node(EK_NOTE, binary->lhs, "The operands are of type %s", type_to_cstr(binary->lhs->type));
            exit(c, 1);
        }

        if (!type_is_numeric(binary->lhs->type)) {
            binary->overload =
                get_operator_overload(c, token_kind_to_operator_method_name(n->token.kind), binary->lhs, n, n->module);
        }
        n->type = binary->lhs->type;
        break;

    case TOKEN_SHL:
    case TOKEN_SHR:
    case TOKEN_BOR:
    case TOKEN_BAND:
    case TOKEN_BXOR:
        if (check_children) {
            check_expr(c, binary->lhs, REF_NONE);
            check_expr(c, binary->rhs, REF_NONE);
            type_assert_node(c, binary->rhs, binary->lhs);
        }

        if (type_is_pointer(binary->lhs->type)) {
            error_node(EK_ERROR, n, "This operation is not valid for pointers");
            error_node(EK_NOTE, binary->lhs, "The operands are of type %s", type_to_cstr(binary->lhs->type));
            exit(c, 1);
        }

        if (!type_is_numeric(binary->lhs->type)) {
            binary->overload =
                get_operator_overload(c, token_kind_to_operator_method_name(n->token.kind), binary->lhs, n, n->module);
        }
        n->type = binary->lhs->type;
        break;

        // The following can never be ran as a result of autocast, therefore not considering 'check_children'

    case TOKEN_LOR:
    case TOKEN_LAND:
    case TOKEN_LXOR:
        if (check_children) {
            check_expr(c, binary->lhs, REF_NONE);
            check_expr(c, binary->rhs, REF_NONE);
            type_assert(c, binary->lhs, (Type) {.kind = TYPE_BOOL});
            type_assert_node(c, binary->rhs, binary->lhs);
        }
        n->type = binary->lhs->type;
        break;

    case TOKEN_GT:
    case TOKEN_GE:
    case TOKEN_LT:
    case TOKEN_LE:
        check_expr(c, binary->lhs, REF_NONE);
        check_expr(c, binary->rhs, REF_NONE);
        type_assert_node(c, binary->rhs, binary->lhs);
        if (!type_is_numeric(binary->lhs->type) && !type_is_pointer(binary->lhs->type)) {
            binary->overload = get_operator_overload_ex(
                c,
                token_kind_to_operator_method_name(n->token.kind),
                binary->lhs->type,
                n,
                n->module,
                true,
                false,
                binary->lhs,
                -1);

            if (binary->overload.fn && !binary->overload.fn->is_compare_operator_complete) {
                assert(binary->overload.fn->returns.head);
                error_node(
                    EK_ERROR, n, "Type %s does not implement ordered comparisons", type_to_cstr(binary->lhs->type));
                error_node(
                    EK_NOTE,
                    binary->overload.fn->returns.head,
                    "The method '" SV_Fmt "' only implements equality checking since its return type is %s, not %s",
                    SV_Arg(binary->overload.fn->defined_as->node.token.sv),
                    type_to_cstr(*binary->overload.fn->node.type.spec.fn->return_type),
                    type_to_cstr(c->ordering_type));
                exit(c, 1);
            }
        }
        n->type = (Type) {.kind = TYPE_BOOL};
        break;

    case TOKEN_EQ:
    case TOKEN_NE:
        check_expr(c, binary->lhs, REF_NONE);
        check_expr(c, binary->rhs, REF_NONE);
        if (check_expr_binary_equality(c, binary, binary->lhs, binary->rhs)) {
            // OK
        } else if (check_expr_binary_equality(c, binary, binary->rhs, binary->lhs)) {
            // OK
        } else {
            type_assert_node(c, binary->rhs, binary->lhs);
            check_that_type_is_known(c, binary->lhs);

            if (try_auto_cast_type_to_rtti(c, binary->lhs, c->type_info_pointer_type)) {
                assert(try_auto_cast_type_to_rtti(c, binary->rhs, c->type_info_pointer_type));
            } else if (!type_is_scalar(binary->lhs->type)) {
                binary->overload = get_operator_overload(
                    c, token_kind_to_operator_method_name(n->token.kind), binary->lhs, n, n->module);
            }
        }
        n->type = (Type) {.kind = TYPE_BOOL};
        break;

    case TOKEN_SET:
    case TOKEN_ADD_SET:
    case TOKEN_SUB_SET:
    case TOKEN_MUL_SET:
    case TOKEN_DIV_SET:
    case TOKEN_MOD_SET:
    case TOKEN_SHL_SET:
    case TOKEN_SHR_SET:
    case TOKEN_BOR_SET:
    case TOKEN_BAND_SET:
    case TOKEN_BXOR_SET:
        check_assignment(c, binary);
        break;

    case TOKEN_MAP:
        check_expr(c, binary->lhs, REF_NONE);
        if (n->token.as.integer == 0) {
            check_that_type_is_known(c, binary->lhs);
            finalize_untyped_type(c, binary->lhs);
            check_that_type_is_hashable(c, binary->lhs, &binary->lhs->type, MOH_HASH);

            if (binary->rhs) {
                check_expr(c, binary->rhs, REF_NONE);
                type_assert(c, binary->rhs, type_with_ref(c->hasher_type, 1));

                if (!n->is_stmt) {
                    error_node(EK_ERROR, n, "This cannot be used as a value as it does not result in anything");
                    exit(c, 1);
                }
            } else {
                n->type = (Type) {.kind = TYPE_U64};
            }
        } else if (n->token.as.integer == 1) {
            check_expr(c, binary->rhs, REF_NONE);
            type_assert_node(c, binary->rhs, binary->lhs);

            check_that_type_is_known(c, binary->lhs);
            finalize_untyped_type(c, binary->lhs);
            check_that_type_is_hashable(c, binary->lhs, &binary->lhs->type, MOH_COMPARE);
            n->type = (Type) {.kind = TYPE_BOOL};
        } else {
            unreachable();
        }
        break;

    default:
        unreachable();
    }
}

static void
check_whether_receiver_can_be_passed(Compiler *c, Node *n, Node *receiver, const Type_Fn *fn_spec, const char *label) //
{
    assert(fn_spec->args_count);
    const Type receiver_type = fn_spec->args[0].type;
    if (receiver_type.ref > receiver->type.ref + 1) {
        error_node(EK_ERROR, n, "Too many levels of pointer indirection in %s call", label);
        error_node(
            EK_NOTE,
            receiver,
            "This is of type %s, but the receiver is expected to be %s",
            type_to_cstr(receiver->type),
            type_to_cstr(receiver_type));
        exit(c, 1);
    }

    if (receiver_type.ref > receiver->type.ref && !receiver->is_memory) {
        error_node(EK_ERROR, n, "Too many levels of pointer indirection in %s call", label);
        error_node(
            EK_NOTE,
            receiver,
            "This is of type %s, but the receiver is expected to be %s",
            type_to_cstr(receiver->type),
            type_to_cstr(receiver_type));

        afprintf(
            stderr,
            ANSI_COLOR_YELLOW | ANSI_BOLD,
            "    This value does not exist in memory, therefore cannot take reference to it\n\n");
        exit(c, 1);
    }
}

void check_expr_member(Compiler *c, Node_Member *member, Ref_Kind ref, bool *is_ref_valid) {
    Node *n = (Node *) member;
    if (member->lhs) {
        {
            Ref_Kind ref_member = ref;
            switch (ref_member) {
            case REF_ADDR:
                ref_member = REF_ADDR_MEMBER;
                break;

            case REF_ASSIGN:
                ref_member = REF_ASSIGN_MEMBER;
                break;

            case REF_NONE:
            case REF_SLICE:
            case REF_ADDR_MEMBER:
            case REF_ASSIGN_MEMBER:
                // Pass
                break;
            }

            check_expr(c, member->lhs, ref_member);
        }

        check_that_type_is_known(c, member->lhs);
        finalize_untyped_type(c, member->lhs);
        check_whether_member_access_is_valid(c, member);

        *is_ref_valid = true; // check_node() has already determined that the reference is valid

        // Method
        bool can_have_methods = false;
        if (!type_kind_eq(member->lhs->type, TYPE_TRAIT)) {
            Method_Spec spec = {0};
            if (get_method_spec(c, member->lhs, member->lhs->type, n->token.sv, &spec, NULL)) {
                can_have_methods = true;
                member->method = get_method(c, spec, member->node.module);
                if (member->method) {
                    n->type = member->method->node.type;
                    assert(n->type.kind == TYPE_FN);
                    check_whether_receiver_can_be_passed(c, n, member->lhs, n->type.spec.fn, "method");
                    *is_ref_valid = ref == REF_NONE;
                }
            }
        }

        if (!member->method) {
            n->is_memory = member->lhs->is_memory;
            if (member->lhs->type.is_meta && member->lhs->type.kind == TYPE_ENUM) {
                const Type_Enum *enumm = &member->lhs->type.spec.enumm;
                member->enum_value = get_enum_value(c, enumm, n->token.sv, &n->token);
                member->is_enum = true;
                n->type = type_without_meta(member->lhs->type);
            } else if (type_kind_eq(member->lhs->type, TYPE_TRAIT)) {
                Type_Trait *spec = member->lhs->type.spec.trait;
                if (member->rhs) {
                    check_expr(c, member->rhs, REF_NONE);
                    type_assert_type(c, member->rhs);
                    n->type = type_without_meta(member->rhs->type);
                    check_type_satisfies_trait(c, n->type, spec, member->rhs, -1);
                } else if (sv_match(n->token.sv, "type")) {
                    n->type = c->type_info_pointer_type;
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "data")) {
                    n->type = (Type) {.kind = TYPE_RAWPTR};
                    member->field_index = 1;
                } else if (sv_match(n->token.sv, "impl")) {
                    n->type = (Type) {.kind = TYPE_RAWPTR};
                    member->field_index = 2;
                } else {
                    bool ok = false;
                    for (size_t i = 0; i < spec->methods_count; i++) {
                        const Type_Trait_Method *it = &spec->methods[i];
                        if (sv_eq(n->token.sv, it->name)) {
                            member->trait_method = i;
                            member->is_trait = true;
                            ok = true;
                            n->type = it->type;
                        }
                    }

                    if (!ok) {
                        error_undefined_in(c, &n->token, &member->lhs->type, "field or method");
                    }
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_UNION)) {
                if (member->rhs) {
                    check_expr(c, member->rhs, REF_NONE);
                    type_assert_type(c, member->rhs);
                    member->union_index = get_union_type_index(c, member->rhs, member->lhs->type);
                    n->type = type_without_meta(member->rhs->type);
                } else {
                    const Type_Union *spec = member->lhs->type.spec.unionn;
                    if (spec->definition->is_c_union) {
                        bool found = false;
                        for (size_t i = 0; i < spec->variants_count; i++) {
                            const Type_Union_Variant *it = &spec->variants[i];
                            if (sv_eq(it->name, n->token.sv)) {
                                n->type = it->type;
                                member->field_index = 0;
                                found = true;
                                break;
                            }
                        }

                        if (!found) {
                            error_undefined_in(c, &n->token, &member->lhs->type, "variant or method");
                        }
                    } else {
                        if (sv_match(n->token.sv, "type")) {
                            n->type = (Type) {.kind = TYPE_S64};
                            member->field_index = 0;
                        } else {
                            error_undefined_in(c, &n->token, &member->lhs->type, "field or method");
                        }
                    }
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_STRUCT)) {
                Type_Struct_Field *definition = NULL;

                Type_Struct *spec = member->lhs->type.spec.structt;
                for (size_t i = 0; i < spec->fields_count; i++) {
                    Type_Struct_Field *it = &spec->fields[i];
                    if (sv_eq(it->name, n->token.sv)) {
                        definition = it;
                        member->field_index = i;
                        break;
                    }
                }

                if (!definition) {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field or method");
                }

                n->type = definition->type;
            } else if (type_kind_eq(member->lhs->type, TYPE_ARRAY)) {
                if (sv_match(n->token.sv, "data")) {
                    n->type = *member->lhs->type.spec.array.element;
                    type_change_ref(&n->type, +1);
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "count")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 1;

                    n->is_memory = false;
                    *is_ref_valid = ref == REF_NONE;
                } else {
                    const SV swizzles[] = {
                        SV_Lit("xyzw"),
                        SV_Lit("rgba"),
                        SV_Lit("uv"),
                    };

                    for (size_t i = 0; i < len(swizzles); i++) {
                        const SV swizzle = swizzles[i];
                        if (sv_find(swizzle, *n->token.sv.data, NULL)) {
                            member->is_swizzle = true;
                            for (size_t i = 0; i < n->token.sv.count; i++) {
                                size_t index = 0;
                                if (!sv_find(swizzle, n->token.sv.data[i], &index)) {
                                    member->is_swizzle = false;
                                    break;
                                }

                                if (index >= member->lhs->type.spec.array.count) {
                                    error_token(
                                        EK_ERROR,
                                        n->token,
                                        "Component '%c' does not exist in type %s",
                                        n->token.sv.data[i],
                                        type_to_cstr(member->lhs->type));
                                    exit(c, 1);
                                }
                            }

                            if (!member->is_swizzle) {
                                break;
                            }
                        }
                    }

                    if (member->is_swizzle) {
                        if (n->token.sv.count == 1) {
                            n->type = *member->lhs->type.spec.array.element;
                        } else {
                            n->type = type_without_ref(member->lhs->type);
                            n->type.spec.array.count = n->token.sv.count;
                            *is_ref_valid = ref == REF_NONE;
                        }
                    } else {
                        error_undefined_in(c, &n->token, &member->lhs->type, "field");
                    }
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_DYNAMIC_ARRAY)) {
                if (sv_match(n->token.sv, "data")) {
                    n->type = *member->lhs->type.spec.slice.element;
                    type_change_ref(&n->type, +1);
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "count")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 1;
                } else if (sv_match(n->token.sv, "capacity")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 2;
                } else if (sv_match(n->token.sv, "allocator")) {
                    n->type = c->allocator_type;
                    member->field_index = 3;
                } else {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field");
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_MAP)) {
                if (sv_match(n->token.sv, "data")) {
                    n->type = (Type) {.kind = TYPE_RAWPTR};
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "count")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 1;
                } else if (sv_match(n->token.sv, "capacity")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 2;
                } else if (sv_match(n->token.sv, "allocator")) {
                    n->type = c->allocator_type;
                    member->field_index = 3;
                } else {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field");
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_SLICE)) {
                if (sv_match(n->token.sv, "data")) {
                    n->type = *member->lhs->type.spec.slice.element;
                    type_change_ref(&n->type, +1);
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "count")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 1;
                } else {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field");
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_ERROR)) {
                if (!member->rhs) {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field");
                }

                check_expr(c, member->rhs, REF_NONE);
                n->type = type_without_meta(type_assert_type(c, member->rhs));
                if (!type_is_error_enum(n->type)) {
                    error_node(EK_ERROR, member->rhs, "Type %s is not an error enumeration", type_to_cstr(n->type));
                    exit(c, 1);
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_STRING)) {
                if (sv_match(n->token.sv, "data")) {
                    n->type = (Type) {.kind = TYPE_U8, .ref = 1};
                    member->field_index = 0;
                } else if (sv_match(n->token.sv, "count")) {
                    n->type = (Type) {.kind = TYPE_S64};
                    member->field_index = 1;
                } else {
                    error_undefined_in(c, &n->token, &member->lhs->type, "field");
                }
            } else if (type_kind_eq(member->lhs->type, TYPE_MODULE)) {
                check_ident(c, n, ref);
            } else {
                bool ok = false;
                if (member->lhs->type.is_meta) {
                    bool skip = false;

                    const Type receiver = type_without_meta(member->lhs->type);
                    if (member->lhs->type.kind == TYPE_TRAIT) {
                        if (member->rhs) {
                            check_expr(c, member->rhs, REF_NONE);
                            member->trait_impl = check_type_satisfies_trait(
                                c,
                                type_without_meta(type_assert_type(c, member->rhs)),
                                member->lhs->type.spec.trait,
                                member->rhs,
                                -1);

                            n->type = (Type) {.kind = TYPE_RAWPTR};
                            ok = true;
                            skip = true;
                        } else {
                            error_node(EK_ERROR, n, "Cannot access trait methods from the type itself");
                            afprintf(
                                stderr,
                                ANSI_COLOR_YELLOW | ANSI_BOLD,
                                "    First create a value of type %s. Then access methods from that value.\n\n",
                                type_to_cstr(receiver));
                            exit(c, 1);
                        }
                    }

                    if (!skip) {
                        Method_Spec spec = {0};
                        if (get_method_spec(c, member->lhs, receiver, n->token.sv, &spec, NULL)) {
                            member->method = get_method(c, spec, member->node.module);
                            if (member->method) {
                                ok = true;
                                n->type = member->method->node.type;
                            } else {
                                error_undefined_in(c, &n->token, &member->lhs->type, "method");
                            }
                        } else {
                            error_node(EK_ERROR, n, "There are no methods defined on %s", type_to_cstr(receiver));
                            exit(c, 1);
                        }
                    }
                }

                if (!ok) {
                    if (can_have_methods) {
                        error_undefined_in(c, &n->token, &member->lhs->type, "method");
                    } else {
                        error_node(EK_ERROR, n, "Cannot access field of %s", type_to_cstr(member->lhs->type));
                        exit(c, 1);
                    }
                }
            }
        }
    } else {
        check_whether_member_access_is_valid(c, member);
        n->type = (Type) {.kind = TYPE_UNKNOWN_ENUM};
        member->is_enum = true;
    }
}

void check_expr_map(Compiler *c, Node_Map *map, Ref_Kind ref, bool *is_ref_valid) {
    Node *n = (Node *) map;
    check_expr(c, map->key, REF_NONE);
    type_assert_type(c, map->key);
    map->key->type.is_meta = false;

    check_expr(c, map->value, REF_NONE);
    type_assert_type(c, map->value);
    map->value->type.is_meta = false;

    n->type = (Type) {
        .is_meta = true,
        .kind = TYPE_MAP,
        .spec.map.key = &map->key->type,
        .spec.map.value = &map->value->type,
    };

    *is_ref_valid = ref == REF_ADDR || ref == REF_ADDR_MEMBER;
}

void check_expr_enum(Compiler *c, Node_Enum *enumm) {
    Node *n = (Node *) enumm;

    Type_Enum spec = {.underlying = TYPE_INT, .definition = enumm};
    Type      underlying = {.kind = spec.underlying};
    bool      is_error = false;
    if (enumm->underlying) {
        check_expr(c, enumm->underlying, REF_NONE);
        underlying = type_without_meta(type_assert_type(c, enumm->underlying));

        const Type error = {.kind = TYPE_ERROR};
        is_error = type_eq(underlying, error);

        if (!type_is_integer(underlying) && !is_error) {
            error_node(
                EK_ERROR,
                enumm->underlying,
                "Expected underlying type of the enumeration to be an integer or %s, got %s",
                type_to_cstr(error),
                type_to_cstr(underlying));
            exit(c, 1);
        }

        spec.underlying = underlying.kind;
    }

    Int128 iota = {0};
    if (is_error) {
        da_push(&c->error_enums_list, enumm);

        // Let us be real. What sort of code base is going to have 4_294_967_295 error enum definitions?
        assert(c->error_enums_list.count <= UINT32_MAX);
        enumm->error_enums_list_index = c->error_enums_list.count;
        iota = int128_from_u64(enumm->error_enums_list_index << 32);
    }

    Int128 iota_init = iota;
    ll_foreach(it, &enumm->values) {
        ll_foreach(prev, &enumm->values) {
            if (prev == it) {
                break;
            }

            if (sv_eq(it->token.sv, prev->token.sv)) {
                error_redefinition(c, it, &prev->token.pos);
            }
        }

        assert(it->kind == NODE_ENUM_VALUE);
        Node_Enum_Value *ev = (Node_Enum_Value *) it;
        if (ev->expr) {
            check_expr(c, ev->expr, REF_NONE);
            type_assert(c, ev->expr, is_error ? (Type) {.kind = TYPE_U32} : underlying);

            const Const_Value value = eval_const_expr(c, ev->expr, false, false);
            assert(value.kind == CONST_VALUE_INT);
            iota = value.as.integer;

            if (is_error) {
                iota = int128_add(
                    int128_shl(INT128_FROM_U64(enumm->error_enums_list_index), INT128_FROM_U64(32), false),
                    iota,
                    false);
            }
        }

        it->type.kind = underlying.kind;
        if (is_error) {
            check_int_limit(c, it, int128_sub(iota, iota_init, false));
        } else {
            check_int_limit(c, it, iota);
        }
        it->type.kind = TYPE_VOID;
        it->token.as.integer = iota.low;

        iota = int128_add(iota, INT128_FROM_U64(1), true);
    }

    n->type = (Type) {.kind = TYPE_ENUM, .is_meta = true, .spec.enumm = spec};
}

void check_expr_trait(Compiler *c, Node_Trait *trait) {
    Node *n = (Node *) trait;

    Type_Trait *spec = arena_alloc(&default_arena, sizeof(*spec));
    spec->definition = trait;

    n->type = (Type) {
        .kind = TYPE_TRAIT,
        .is_meta = true,
        .spec.trait = spec,
    };

    if (trait->defined_as) {
        trait->defined_as->node.type = n->type;
    }

    const size_t methods_start = c->trait_methods.count;
    ll_foreach(method, &trait->methods) {
        if (method->kind == NODE_DEFINE) {
            Node_Define *define = (Node_Define *) method;

            assert(define->name->kind == NODE_ATOM && define->name->token.kind == TOKEN_IDENT);
            Node_Atom *it = (Node_Atom *) define->name;
            for (size_t i = methods_start; i < c->trait_methods.count; i++) {
                const Type_Trait_Method previous = c->trait_methods.data[i];
                if (sv_eq(previous.name, it->node.token.sv)) {
                    if (previous.spread) {
                        error_node(EK_ERROR, (Node *) it, "Redefinition of '" SV_Fmt "'", SV_Arg(it->node.token.sv));
                        error_node(
                            EK_NOTE, previous.spread, "It was first defined in this trait here by spreading this");

                        Node_Trait *definition = previous.spread->type.spec.trait->definition;
                        if (definition->defined_as) {
                            error_node(EK_NOTE, (Node *) definition, "Here is the trait we are spreading from");
                        }
                        exit(c, 1);
                    } else {
                        error_redefinition(c, (const Node *) it, &previous.pos);
                    }
                }
            }

            it->definition_spec->is_local = false;
            check_definition(c, it, define->expr, define->type, false);
            assert(define->type);
            assert(type_kind_eq(define->type->type, TYPE_FN) && !define->type->type.ref);

            const Type_Trait_Method tm = {
                .pos = it->node.token.pos,
                .name = it->node.token.sv,
                .type = define->type->type,
                .signature = (Node_Fn *) define->type,
            };
            da_push(&c->trait_methods, tm);
        } else if (method->kind == NODE_UNARY && method->token.kind == TOKEN_SPREAD) {
            Node_Unary *unary = (Node_Unary *) method;
            check_expr(c, unary->value, REF_NONE);

            const Type from = type_without_meta(type_assert_type(c, unary->value));
            if (!type_kind_eq(from, TYPE_TRAIT)) {
                error_node(EK_ERROR, unary->value, "Expected trait type, got %s", type_to_cstr(from));
                exit(c, 1);
            }

            if (from.ref) {
                error_node(
                    EK_ERROR, unary->value, "Cannot spread %s without dereferencing it first", type_to_cstr(from));
                exit(c, 1);
            }

            for (size_t i = 0; i < from.spec.trait->methods_count; i++) {
                Type_Trait_Method it = from.spec.trait->methods[i];
                if (!sv_match(it.name, "_")) {
                    for (size_t i = methods_start; i < c->trait_methods.count; i++) {
                        Type_Trait_Method previous = c->trait_methods.data[i];
                        if (sv_eq(previous.name, it.name)) {
                            error_node(
                                EK_ERROR,
                                unary->value,
                                "While spreading this trait, we encountered a method '" SV_Fmt
                                "' that is already defined",
                                SV_Arg(it.name));
                            error_parts(
                                EK_NOTE, previous.name, previous.pos, "It was first defined in this trait here");

                            Node_Trait *definition = from.spec.trait->definition;
                            if (definition->defined_as) {
                                error_node(EK_NOTE, (Node *) definition, "Here is the trait we are spreading");
                            }

                            exit(c, 1);
                        }
                    }
                }

                it.spread = unary->value;
                da_push(&c->trait_methods, it);
            }
        } else {
            unreachable();
        }
    }

    spec->methods_count = c->trait_methods.count - methods_start;
    spec->methods = arena_clone(
        &default_arena, &c->trait_methods.data[methods_start], spec->methods_count * sizeof(*spec->methods));
    c->trait_methods.count = methods_start;
}

void check_expr_union(Compiler *c, Node_Union *unionn) {
    Node *n = (Node *) unionn;

    Type_Union *spec = arena_alloc(&default_arena, sizeof(*spec));
    spec->definition = unionn;

    n->type = (Type) {
        .kind = TYPE_UNION,
        .is_meta = true,
        .spec.unionn = spec,
    };

    if (unionn->defined_as) {
        unionn->defined_as->node.type = n->type;
    }

    spec->variants = arena_alloc(&default_arena, unionn->variants_count * sizeof(*spec->variants));
    spec->variants_count = unionn->variants_count;

    size_t iota = 0;
    if (unionn->is_c_union) {
        ll_foreach(variant, &unionn->variants) {
            if (variant->kind == NODE_DEFINE) {
                Node_Define *define = (Node_Define *) variant;

                Node_Atom *it = NULL;
                while ((it = (Node_Atom *) node_iter((Node *) it, define->name))) {
                    for (size_t i = 0; i < iota; i++) {
                        const Type_Union_Variant *prev = &spec->variants[i];
                        if (sv_eq(prev->name, it->node.token.sv)) {
                            error_redefinition(c, (Node *) it, &prev->pos);
                        }
                    }

                    it->definition_spec->is_local = false;
                    check_definition(c, it, define->expr, define->type, false);

                    Type_Union_Variant *variant = &spec->variants[iota++];
                    variant->pos = it->node.token.pos;
                    variant->name = it->node.token.sv;
                    variant->type = type_without_meta(it->node.type);
                }
            } else {
                unreachable();
            }
        }
    } else {
        ll_foreach(it, &unionn->variants) {
            check_expr(c, it, REF_NONE);
            type_assert_type(c, it);

            Type_Union_Variant *variant = &spec->variants[iota];
            variant->pos = it->token.pos;
            variant->type = type_without_meta(it->type);

            for (size_t i = 0; i < iota; i++) {
                const Type_Union_Variant *prev = &spec->variants[i];
                if (type_eq(prev->type, variant->type)) {
                    error_redefinition(c, it, &prev->pos);
                }
            }

            iota++;
        }
    }
}

static void check_polymorph(Compiler *c, Node_Polymorph *p) {
    ll_foreach(it, &p->constraints) {
        check_expr(c, it, REF_NONE);
        if (!type_meta_kind_eq(it->type, TYPE_TRAIT)) {
            error_node(
                EK_ERROR, it, "Expected polymorph constraint to be a trait type, got %s", type_to_cstr(it->type));
            exit(c, 1);
        }
        it->type.is_meta = false;
    }
    p->node.type = p->name->node.type;
}

void check_expr_struct(Compiler *c, Node_Struct *structt) {
    Node *n = (Node *) structt;

    Type_Struct *spec = arena_alloc(&default_arena, sizeof(*spec));
    spec->definition = structt;
    spec->original_definition = structt;
    spec->polymorphs = arena_alloc(&default_arena, structt->polymorphs.count * sizeof(*spec->polymorphs));

    if (structt->polymorphs.count && !structt->defined_as) {
        error_node(EK_NOTE, n, "A polymorphic type must be defined as a constant before it can be used");
        exit(c, 1);
    }

    ll_foreach(it, &structt->polymorphs) {
        if (!it->is_monomorphized) {
            for (size_t i = 0; i < spec->polymorphs_count; i++) {
                const Token *previous = &spec->polymorphs[i]->name->node.token;
                if (sv_eq(previous->sv, it->name->node.token.sv)) {
                    error_redefinition(c, (Node *) it->name, &previous->pos);
                }
            }

            assert(it->name->definition_spec);
            Node_Define *define = it->name->definition_spec->definition_node;

            if (define->type) {
                check_expr(c, define->type, REF_NONE);
                it->name->node.type = type_without_meta(type_assert_type(c, define->type));
            }

            if (define->expr) {
                check_expr(c, define->expr, REF_NONE);
                if (define->type) {
                    type_assert(c, define->expr, it->name->node.type);
                } else {
                    if (define->expr->type.is_meta) {
                        it->name->node.type = c->type_info_pointer_type;
                    } else {
                        it->name->node.type = define->expr->type;
                    }
                }

                it->name->definition_spec->const_value = eval_const_expr(c, define->expr, false, false);
                it->name->definition_spec->is_const_value_evaluated = true;
            } else {
                spec->polymorphs_count_min++;
            }

            check_polymorph(c, it);
            if (type_eq(it->node.type, c->type_info_pointer_type)) {
                it->is_type = true;
            }
        }

        spec->polymorphs[spec->polymorphs_count++] = it;
    }

    ll_foreach(it, &structt->monomorphs) {
        assert(it->is_monomorphized);
        if (it->is_type) {
            assert(it->monomorphization_value.kind == CONST_VALUE_TYPE);
            it->node.type = it->monomorphization_value.as.type;
            it->node.type.is_meta = true;
        } else {
            it->node.type = it->monomorphization_type;
        }
    }

    n->type = (Type) {
        .kind = TYPE_STRUCT,
        .is_meta = true,
        .spec.structt = spec,
    };

    if (structt->defined_as && type_kind_eq(structt->defined_as->node.type, TYPE_VOID)) {
        structt->defined_as->node.type = n->type;
    }

    if (!structt->polymorphs.count) {
        const size_t fields_start = c->struct_fields.count;
        ll_foreach(field, &structt->fields) {
            if (field->kind == NODE_DEFINE) {
                Node_Define *define = (Node_Define *) field;

                Node_Atom *it = NULL;
                while ((it = (Node_Atom *) node_iter((Node *) it, define->name))) {
                    if (!sv_match(it->node.token.sv, "_")) {
                        for (size_t i = fields_start; i < c->struct_fields.count; i++) {
                            Type_Struct_Field previous = c->struct_fields.data[i];
                            if (sv_eq(previous.name, it->node.token.sv)) {
                                if (previous.spread) {
                                    error_node(
                                        EK_ERROR,
                                        (Node *) it,
                                        "Redefinition of '" SV_Fmt "'",
                                        SV_Arg(it->node.token.sv));
                                    error_node(
                                        EK_NOTE,
                                        previous.spread,
                                        "It was first defined in this structure here by spreading this");

                                    Node_Struct *definition = previous.spread->type.spec.structt->definition;
                                    if (definition->defined_as) {
                                        error_node(
                                            EK_NOTE,
                                            (Node *) definition,
                                            "Here is the structure we are spreading from");
                                    }

                                    exit(c, 1);
                                }
                                error_redefinition(c, (Node *) it, &previous.pos);
                            }
                        }
                    }

                    it->definition_spec->is_local = false;
                    check_definition(c, it, define->expr, define->type, false);

                    const Type_Struct_Field it_field = {
                        .name = it->node.token.sv,
                        .pos = it->node.token.pos,
                        .type = it->node.type,
                    };
                    da_push(&c->struct_fields, it_field);
                }
            } else if (field->kind == NODE_UNARY && field->token.kind == TOKEN_SPREAD) {
                Node_Unary *unary = (Node_Unary *) field;
                check_expr(c, unary->value, REF_NONE);
                type_assert_type(c, unary->value);

                const Type from = type_without_meta(unary->value->type);
                if (!type_kind_eq(from, TYPE_STRUCT)) {
                    error_node(EK_ERROR, unary->value, "Expected structure type, got %s", type_to_cstr(from));
                    exit(c, 1);
                }

                if (from.ref) {
                    error_node(
                        EK_ERROR, unary->value, "Cannot spread %s without dereferencing it first", type_to_cstr(from));
                    exit(c, 1);
                }

                for (size_t i = 0; i < from.spec.structt->fields_count; i++) {
                    Type_Struct_Field it = from.spec.structt->fields[i];
                    if (!sv_match(it.name, "_")) {
                        for (size_t i = fields_start; i < c->struct_fields.count; i++) {
                            Type_Struct_Field previous = c->struct_fields.data[i];
                            if (sv_eq(previous.name, it.name)) {
                                error_node(
                                    EK_ERROR,
                                    unary->value,
                                    "While spreading this structure, we encountered a field '" SV_Fmt
                                    "' that is already defined",
                                    SV_Arg(it.name));
                                error_parts(
                                    EK_NOTE,
                                    previous.name,
                                    previous.pos,
                                    "It was first defined in this structure here");

                                Node_Struct *definition = from.spec.structt->definition;
                                if (definition->defined_as) {
                                    error_node(EK_NOTE, (Node *) definition, "Here is the structure we are spreading");
                                }

                                exit(c, 1);
                            }
                        }
                    }

                    it.pos = unary->value->token.pos;
                    it.spread = unary->value;
                    da_push(&c->struct_fields, it);
                }
            } else {
                unreachable();
            }
        }

        const size_t fields_count = c->struct_fields.count - fields_start;
        if (fields_count) {
            spec->fields = arena_clone(
                &default_arena, &c->struct_fields.data[fields_start], fields_count * sizeof(*c->struct_fields.data));
            spec->fields_count = fields_count;
        }

        c->struct_fields.count = fields_start;
    }
}

void check_expr_compound(Compiler *c, Node_Compound *compound) {
    Node *n = (Node *) compound;
    if (!type_kind_eq(n->type, TYPE_UNKNOWN_COMPOUND)) {
        compound->is_not_compound =
            (n->type.ref || (n->type.kind != TYPE_STRUCT && n->type.kind != TYPE_ARRAY && n->type.kind != TYPE_SLICE));
    }

    // For C union literal
    const Type_Union *c_union_spec = NULL;
    if (type_is_union(n->type, true)) {
        c_union_spec = n->type.spec.unionn;
    }

    // For structure literal
    const Type_Struct *struct_spec = NULL;
    if (n->type.kind == TYPE_STRUCT) {
        struct_spec = n->type.spec.structt;
    }

    size_t array_count = 0;
    size_t ordered_iota = 0;

    const size_t designated_initializers_count_save = c->designated_initializers.count;
    for (Node *iter = compound->children.head; iter; iter = iter->next) {
        size_t it_iota = 0;
        Node  *it = iter;
        if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
            if (compound->is_not_compound && !c_union_spec) {
                error_node(EK_ERROR, it, "Cannot have designated initializers for %s", type_to_cstr(n->type));
                exit(c, 1);
            }

            Node_Binary *it_binary = (Node_Binary *) it;
            if (c_union_spec) {
                if (it_binary->lhs->kind != NODE_ATOM || it_binary->lhs->token.kind != TOKEN_IDENT) {
                    error_node(EK_ERROR, it_binary->lhs, "Expected designated initializer to be variant name");
                    exit(c, 1);
                }
                Node_Atom *it_field_name = (Node_Atom *) it_binary->lhs;

                bool ok = false;
                for (size_t i = 0; i < c_union_spec->variants_count; i++) {
                    const Type_Union_Variant *variant = &c_union_spec->variants[i];
                    if (sv_eq(variant->name, it_field_name->node.token.sv)) {
                        it->token.as.integer = i;
                        ok = true;
                        break;
                    }
                }

                if (!ok) {
                    error_undefined_in(c, &it_field_name->node.token, &n->type, "variant");
                }
            } else if (struct_spec) {
                if (it_binary->lhs->kind != NODE_ATOM || it_binary->lhs->token.kind != TOKEN_IDENT) {
                    error_node(EK_ERROR, it_binary->lhs, "Expected designated initializer to be field name");
                    exit(c, 1);
                }
                Node_Atom *it_field_name = (Node_Atom *) it_binary->lhs;

                bool ok = false;
                for (size_t i = 0; i < struct_spec->fields_count; i++) {
                    const Type_Struct_Field *field = &struct_spec->fields[i];
                    if (sv_eq(field->name, it_field_name->node.token.sv)) {
                        it->token.as.integer = i;
                        ok = true;
                        break;
                    }
                }

                if (!ok) {
                    error_undefined_in(c, &it_field_name->node.token, &n->type, "field");
                }
            } else if (n->type.kind == TYPE_ARRAY || n->type.kind == TYPE_SLICE) {
                check_expr(c, it_binary->lhs, REF_NONE);
                type_assert_numeric(c, it_binary->lhs, false, false);

                const Const_Value value = eval_const_expr(c, it_binary->lhs, false, false);
                assert(value.kind == CONST_VALUE_INT);

                if (n->type.kind == TYPE_ARRAY &&
                    int128_ge(value.as.integer, int128_from_u64(n->type.spec.array.count), true)) //
                {
                    error_node(
                        EK_ERROR,
                        it_binary->lhs,
                        "Index %s is out of bounds in array of length %zu",
                        int128_to_cstr(value.as.integer),
                        n->type.spec.array.count);
                    exit(c, 1);
                }

                it->token.as.integer = i64_from_int128(c, it_binary->lhs, value.as.integer, true, "index");
            } else if (n->type.kind == TYPE_UNKNOWN_COMPOUND) {
                // Nothing
            } else {
                unreachable();
            }

            if (c_union_spec || struct_spec || n->type.kind == TYPE_ARRAY || n->type.kind == TYPE_SLICE) {
                for (size_t i = designated_initializers_count_save; i < c->designated_initializers.count; i++) {
                    const size_t it_index = it->token.as.integer;

                    Node *previous = c->designated_initializers.data[i];
                    if (previous->token.as.integer == it_index) {
                        if (n->type.kind == TYPE_STRUCT) {
                            error_node(
                                EK_ERROR,
                                it,
                                "Multiple initializers passed for field '" SV_Fmt "'",
                                SV_Arg(struct_spec->fields[it_index].name));
                        } else if (n->type.kind == TYPE_ARRAY || n->type.kind == TYPE_SLICE) {
                            error_node(EK_ERROR, it, "Multiple initializers passed for index %zu", it_index);
                        } else {
                            unreachable();
                        }

                        error_node(EK_NOTE, previous, "Passed here already");
                        exit(c, 1);
                    }
                }
                da_push(&c->designated_initializers, it);
            }

            it_iota = it->token.as.integer;
            it = it_binary->rhs;
        } else {
            it_iota = ordered_iota++;
            if (compound->is_not_compound) {
                if (it_iota) {
                    error_node(EK_ERROR, it, "Too many positional initializers for %s", type_to_cstr(n->type));
                    exit(c, 1);
                }
            } else if (n->type.kind == TYPE_STRUCT) {
                if (it_iota >= struct_spec->fields_count) {
                    error_node(EK_ERROR, it, "Too many positional initializers");
                    error_node(EK_NOTE, (Node *) struct_spec->definition, "Structure defined here");
                    exit(c, 1);
                }
            } else if (n->type.kind == TYPE_ARRAY) {
                if (it_iota >= n->type.spec.array.count) {
                    error_node(
                        EK_ERROR,
                        it,
                        "Index %zu is out of bounds in array of length %zu",
                        it_iota,
                        n->type.spec.array.count);
                    exit(c, 1);
                }
            } else if (n->type.kind == TYPE_SLICE) {
                // Pass
            } else if (n->type.kind == TYPE_UNKNOWN_COMPOUND) {
                // Pass
            } else {
                unreachable();
            }
        }

        const Type *it_type = NULL;
        if (c_union_spec) {
            it_type = &c_union_spec->variants[it_iota].type;
        } else if (struct_spec) {
            it_type = &struct_spec->fields[it_iota].type;
        } else if (compound->is_not_compound) {
            it_type = &n->type;
        } else if (n->type.kind == TYPE_ARRAY) {
            it_type = n->type.spec.array.element;
        } else if (n->type.kind == TYPE_SLICE) {
            it_type = n->type.spec.slice.element;
            array_count = max(array_count, it_iota + 1);
        } else if (n->type.kind == TYPE_UNKNOWN_COMPOUND) {
            // Pass
        } else {
            unreachable();
        }

        if (!compound->are_children_checked) {
            check_expr(c, it, REF_NONE);
        }

        if (it_type) {
            type_assert(c, it, *it_type);
        }
    }
    c->designated_initializers.count = designated_initializers_count_save;

    compound->are_children_checked = true;
    if (compound->lhs && compound->lhs->kind == NODE_INDEXABLE &&
        ((Node_Indexable *) compound->lhs)->infer_array_count) //
    {
        assert(n->type.kind == TYPE_SLICE);
        Type *element = n->type.spec.slice.element;
        n->type.spec.array.element = element;
        n->type.spec.array.count = array_count;
        n->type.kind = TYPE_ARRAY;
        compound->lhs->type = n->type;
    }

    if (n->type.kind == TYPE_SLICE) {
        compound->slice_literal_array_count = array_count;
    }
}

void check_expr_call(Compiler *c, Node_Call *call) {
    Node *n = (Node *) call;
    if (!call->fn) {
        call->fn = call->fn_source;
        check_expr(c, call->fn, REF_NONE);
        check_that_type_is_known(c, call->fn);
    }
    call->args_count = 0;

    const Type *fn_type = &call->fn->type;
    if (fn_type->is_meta) {
        if (node_is_runtime_polymorphic_expression(call->fn)) {
            call->is_monomorphization_of_polymorphic_type = true;
        }

        if (call->is_monomorphization_of_polymorphic_type) {
            assert(type_meta_kind_eq(*fn_type, TYPE_STRUCT));
            Type_Struct *spec = fn_type->spec.structt;
            if (spec->polymorphs_count) {
                const size_t monomorph_parameters_begin_save = c->monomorph_parameters.begin;
                c->monomorph_parameters.begin = c->monomorph_parameters.count;

                const Monomorphizing_Site monomorphizing_site_save = c->monomorphizing_site;
                c->monomorphizing_site.expr = (Node *) call;
                c->monomorphizing_site.node = call->fn;

                Node **parameters = arena_alloc(&temp_arena, spec->polymorphs_count * sizeof(*parameters));
                Node  *excess_argument = NULL;
                ll_foreach(arg, &call->args) {
                    Node *it = arg;
                    if (it->kind == NODE_UNARY && it->token.kind == TOKEN_SPREAD) {
                        error_node(EK_ERROR, it, "Cannot spread arguments in a cast expression");
                        exit(c, 1);
                    }

                    size_t it_index = call->args_count;
                    if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
                        Node_Binary *it_binary = (Node_Binary *) it;
                        it = it_binary->rhs;

                        Node *it_name = it_binary->lhs;
                        bool  ok = false;
                        for (size_t i = 0; i < spec->polymorphs_count; i++) {
                            Node_Polymorph *arg = spec->polymorphs[i];
                            if (sv_eq(arg->name->node.token.sv, it_name->token.sv)) {
                                it_index = i;
                                ok = true;
                                break;
                            }
                        }

                        if (!ok) {
                            error_undefined_in(c, &it_name->token, fn_type, "polymorphic parameter");
                        }

                        arg->token.as.integer = it_index;
                    }
                    check_expr(c, it, REF_NONE);

                    const size_t parts = type_kind_eq(it->type, TYPE_GROUP) ? it->type.spec.group.count : 1;
                    for (size_t i = 0; i < parts; i++) {
                        const size_t n = it_index + i;
                        if (n >= spec->polymorphs_count) {
                            continue;
                        }

                        if (parameters[n]) {
                            error_node(
                                EK_ERROR,
                                arg,
                                "Duplication of polymorphic parameter '" SV_Fmt "'",
                                SV_Arg(spec->polymorphs[n]->name->node.token.sv));

                            error_node(EK_NOTE, parameters[n], "Passed here already");
                            error_node(EK_NOTE, (Node *) spec->definition, "Structure defined here");
                            exit(c, 1);
                        }
                        parameters[n] = arg;
                    }

                    call->args_count += parts;
                    if (!excess_argument && call->args_count > spec->polymorphs_count) {
                        excess_argument = it;
                    }
                }

                // Ensure that all arguments are provided
                {
                    check_call_arity(
                        c,
                        call->fn,
                        call->args_count,
                        call->end,
                        false,
                        spec->polymorphs_count_min,
                        spec->polymorphs_count,
                        excess_argument,
                        NULL);

                    size_t not_provided_count = 0;
                    SV     not_provided_name = {0};
                    for (size_t i = 0; i < spec->polymorphs_count; i++) {
                        Node_Polymorph *it = spec->polymorphs[i];
                        if (!parameters[i] && !it->name->definition_spec->is_const_value_evaluated) {
                            not_provided_count++;
                            if (not_provided_count == 1) {
                                not_provided_name = it->name->node.token.sv;
                            } else if (not_provided_count == 2) {
                                error_token_begin(EK_ERROR, call->end);
                                fprintf(
                                    stderr,
                                    "The following polymorphic parameters are not provided: " SV_Fmt ", " SV_Fmt,
                                    SV_Arg(not_provided_name),
                                    SV_Arg(it->name->node.token.sv));
                            } else {
                                fprintf(stderr, ", " SV_Fmt, SV_Arg(it->name->node.token.sv));
                            }
                        }
                    }

                    if (not_provided_count) {
                        if (not_provided_count == 1) {
                            error_token(
                                EK_ERROR,
                                call->end,
                                "Polymorphic parameter '" SV_Fmt "' is not provided",
                                SV_Arg(not_provided_name));
                        } else {
                            error_finalize();
                        }

                        error_node(EK_NOTE, (Node *) spec->definition, "Structure defined here");
                        exit(c, 1);
                    }
                }

                size_t it_index = 0;
                ll_foreach(arg, &call->args) {
                    Node *it = arg;
                    if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
                        it = ((Node_Binary *) it)->rhs;
                        it_index = arg->token.as.integer;
                    }

                    Node_Polymorph *from_polymorph = spec->polymorphs[it_index++];
                    Node_Polymorph *to_polymorph = NULL;
                    if (it->kind == NODE_POLYMORPH) {
                        to_polymorph = (Node_Polymorph *) it;
                        to_polymorph->is_type = from_polymorph->is_type;
                        to_polymorph->is_arg = from_polymorph->is_arg;
                    }

                    bool done = false;
                    if (from_polymorph->is_type) {
                        if (to_polymorph) {
                            if (to_polymorph->is_monomorphized) {
                                add_monomorph_parameter(
                                    c,
                                    from_polymorph,
                                    to_polymorph->monomorphization_type,
                                    to_polymorph->monomorphization_value,
                                    to_polymorph);
                                done = true;
                            }
                        } else {
                            type_assert_type_or_Type(c, it);
                        }
                    } else {
                        if (to_polymorph) {
                            if (to_polymorph->is_monomorphized) {
                                add_monomorph_parameter(
                                    c,
                                    from_polymorph,
                                    to_polymorph->monomorphization_type,
                                    to_polymorph->monomorphization_value,
                                    to_polymorph);
                                done = true;
                            }
                        } else {
                            type_assert(c, it, from_polymorph->node.type);
                        }
                    }

                    if (!done) {
                        const Const_Value value = eval_const_expr(c, it, false, false);
                        if (from_polymorph->is_type && value.kind != CONST_VALUE_TYPE &&
                            value.kind != CONST_VALUE_POLYMORPH) //
                        {
                            assert(value.kind == CONST_VALUE_INT && int128_is_zero(value.as.integer));
                            error_node(
                                EK_ERROR, it, "This expression is not a constant type (It is a null RTTI pointer)");
                            exit(c, 1);
                        }
                        add_monomorph_parameter(c, from_polymorph, it->type, value, to_polymorph);
                    }
                }

                for (size_t i = 0; i < spec->polymorphs_count; i++) {
                    Node_Polymorph *polymorph = spec->polymorphs[i];
                    if (polymorph->name->definition_spec->is_const_value_evaluated) {
                        add_monomorph_parameter_default_value(
                            c, polymorph, polymorph->node.type, &polymorph->name->definition_spec->const_value, NULL);
                    }
                }

                arena_reset(&temp_arena, parameters);
                call->fn = monomorphize(c, call->fn, (Node *) call);

                c->monomorph_parameters.count = c->monomorph_parameters.begin;
                c->monomorph_parameters.begin = monomorph_parameters_begin_save;
                c->monomorphizing_site = monomorphizing_site_save;
            }
            n->type = call->fn->type;
        } else {
            call->is_type_cast = true;
            n->type = type_without_meta(*fn_type);

            Node *from = call->args.head;
            Type *from_type = &from->type;
            Type *to_type = &n->type;

            // Check the arguments and the arity
            {
                size_t args_count_max = 1;
                if (!to_type->ref && type_kind_eq(*to_type, TYPE_SLICE)) {
                    args_count_max = 2;
                }

                Node *excess_argument = NULL;
                ll_foreach(it, &call->args) {
                    if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
                        error_node(EK_ERROR, it, "Cannot use named arguments in a cast expression");
                        exit(c, 1);
                    }

                    if (it->kind == NODE_UNARY && it->token.kind == TOKEN_SPREAD) {
                        error_node(EK_ERROR, it, "Cannot spread arguments in a cast expression");
                        exit(c, 1);
                    }

                    check_expr(c, it, REF_NONE);
                    call->args_count += type_kind_eq(it->type, TYPE_GROUP) ? it->type.spec.group.count : 1;
                    if (!excess_argument && call->args_count > args_count_max) {
                        excess_argument = it;
                    }
                }

                check_call_arity(
                    c,
                    call->fn,
                    call->args_count,
                    call->end,
                    false,
                    1,
                    args_count_max,
                    excess_argument,
                    args_count_max == 1 ? "in a cast expression" : "in a pointer slice expression");
            }

            bool same = false;
            bool to_any = false;
            bool to_trait = false;
            bool to_union = false;
            if (type_eq_without_distinct(*to_type, *from_type)) {
                same = true;
            } else if (type_is_trait(*to_type)) {
                to_trait = true;
            } else if (type_is_union(*to_type, false)) {
                to_union = true;
            } else if (
                (type_eq(*to_type, (Type) {.kind = TYPE_ERROR}) || type_is_error_enum(*to_type)) &&
                node_is_null(from)) //
            {
                same = true;
                from->type = *to_type;
            } else if (type_is_scalar(*to_type)) {
                // Will be dealt later
            } else if (call->args_count == 2) {
                Node  *data = from;
                Node  *count = from;
                size_t data_index = 0;
                size_t count_index = 1;
                if (!type_kind_eq(from->type, TYPE_GROUP)) {
                    count = from->next;
                    data_index = -1;
                    count_index = -1;
                }

                Type element_type = *to_type->spec.slice.element;
                type_change_ref(&element_type, +1);
                type_assert_grouped(c, data, data_index, element_type, NULL);
                type_assert_numeric_grouped(c, count, count_index, false, false);
                call->type_cast = TYPE_CAST_POINTER_TO_SLICE;
            } else if (type_eq(*to_type, (Type) {.kind = TYPE_ERROR}) && type_is_error_enum(*from_type)) {
                same = true;
            } else if (                                                     //
                type_eq(*to_type, (Type) {.kind = TYPE_STRING}) &&          //
                (type_eq(*from_type, (Type) {.kind = TYPE_S8, .ref = 1}) || //
                 type_eq(*from_type, (Type) {.kind = TYPE_U8, .ref = 1})))  //
            {
                call->type_cast = TYPE_CAST_CSTRING_TO_STRING;
            } else {
                Type s8_type = {.kind = TYPE_S8};
                Type s8_slice_type = {
                    .kind = TYPE_SLICE,
                    .spec.slice.element = &s8_type,
                };

                Type u8_type = {.kind = TYPE_U8};
                Type u8_slice_type = {
                    .kind = TYPE_SLICE,
                    .spec.slice.element = &u8_type,
                };

                Type string_type = {.kind = TYPE_STRING};
                if (type_eq_without_distinct(*to_type, string_type) &&      //
                    (type_eq_without_distinct(*from_type, s8_slice_type) || //
                     type_eq_without_distinct(*from_type, u8_slice_type)))  //
                {
                    same = true;
                } else if (
                    type_eq_without_distinct(*from_type, string_type) &&  //
                    (type_eq_without_distinct(*to_type, s8_slice_type) || //
                     type_eq_without_distinct(*to_type, u8_slice_type)))  //
                {
                    same = true;
                } else if (
                    type_eq_without_distinct(*to_type, string_type) &&                     //
                    (from_type->ref == 0 &&                                                //
                     type_kind_eq(*from_type, TYPE_ARRAY) &&                               //
                     (type_eq_without_distinct(*from_type->spec.array.element, s8_type) || //
                      type_eq_without_distinct(*from_type->spec.array.element, u8_type)))  //
                ) {
                    call->type_cast = TYPE_CAST_ARRAY_TO_SLICE;
                } else {
                    error_node(EK_ERROR, call->fn_source, "Cannot cast to %s", type_to_cstr(*to_type));
                    exit(c, 1);
                }
            }

            if (!call->type_cast) {
                if (!same) {
                    if (to_any) {
                        // Pass
                    } else if (to_trait) {
                        finalize_untyped_type(c, from);
                        call->type_cast_trait_impl =
                            check_type_satisfies_trait(c, *from_type, to_type->spec.trait, from, -1);
                    } else if (to_union) {
                        finalize_untyped_type(c, from);
                        call->type_cast_union_index = get_union_type_index(c, from, *to_type);
                    } else if (type_eq_without_distinct(*to_type, c->type_info_pointer_type) && from_type->is_meta) {
                        from->emit_type_info = arena_clone(&default_arena, &from->type, sizeof(from->type));
                        from->emit_type_info->is_meta = false;
                        from->type = c->type_info_pointer_type;
                        same = true;
                    } else if (
                        (!to_type->is_meta && to_type->ref == 1 &&                  //
                         (to_type->kind == TYPE_S8 || to_type->kind == TYPE_U8)) && //
                        from->kind == NODE_ATOM &&                                  //
                        from->token.kind == TOKEN_STRING)                           //
                    {
                        same = true;
                        from->type = *to_type;
                    } else if (type_is_scalar(*to_type)) {
                        type_assert_scalar(c, from);

                        bool ok = true;
                        if (type_kind_eq(*from_type, TYPE_FN) && !from_type->ref) {
                            // fn -> rawptr
                            ok = type_eq(*to_type, (Type) {.kind = TYPE_RAWPTR});
                        } else if (type_kind_eq(*to_type, TYPE_FN) && !to_type->ref) {
                            // rawptr -> fn
                            ok = type_eq(*from_type, (Type) {.kind = TYPE_RAWPTR});
                        } else if (!type_is_pointer(*from_type) && type_is_pointer(*to_type)) {
                            // s64/u64 -> ptr
                            ok = type_kind_eq(*from_type, TYPE_S64) || type_kind_eq(*from_type, TYPE_U64) ||
                                 type_kind_eq(*from_type, TYPE_INT);
                        } else if (type_is_pointer(*from_type) && !type_is_pointer(*to_type)) {
                            // ptr -> s64/u64
                            ok = type_kind_eq(*to_type, TYPE_S64) || type_kind_eq(*to_type, TYPE_U64) ||
                                 type_kind_eq(*to_type, TYPE_INT);
                        } else if (!type_is_float(*from_type) && type_is_float(*to_type)) {
                            // integer -> float
                            ok = type_is_integer(*from_type);
                        } else if (type_is_float(*from_type) && !type_is_float(*to_type)) {
                            // float -> integer
                            ok = type_is_integer(*to_type);
                            if (ok && type_kind_eq(*from_type, TYPE_FLOAT)) {
                                call->type_cast = TYPE_CAST_NORMAL;

                                // This is guaranted to be a constant expression, since we are casting from 'float'
                                eval_const_expr(c, n, false, true);
                            }
                        } else if (type_kind_eq(*from_type, TYPE_FLOAT) && type_is_float(*to_type)) {
                            // untyped float -> float
                            ok = try_auto_cast_untyped(c, from, n->type);
                            same = true;
                        } else if (
                            type_kind_eq(*from_type, TYPE_INT) &&
                            (type_is_integer(*to_type) || type_kind_eq(*to_type, TYPE_ENUM))) //
                        {
                            ok = try_auto_cast_untyped(c, from, n->type);
                            same = true;
                        }

                        if (!ok) {
                            error_node(
                                EK_ERROR,
                                (Node *) call,
                                "Cannot cast %s to %s",
                                type_to_cstr(*from_type),
                                type_to_cstr(*to_type));
                            exit(c, 1);
                        }
                    } else {
                        unreachable();
                    }
                }

                if (same) {
                    call->type_cast = TYPE_CAST_NOP;
                } else if (type_eq(*to_type, (Type) {.kind = TYPE_BOOL})) {
                    call->type_cast = TYPE_CAST_TO_BOOL;
                } else if (to_trait) {
                    call->type_cast = TYPE_CAST_TO_TRAIT;
                } else if (to_union) {
                    call->type_cast = TYPE_CAST_TO_UNION;
                } else {
                    call->type_cast = TYPE_CAST_NORMAL;
                }
            }
        }
    } else {
        if (!type_kind_eq(*fn_type, TYPE_FN)) {
            error_node(EK_ERROR, call->fn_source, "Cannot call %s", type_to_cstr(*fn_type));
            exit(c, 1);
        }

        if (fn_type->ref) {
            error_node(
                EK_ERROR, call->fn_source, "Cannot call %s without deferencing it first", type_to_cstr(*fn_type));
            exit(c, 1);
        }

        Call_Checker cc = {0};
        cc.expr = (Node *) call;
        cc.fn = call->fn;
        cc.fn_source = call->fn_source;
        cc.args = call->args;
        cc.end = call->end;

        if (call->fn->kind == NODE_MEMBER) {
            Node_Member *member = (Node_Member *) call->fn;
            cc.is_trait = member->is_trait;
            cc.is_method = member->method != NULL && !member->lhs->type.is_meta;
            if (cc.is_method || cc.is_trait) {
                cc.receiver = member->lhs;
            }
        }

        check_call_arguments(c, &cc, true);
        call->args = cc.args;
        call->args_count = cc.args_count;
        call->is_typed_variadics_direct = cc.is_typed_variadics_direct;
        call->typed_variadics_count = cc.typed_variadics_count;

        if (cc.is_method) {
            if (cc.is_polymorph) {
                Node_Member *member = (Node_Member *) call->fn;
                assert(cc.fn->kind == NODE_FN);
                member->method = (Node_Fn *) cc.fn;
            }
        } else {
            call->fn = cc.fn;
        }

        fn_type = &call->fn->type;

        n->type = *fn_type->spec.fn->return_type;
        if (!n->is_stmt && type_kind_eq(n->type, TYPE_VOID)) {
            error_node(EK_ERROR, n, "This call cannot be used as a value as it does not return anything");
            exit(c, 1);
        }
    }
}

void check_expr_index(Compiler *c, Node_Index *index, Ref_Kind ref, bool *is_ref_valid) {
    Node *n = (Node *) index;
    check_expr(c, index->lhs, ref);
    check_that_type_is_known(c, index->lhs);

    *is_ref_valid = true; // check_node() has already determined that the reference is valid
    index->is_assign = ref == REF_ASSIGN || ref == REF_ASSIGN_MEMBER;
    if (index->is_ranged) {
        if (index->lhs->type.is_meta) {
            error_node(EK_ERROR, index->lhs, "Cannot take slice into %s", type_to_cstr(index->lhs->type));
            exit(c, 1);
        }

        if (type_kind_eq(index->lhs->type, TYPE_ARRAY) ||         //
            type_kind_eq(index->lhs->type, TYPE_DYNAMIC_ARRAY) || //
            type_kind_eq(index->lhs->type, TYPE_SLICE) ||         //
            type_kind_eq(index->lhs->type, TYPE_STRING))          //
        {
            // The beginning can be inferred to be the beginning of the slice
            if (index->a) {
                check_expr(c, index->a, REF_NONE);
                type_assert_numeric(c, index->a, false, false);
            }

            // The ending can be inferred to be the ending of the slice
            if (index->b) {
                check_expr(c, index->b, REF_NONE);
                type_assert_numeric(c, index->b, false, false);
            }

            n->type = type_without_ref(index->lhs->type);
            if (type_kind_eq(n->type, TYPE_ARRAY)) {
                n->type = (Type) {.kind = TYPE_SLICE, .spec.slice.element = n->type.spec.array.element};
            } else if (type_kind_eq(n->type, TYPE_DYNAMIC_ARRAY)) {
                n->type = (Type) {.kind = TYPE_SLICE, .spec.slice.element = n->type.spec.dynamic_array.element};
            }
        } else {
            index->overload = get_operator_overload(c, OPERATOR_SLICE, index->lhs, n, n->module).fn;
            assert(index->overload->node.type.kind == TYPE_FN);
            const Type_Fn *fn_spec = index->overload->node.type.spec.fn;
            check_whether_receiver_can_be_passed(c, n, index->lhs, fn_spec, "operator method");

            if (index->a) {
                check_expr(c, index->a, REF_NONE);
                type_assert(c, index->a, fn_spec->args[1].type);
            } else if (!fn_spec->args[1].has_default_value) {
                error_node(EK_ERROR, n, "Cannot infer beginning of range from %s", type_to_cstr(index->lhs->type));
                error_parts(
                    EK_ERROR,
                    fn_spec->args[1].name,
                    fn_spec->args[1].pos,
                    "The method '" SV_Fmt "' does not have a default value for its beginning argument",
                    SV_Arg(OPERATOR_SLICE));
                exit(c, 1);
            }

            if (index->b) {
                check_expr(c, index->b, REF_NONE);
                type_assert(c, index->b, fn_spec->args[2].type);
            } else if (!fn_spec->args[2].has_default_value) {
                error_node(EK_ERROR, n, "Cannot infer end of range from %s", type_to_cstr(index->lhs->type));
                error_parts(
                    EK_ERROR,
                    fn_spec->args[2].name,
                    fn_spec->args[2].pos,
                    "The method '" SV_Fmt "' does not have a default value for its end argument",
                    SV_Arg(OPERATOR_SLICE));
                exit(c, 1);
            }

            n->type = *fn_spec->return_type;
        }

        *is_ref_valid = ref == REF_NONE;
    } else {
        n->is_memory = index->lhs->is_memory;
        if (type_kind_eq(index->lhs->type, TYPE_ARRAY)) {
            check_expr(c, index->a, REF_NONE);
            type_assert_numeric(c, index->a, false, false);
            n->type = *index->lhs->type.spec.array.element;
        } else if (type_kind_eq(index->lhs->type, TYPE_DYNAMIC_ARRAY)) {
            check_expr(c, index->a, REF_NONE);
            type_assert_numeric(c, index->a, false, false);
            n->type = *index->lhs->type.spec.dynamic_array.element;
        } else if (type_kind_eq(index->lhs->type, TYPE_SLICE)) {
            check_expr(c, index->a, REF_NONE);
            type_assert_numeric(c, index->a, false, false);
            n->type = *index->lhs->type.spec.slice.element;
        } else if (type_kind_eq(index->lhs->type, TYPE_STRING)) {
            check_expr(c, index->a, REF_NONE);
            type_assert_numeric(c, index->a, false, false);
            n->type = (Type) {.kind = TYPE_U8};
        } else {
            index->overload = get_operator_overload(c, OPERATOR_INDEX, index->lhs, n, n->module).fn;

            assert(index->overload->node.type.kind == TYPE_FN);
            const Type_Fn *fn_spec = index->overload->node.type.spec.fn;
            check_whether_receiver_can_be_passed(c, n, index->lhs, fn_spec, "operator method");

            check_expr(c, index->a, REF_NONE);
            type_assert(c, index->a, fn_spec->args[1].type);

            n->type = *fn_spec->return_type;
            type_change_ref(&n->type, -1);
        }
    }
}

void check_expr_indexable(Compiler *c, Node_Indexable *indexable, Ref_Kind ref, bool *is_ref_valid) {
    Node *n = (Node *) indexable;

    bool   has_count = true;
    size_t array_count = 0;
    if (indexable->count) {
        check_expr(c, indexable->count, REF_NONE);

        Const_Value count_value = {0};
        if (indexable->count->kind == NODE_POLYMORPH) {
            Node_Polymorph *polymorph = (Node_Polymorph *) indexable->count;
            if (polymorph->is_monomorphized) {
                count_value = polymorph->monomorphization_value;
            } else {
                has_count = false;
            }
        } else {
            type_assert_numeric(c, indexable->count, false, false);
            count_value = eval_const_expr(c, indexable->count, false, false);
        }

        if (has_count) {
            if (count_value.kind == CONST_VALUE_INT) {
                check_int_limit_ex(c, indexable->count, count_value.as.integer, true, "array capacity");
                array_count = count_value.as.integer.low;
            } else {
                assert(count_value.kind == CONST_VALUE_POLYMORPH);
            }
        }
        check_expr(c, indexable->element, REF_NONE);
    } else {
        check_expr(c, indexable->element, REF_SLICE);
    }
    type_assert_type(c, indexable->element);

    Type *element_type = &indexable->element->type;
    element_type->is_meta = false;
    if (indexable->count) {
        Type_Array spec = {0};
        spec.element = element_type;
        spec.count = array_count;
        if (!has_count) {
            assert(indexable->count->kind == NODE_POLYMORPH);
            spec.count_polymorph = (Node_Polymorph *) indexable->count;
            spec.count_polymorph->is_type = false;
        }

        n->type = (Type) {.kind = TYPE_ARRAY, .is_meta = true, .spec.array = spec};
    } else if (indexable->is_dynamic) {
        n->type = (Type) {
            .kind = TYPE_DYNAMIC_ARRAY,
            .is_meta = true,
            .spec.dynamic_array.element = element_type,
        };
    } else {
        n->type = (Type) {
            .kind = TYPE_SLICE,
            .is_meta = true,
            .spec.slice.element = element_type,
        };
    }

    *is_ref_valid = ref == REF_ADDR || ref == REF_ADDR_MEMBER;
}

void check_expr_if(Compiler *c, Node_If *iff) {
    Node *n = (Node *) iff;
    check_expr(c, iff->condition, REF_NONE);
    type_assert(c, iff->condition, (Type) {.kind = TYPE_BOOL});
    if (iff->is_compile_time) {
        Const_Value condition = eval_const_expr(c, iff->condition, false, false);
        unwrap_const_value_polymorph(&condition);
        assert(condition.kind == CONST_VALUE_INT);

        iff->compile_time_real = int128_is_zero(condition.as.integer) ? iff->antecedence : iff->consequence;
        check_expr(c, iff->compile_time_real, REF_NONE);
        if (type_kind_eq(iff->compile_time_real->type, TYPE_GROUP)) {
            error_node(
                EK_ERROR,
                iff->compile_time_real,
                "A conditional expression can only result in a single value, got %zu instead",
                iff->compile_time_real->type.spec.group.count);
            afprintf(
                stderr,
                ANSI_COLOR_YELLOW | ANSI_BOLD,
                "    The type is %s\n\n",
                type_to_cstr(iff->compile_time_real->type));
            exit(c, 1);
        }
        n->type = iff->compile_time_real->type;
    } else {
        check_expr(c, iff->consequence, REF_NONE);
        if (type_kind_eq(iff->consequence->type, TYPE_GROUP)) {
            error_node(
                EK_ERROR,
                iff->consequence,
                "A conditional expression can only result in a single value, got %zu instead",
                iff->consequence->type.spec.group.count);
            afprintf(
                stderr, ANSI_COLOR_YELLOW | ANSI_BOLD, "    The type is %s\n\n", type_to_cstr(iff->consequence->type));
            exit(c, 1);
        }

        check_expr(c, iff->antecedence, REF_NONE);
        n->type = type_assert_node(c, iff->antecedence, iff->consequence);
        if (n->type.is_meta) {
            try_auto_cast_type_to_rtti(c, iff->consequence, c->type_info_pointer_type);
            try_auto_cast_type_to_rtti(c, iff->antecedence, c->type_info_pointer_type);
            n->type = iff->consequence->type;
        }
    }
}

static_assert(COUNT_NODES == 35, "");
void check_expr(Compiler *c, Node *n, Ref_Kind ref) {
    if (!n) {
        return;
    }
    bool is_ref_valid = false;

    da_push(&c->partial_stack, n);
    switch (n->kind) {
    case NODE_ATOM:
        check_expr_atom(c, (Node_Atom *) n, ref, &is_ref_valid);
        break;

    case NODE_EMBED: {
        Node_Embed *embed = (Node_Embed *) n;
        if (!embed->read && !parser_embed(c->parser, embed)) {
            error_node(EK_ERROR, n, "Could not read file '" SV_Fmt "'", SV_Arg(embed->path.as.string));
            exit(c, 1);
        }
        n->type = c->u8_slice_type;
    } break;

    case NODE_GROUP:
        check_expr_group(c, (Node_Group *) n, ref, &is_ref_valid);
        break;

    case NODE_THROW:
        check_expr_throw(c, (Node_Throw *) n);
        break;

    case NODE_UNARY:
        check_expr_unary(c, (Node_Unary *) n, &is_ref_valid);
        break;

    case NODE_BINARY:
        check_expr_binary(c, (Node_Binary *) n, true);
        break;

    case NODE_MEMBER:
        check_expr_member(c, (Node_Member *) n, ref, &is_ref_valid);
        break;

    case NODE_IMPORT: {
        Node_Import *import = (Node_Import *) n;
        make_sure_import_is_ready(c, import);
        n->type = (Type) {.kind = TYPE_MODULE, .spec.module = import->module};
    } break;

    case NODE_DISTINCT: {
        Node_Distinct *distinct = (Node_Distinct *) n;
        if (!distinct->defined_as) {
            error_node(EK_ERROR, n, "A distinct type must be defined as a constant before it can be used");
            exit(c, 1);
        }

        check_expr(c, distinct->value, REF_NONE);
        type_assert_type(c, distinct->value);
        n->type = distinct->value->type;
        n->type.distinct = distinct->defined_as;
    } break;

    case NODE_POLYMORPH:
        // Pass
        break;

    case NODE_INTERPOLATION: {
        Node_Interpolation *interpolation = (Node_Interpolation *) n;
        ll_foreach(it, &interpolation->children) {
            check_expr(c, it, REF_NONE);
            if (type_kind_eq(it->type, TYPE_GROUP)) {
                error_node(
                    EK_ERROR,
                    it,
                    "Cannot have grouped expressions inside an interpolated string. The type of this is %s",
                    type_to_cstr(it->type));
                exit(c, 1);
            }
            type_assert(c, it, c->format_type);
            interpolation->children_count++;
        }
        n->type = c->interpolation_type;
    } break;

    case NODE_FN:
        check_fn(c, (Node_Fn *) n, ref, &is_ref_valid, false, false);
        break;

    case NODE_MAP:
        check_expr_map(c, (Node_Map *) n, ref, &is_ref_valid);
        break;

    case NODE_ENUM:
        check_expr_enum(c, (Node_Enum *) n);
        break;

    case NODE_TRAIT:
        check_expr_trait(c, (Node_Trait *) n);
        break;

    case NODE_UNION:
        check_expr_union(c, (Node_Union *) n);
        break;

    case NODE_STRUCT:
        check_expr_struct(c, (Node_Struct *) n);
        break;

    case NODE_COMPOUND: {
        Node_Compound *compound = (Node_Compound *) n;
        if (compound->lhs) {
            check_expr(c, compound->lhs, REF_NONE);
            type_assert_type(c, compound->lhs);
            n->type = type_without_meta(compound->lhs->type);
        } else {
            n->type = (Type) {.kind = TYPE_UNKNOWN_COMPOUND};
        }

        check_expr_compound(c, compound);
        is_ref_valid = ref == REF_ADDR || ref == REF_ADDR_MEMBER;
        n->is_memory = true;
    } break;

    case NODE_CALL:
        check_expr_call(c, (Node_Call *) n);
        break;

    case NODE_RANGE: {
        Node_Range *range = (Node_Range *) n;
        check_expr(c, range->a, REF_NONE);

        if (range->b) {
            type_assert_numeric(c, range->a, false, false);
            check_expr(c, range->b, REF_NONE);
        }

        Type      *a_type = &range->a->type;
        const bool is_array = type_kind_eq(*a_type, TYPE_ARRAY);
        const bool is_dynamic_array = type_kind_eq(*a_type, TYPE_DYNAMIC_ARRAY);
        const bool is_slice = type_kind_eq(*a_type, TYPE_SLICE);
        if (is_array || is_dynamic_array || is_slice) {
            if (a_type->ref > 1) {
                error_node(
                    EK_ERROR,
                    range->a,
                    "Too many layers of indirection in iteration. The type is %s",
                    type_to_cstr(*a_type));
                exit(c, 1);
            }

            Type_Group group = {0};
            group.count = 2;
            group.data = arena_alloc(&default_arena, group.count * sizeof(*group.data));
            group.data[0] = (Type) {.kind = TYPE_S64};
            if (is_array) {
                group.data[1] = *a_type->spec.array.element;
            } else if (is_dynamic_array) {
                group.data[1] = *a_type->spec.dynamic_array.element;
            } else if (is_slice) {
                group.data[1] = *a_type->spec.slice.element;
            } else {
                unreachable();
            }

            if (a_type->ref) {
                type_change_ref(&group.data[1], +1);
            }

            n->type = (Type) {.kind = TYPE_GROUP, .spec.group = group};
        } else if (type_is_integer(*a_type)) {
            if (range->b) {
                type_assert_node(c, range->b, range->a);
            }

            n->type = *a_type;
            range->is_integer = true;
        } else {
            range->overload = get_operator_overload(c, OPERATOR_RANGE, range->a, range->a, n->module).fn;

            assert(type_kind_eq(range->overload->node.type, TYPE_FN));
            const Type_Fn *fn_spec = range->overload->node.type.spec.fn;

            assert(fn_spec->args_count > 1);
            Type receiver = fn_spec->args[0].type;
            if (range->overload->reference_directives.head) {
                if (range->a->type.ref + 1 == receiver.ref) {
                    type_change_ref(&receiver, -1);
                    range->overload_deref = true;
                }
            }

            if (!type_eq(range->a->type, receiver)) {
                error_node_begin(EK_ERROR, range->a);
                fprintf(
                    stderr,
                    "Iteration is defined for %s, not %s",
                    type_to_cstr(receiver),
                    type_to_cstr(range->a->type));

                if (type_eq(type_without_ref(range->a->type), type_without_ref(receiver))) {
                    fprintf(
                        stderr,
                        ". Perhaps try %s?",
                        receiver.ref > range->a->type.ref ? "referencing" : "dereferencing");
                }
                error_finalize();
                exit(c, 1);
            }

            n->type = *fn_spec->return_type;
            assert(type_kind_eq(n->type, TYPE_GROUP));

            Type_Group *group = &n->type.spec.group;
            group->count--; // Don't include the 'bool'

            if (range->overload_deref) {
                group->data = arena_clone(&default_arena, group->data, group->count * sizeof(*group->data));
                ll_foreach(it, &range->overload->reference_directives) {
                    type_change_ref(&group->data[it->token.as.integer], -1);
                }
            }
        }
    } break;

    case NODE_INDEX:
        check_expr_index(c, (Node_Index *) n, ref, &is_ref_valid);
        break;

    case NODE_INDEXABLE:
        check_expr_indexable(c, (Node_Indexable *) n, ref, &is_ref_valid);
        break;

    case NODE_IF:
        check_expr_if(c, (Node_If *) n);
        break;

    default:
        unreachable();
    }
    c->partial_stack.count--;

    if (!is_ref_valid) {
        switch (ref) {
        case REF_NONE:
        case REF_SLICE:
            // OK
            break;

        case REF_ADDR:
        case REF_ADDR_MEMBER:
            if (!n->type.is_meta) {
                error_node(EK_ERROR, n, "Cannot take reference to value not in memory");
                exit(c, 1);
            }
            break;

        case REF_ASSIGN:
        case REF_ASSIGN_MEMBER:
            error_node(EK_ERROR, n, "Cannot assign to value not in memory");
            exit(c, 1);
            break;
        }
    }

    if (node_is_runtime_polymorphic_expression(n) && !n->is_called) {
        if (ref == REF_ADDR || ref == REF_ADDR_MEMBER) {
            return;
        }

        if (type_kind_eq(n->type, TYPE_FN)) {
            Node_Fn *literal = get_function_literal(n);
            assert(literal);

            Node *literal_body_save = literal->body;
            literal->body = NULL;
            error_node(
                EK_ERROR,
                n,
                "Polymorphic %s cannot be used as runtime expressions. They must be called",
                literal->is_method ? "methods" : "functions");

            error_node(EK_NOTE, (Node *) literal, "%s defined here", literal->is_method ? "Method" : "Function");
            literal->body = literal_body_save;
        } else if (type_meta_kind_eq(n->type, TYPE_STRUCT)) {
            Node_Struct *structure = n->type.spec.structt->definition;

            const Token fields_end_save = structure->fields_end;
            structure->fields_end = structure->polymorphs_end;

            error_node(EK_ERROR, n, "Polymorphic structures cannot be used directly. They must be monomorphized first");
            afprintf(
                stderr,
                ANSI_COLOR_YELLOW | ANSI_BOLD,
                "    Call the structure like a function, providing the polymorphic parameters as arguments\n\n");
            error_node(EK_NOTE, (Node *) structure, "Structure defined here");

            structure->fields_end = fields_end_save;
        } else {
            unreachable();
        }
        exit(c, 1);
    }
}

void check_fn(
    Compiler *c,
    Node_Fn  *fn,
    Ref_Kind  ref,
    bool     *is_ref_valid,
    bool      only_check_polymorphic_parameters,
    bool      only_check_signature) //
{
    if (fn->checked_signature && (only_check_signature || only_check_polymorphic_parameters)) {
        return;
    }

    if (fn->reference_directives.head) {
        if (!fn->is_method || !fn->defined_as || !sv_eq(fn->defined_as->node.token.sv, OPERATOR_RANGE)) {
            const Token token = fn->reference_directives.head->token;
            error_token(
                EK_ERROR,
                token,
                "The directive %s can only be applied to return values of an iterator overload",
                token_kind_to_cstr(token.kind));
            exit(c, 1);
        }
    }

    Node *n = (Node *) fn;

    Context_Fn      *context_fn_save = c->context.fn;
    Context_Replace *context_replace_save = c->context.replace;

    Context_Fn context = {0};
    context.fn = fn;

    for (Context_Fn *f = c->context.fn; f; f = f->outer) {
        if (f->fn == fn->outer_fn) {
            context.outer = f;
            break;
        }
    }

    if (fn->checked_signature) {
        c->context.replace = fn->context_replace;
    }
    context_push_fn(&c->context, &context);

    Type_Fn *fn_spec = n->type.spec.fn;
    if (!fn_spec) {
        fn_spec = arena_alloc(&default_arena, sizeof(*fn_spec));
        fn_spec->polymorphs = arena_alloc(&default_arena, fn->polymorphs.count * sizeof(*fn_spec->polymorphs));
        fn_spec->is_noreturn = fn->is_noreturn;

        ll_foreach(it, &fn->polymorphs) {
            assert(!it->is_monomorphized);
            Node_Atom *previous = context_find_define_in_fn(&c->context, c->context.fn, it->name->node.token.sv);
            if (previous) {
                error_redefinition(c, (Node *) it->name, &previous->node.token.pos);
            }
            context_push_define(&c->context, it->name);

            it->name->node.type = (Type) {
                .kind = TYPE_POLYMORPH,
                .spec.polymorph.definition = it,
                .spec.polymorph.is_definition = true,
                .is_meta = true,
            };

            check_polymorph(c, it);
            fn_spec->polymorphs[fn_spec->polymorphs_count++] = it;
        }
    } else {
        ll_foreach(it, &fn->polymorphs) {
            context_push_define(&c->context, it->name);
        }
    }

    ll_foreach(it, &fn->monomorphs) {
        assert(it->is_monomorphized);

        if (it->is_type) {
            assert(it->monomorphization_value.kind == CONST_VALUE_TYPE);
            it->node.type = it->monomorphization_value.as.type;
            it->node.type.is_meta = true;
        } else {
            it->node.type = it->monomorphization_type;
        }

        context_push_define(&c->context, it->name);
    }

    if (only_check_polymorphic_parameters) {
        goto end;
    }

    if (fn->checked_signature) {
        ll_foreach(arg, &fn->args) {
            assert(arg->kind == NODE_DEFINE);
            Node_Define *define = (Node_Define *) arg;

            assert(define->name->kind == NODE_ATOM);
            Node_Atom *it = (Node_Atom *) define->name;
            it->definition_spec->fn_context = c->context.fn;

            context_push_define(&c->context, it);
        }

        if (fn->defined_as) {
            fn->defined_as->definition_spec->check_status = CHECKED;
        }
    } else {
        fn_spec->args_count = fn->args_count;
        fn_spec->args_count_min = fn->args_count_min;
        if (fn->trait_method) {
            assert(fn->is_type);
            fn_spec->args_count++;
            fn_spec->args_count_min++;
        }

        fn_spec->args = arena_alloc(&default_arena, fn_spec->args_count * sizeof(*fn_spec->args));
        fn_spec->variadics_kind = fn->variadics_kind;

        size_t iota = 0;
        if (fn->trait_method) {
            assert(fn->trait_method->node.type.kind == TYPE_TRAIT);

            Type_Fn_Arg *it_arg = &fn_spec->args[iota++];
            it_arg->name = sv_from_cstr("this");
            it_arg->pos = fn->trait_method->node.type.spec.trait->definition->node.token.pos;
            it_arg->type = type_without_meta(fn->trait_method->node.type);
        }

        for (Node *arg = fn->args.head; arg; arg = arg->next) {
            assert(arg->kind == NODE_DEFINE);
            Node_Define *define = (Node_Define *) arg;

            assert(define->name->kind == NODE_ATOM);
            Node_Atom *it = (Node_Atom *) define->name;
            it->definition_spec->fn_context = c->context.fn;

            if (!sv_match(it->node.token.sv, "_")) {
                Node_Atom *previous = context_find_define_in_fn(&c->context, c->context.fn, it->node.token.sv);
                if (previous && previous != it) {
                    error_redefinition(c, (Node *) it, &previous->node.token.pos);
                }
            }

            Type_Fn_Arg *it_arg = &fn_spec->args[iota];
            it_arg->name = it->node.token.sv;
            it_arg->pos = it->node.token.pos;
            it_arg->polymorph = define->name_polymorph;

            check_stmt_define(c, define);
            if (define->has_spread) {
                fn_spec->variadics_index = iota;
                it->node.type = (Type) {
                    .kind = TYPE_SLICE,
                    .spec.slice.element = &define->type->type,
                };
            }

            const bool dont_allow_polymorphs_save = c->dont_allow_polymorphs;
            if (define->name_polymorph) {
                c->dont_allow_polymorphs = true;
                if (define->type) {
                    define->type->type.is_meta = true;
                    eval_const_expr(c, define->type, false, false);
                    define->type->type.is_meta = false;
                }
            }

            if (define->expr) {
                if (is_node_caller_location(define->expr)) {
                    it_arg->default_value_is_caller_location = true;
                } else {
                    if (define->expr->kind == NODE_ATOM && define->expr->token.kind == TOKEN_IDENT) {
                        Node_Atom *atom = (Node_Atom *) define->expr;
                        if (atom->definition && !atom->definition->definition_spec->is_const) {
                            if (atom->definition->definition_spec->is_local) {
                                if (!atom->definition->definition_spec->polymorph) {
                                    it_arg->default_value_from_arg_index = atom->definition->definition_spec->arg_index;
                                }
                            } else {
                                it_arg->is_default_value_actually_a_var = true;
                                it->definition_spec->const_value = const_value_var(atom->definition);
                            }
                        }
                    } else if (define->expr->kind == NODE_MEMBER) {
                        Node_Member *member = (Node_Member *) define->expr;
                        if (member->module_access_definition &&                           //
                            !member->module_access_definition->definition_spec->is_const) //
                        {
                            it_arg->is_default_value_actually_a_var = true;
                            it->definition_spec->const_value = const_value_var(member->module_access_definition);
                        }
                    }

                    if (!it_arg->is_default_value_actually_a_var && !it_arg->default_value_from_arg_index) {
                        it->definition_spec->const_value = eval_const_expr(c, define->expr, false, false);
                    }
                    it_arg->default_value = &it->definition_spec->const_value;
                }
                it_arg->has_default_value = true;
            }
            c->dont_allow_polymorphs = dont_allow_polymorphs_save;

            it_arg->type = it->node.type;
            iota += define->count;
        }

        if (fn->returns.head) {
            fn_spec->returns = arena_alloc(&default_arena, fn->returns_count * sizeof(*fn_spec->returns));

            size_t iota = 0;
            Node  *reference_directive = fn->reference_directives.head;
            ll_foreach(it, &fn->returns) {
                check_expr(c, it, REF_NONE);
                type_assert_type(c, it);

                if (reference_directive && reference_directive->token.as.integer == iota) {
                    type_change_ref(&it->type, +1);
                    reference_directive = reference_directive->next;
                }
                fn_spec->returns[iota++] = type_without_meta(it->type);
            }
        }
        fn_spec->returns_count = fn->returns_count;

        Type return_type = {0};
        if (fn_spec->returns_count == 0) {
            return_type.kind = TYPE_VOID;
        } else if (fn_spec->returns_count == 1) {
            return_type = *fn_spec->returns;
        } else {
            return_type.kind = TYPE_GROUP;
            return_type.spec.group.data = fn_spec->returns;
            return_type.spec.group.count = fn_spec->returns_count;
        }
        fn_spec->return_type = arena_clone(&default_arena, &return_type, sizeof(return_type));

        n->type = (Type) {.kind = TYPE_FN, .spec.fn = fn_spec};

        if (fn->defined_as && type_kind_eq(fn->defined_as->node.type, TYPE_VOID) && !only_check_signature) {
            // The body of a function is irrelevant for outer expressions
            fn->defined_as->node.type = n->type;
            fn->defined_as->definition_spec->check_status = CHECKED;

            fn->defined_as->definition_spec->const_value = const_value_fn(fn);
            fn->defined_as->definition_spec->is_const_value_evaluated = true;
        }
    }

    if (fn->is_method) {
        if (!fn->defined_as) {
            Node_Define *define = (Node_Define *) fn->args.head;
            assert(define);

            error_node(EK_ERROR, (Node *) fn, "Anonymous function cannot be a method");
            error_node(EK_NOTE, define->name, "This argument is taken to be the receiver");
            exit(c, 1);
        }

        if (!fn->polymorphs.count) {
            const SV name = fn->defined_as->node.token.sv;
            if (type_kind_eq(fn_spec->args[0].type, TYPE_TRAIT)) {
                Type_Fn *expected_spec = fn->default_trait_method->type.spec.fn;

                bool ok = true;
                if (fn_spec->is_noreturn != expected_spec->is_noreturn) {
                    ok = false;
                    goto finally;
                }

                if (expected_spec->args_count != fn_spec->args_count) {
                    ok = false;
                    goto finally;
                }

                for (size_t j = 0; j < fn_spec->args_count; j++) {
                    if (j == 0) {
                        continue;
                    }

                    if (!type_eq(fn_spec->args[j].type, expected_spec->args[j].type)) {
                        ok = false;
                        goto finally;
                    }
                }

                if (!type_eq(*fn_spec->return_type, *expected_spec->return_type)) {
                    ok = false;
                    goto finally;
                }

            finally:
                if (!ok) {
                    fn->body = NULL;
                    error_node(
                        EK_NOTE,
                        (Node *) fn,
                        "The default trait method '" SV_Fmt "' has wrong signature",
                        SV_Arg(name));
                    afprintf(
                        stderr,
                        ANSI_COLOR_YELLOW | ANSI_BOLD,
                        "    Expected: %s\n"
                        "    Actual:   %s\n\n",
                        type_to_cstr_raw((Type) {.kind = TYPE_FN, .spec.fn = expected_spec}),
                        type_to_cstr_raw(fn->node.type));
                    exit(c, 1);
                }
            } else if (
                sv_eq(name, OPERATOR_ADD) ||  //
                sv_eq(name, OPERATOR_SUB) ||  //
                sv_eq(name, OPERATOR_MUL) ||  //
                sv_eq(name, OPERATOR_DIV) ||  //
                sv_eq(name, OPERATOR_MOD) ||  //
                sv_eq(name, OPERATOR_SHL) ||  //
                sv_eq(name, OPERATOR_SHR) ||  //
                sv_eq(name, OPERATOR_BOR) ||  //
                sv_eq(name, OPERATOR_BAND) || //
                sv_eq(name, OPERATOR_BXOR) || //
                sv_eq(name, OPERATOR_BNOT))   //
            {
                check_signature_of_arithmetic_operator(c, fn, fn_spec);
            } else if (sv_eq(name, OPERATOR_CMP)) {
                check_signature_of_binary_comparison_operator(c, fn, fn_spec);
                fn->is_compare_operator_complete = type_eq(*fn_spec->return_type, c->ordering_type);

                if (!c->map_operators.hasheq) {
                    c->map_operators.hasheq = ht_hasheq_type;
                }

                const Type    receiver = fn_spec->args[0].type;
                Map_Operator *previous = ht_get(&c->map_operators, receiver);
                if (previous) {
                    previous->compare = fn;
                } else {
                    ht_set(&c->map_operators, receiver, (Map_Operator) {.compare = fn});
                }
            } else if (sv_eq(name, OPERATOR_INDEX)) {
                check_signature_of_index_operator(c, fn, fn_spec);
            } else if (sv_eq(name, OPERATOR_SLICE)) {
                check_signature_of_slice_operator(c, fn, fn_spec);
            } else if (sv_eq(name, OPERATOR_RANGE)) {
                check_signature_of_range_operator(c, fn, fn_spec);
            } else if (sv_eq(name, SV_Lit("format")) && fn->is_hook) {
                check_signature_of_custom_formatter(c, fn, fn_spec);
            } else if (sv_eq(name, SV_Lit("hash")) && fn->is_hook) {
                check_signature_of_custom_hasher(c, fn, fn_spec);
            }
        }
    }
    fn->checked_signature = true;

    if (fn->is_type) {
        n->type.is_meta = true;
        if (is_ref_valid) {
            *is_ref_valid = ref == REF_ADDR || ref == REF_ADDR_MEMBER;
        }
    } else if (fn->body && !fn->polymorphs.count && !only_check_signature) {
        check_stmt(c, fn->body);
        if ((fn_spec->is_noreturn || fn_spec->returns_count) && !always_returns(fn->body)) {
            assert(fn->body->kind == NODE_BLOCK);
            Node_Block *block = (Node_Block *) fn->body;
            if (fn_spec->is_noreturn) {
                error_token(EK_ERROR, block->end, "This function is said to not return, but control flow reaches here");
            } else {
                error_token(EK_ERROR, block->end, "Expected to return %s", type_to_cstr(*fn_spec->return_type));
            }
            exit(c, 1);
        }
    }

    if (!only_check_signature || !fn->body) {
        fn->checked_fully = true;
    }

end:
    context_restore_fn(&c->context, context_fn_save);
    c->context.replace = context_replace_save;
}
