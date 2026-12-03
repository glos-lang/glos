#include "../error.h"
#include "checker.h"
#include <math.h>

// n    -> Final type (trait)
// type -> Original type
Const_Value const_value_to_trait(Node *n, Type *type, Type_Trait_Impl *impl, Const_Value value) {
    Const_Value_Trait trait = {0};
    assert(n->type.kind == TYPE_TRAIT);
    trait.impl = impl;
    trait.data = arena_clone(&default_arena, &value, sizeof(value));
    trait.type = type;
    return const_value_trait(trait);
}

Const_Value const_value_to_union(Type union_type, size_t union_index, Const_Value value) {
    Const_Value_Union unionn = {0};
    assert(union_type.kind == TYPE_UNION);
    unionn.spec = union_type.spec.unionn;
    unionn.index = union_index;
    unionn.real = arena_clone(&default_arena, &value, sizeof(value));
    return const_value_union(unionn);
}

static Const_Value eval_const_binary_equality(Compiler *c, Node_Binary *binary, bool casting_untyped) {
    Const_Value lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
    Const_Value rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
    unwrap_const_value_polymorph(&lhs);
    unwrap_const_value_polymorph(&rhs);

    if (binary->trait_check) {
        Const_Value trait;
        Const_Value type;
        if (binary->trait_check == binary->lhs) {
            trait = lhs;
            type = rhs;
        } else {
            trait = rhs;
            type = lhs;
        }
        assert(trait.kind == CONST_VALUE_TRAIT);

        if (type.kind == CONST_VALUE_INT && int128_is_zero(type.as.integer)) {
            return const_value_u64(!trait.as.trait.type);
        }

        assert(type.kind == CONST_VALUE_TYPE);
        if (!trait.as.trait.type) {
            return const_value_u64(false);
        }

        return const_value_u64(type_eq(*trait.as.trait.type, type_without_meta(type.as.type)));
    }

    if (binary->union_check) {
        Const_Value unionn;
        Const_Value variant;
        if (binary->union_check == binary->lhs) {
            unionn = lhs;
            variant = rhs;
        } else {
            unionn = rhs;
            variant = lhs;
        }
        assert(unionn.kind == CONST_VALUE_UNION);

        if (variant.kind == CONST_VALUE_INT && int128_is_zero(variant.as.integer)) {
            return const_value_u64(unionn.as.unionn.index == 0);
        }

        assert(variant.kind == CONST_VALUE_TYPE);
        if (unionn.as.unionn.index == 0) {
            return const_value_u64(false);
        }

        return const_value_u64(type_eq(
            unionn.as.unionn.spec->variants[unionn.as.unionn.index - 1].type, type_without_meta(variant.as.type)));
    }

    if (type_is_vector(binary->lhs->type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] = const_value_u64(const_value_eq(lhs.as.vector.data[i], rhs.as.vector.data[i]));
        }

        lhs.as.vector.element_type = binary->node.type.spec.vector.element;
        return lhs;
    }

    return const_value_u64(const_value_eq(lhs, rhs));
}

Const_Value const_value_of_var(Node_Atom *var) {
    if (!var->definition_spec->is_const_value_evaluated) {
        var->definition_spec->const_value = default_const_value(var->node.type);
        var->definition_spec->is_const_value_evaluated = true;
    }

    return var->definition_spec->const_value;
}

Const_Value eval_const_expr_atom(Compiler *c, Node_Atom *atom, bool ref, bool casting_untyped) {
    Node *n = (Node *) atom;

    static_assert(COUNT_TOKENS == 96, "");
    switch (n->token.kind) {
    case TOKEN_INT:
    case TOKEN_BOOL:
    case TOKEN_CHAR:
        return const_value_u64(n->token.as.integer);

    case TOKEN_NULL:
        return const_value_u64(0);

    case TOKEN_FLOAT:
        return const_value_float(type_kind_eq(n->type, TYPE_F32) ? n->token.as.f32 : n->token.as.f64);

    case TOKEN_IDENT:
        if (atom->definition && atom->definition->polymorph) {
            Node_Polymorph *polymorph = atom->definition->polymorph;
            if (polymorph->is_monomorphized) {
                return polymorph->monomorphization_value;
            }

            if (c->dont_allow_polymorphs) {
                error_node(
                    EK_ERROR,
                    n,
                    "Cannot use polymorphic parameters in a constant expression before they are monomorphized");
                error_node(EK_NOTE, (Node *) polymorph, "Here is the polymorphic parameter being used");
                exit(c, 1);
            }

            return eval_const_expr(c, (Node *) polymorph, false, casting_untyped);
        }

        if (n->type.is_meta) {
            return const_value_type(n->type);
        }

        if (!atom->definition) {
            // The only reason why it reached this point
            assert(c->dont_allow_polymorphs);
            return const_value_u64(0);
        }

        if (!atom->definition->definition_spec->is_const) {
            if (atom->definition->definition_spec->is_local && !atom->definition->definition_spec->static_var_fn) {
                error_node(EK_ERROR, n, "Cannot use local variables in a constant expression");
                error_node(EK_NOTE, (Node *) atom->definition, "Here is the variable being used");
                exit(c, 1);
            }

            if (ref) {
                return const_value_var(atom->definition);
            }

            return const_value_of_var(atom->definition);
        }

        assert(!ref);
        return atom->definition->definition_spec->const_value;

    case TOKEN_STRING:
        if (n->type.ref) {
            error_node(
                EK_ERROR,
                n,
                "Cannot access pointers in constant expressions. (This string literal is auto casted to %s)",
                type_to_cstr(n->type));
            exit(c, 1);
        }
        return const_value_string(n->token.as.string);

    case TOKEN_ISTRING:
        return const_value_string(n->token.as.string);

    case TOKEN_DIRECTIVE_LOCATION: {
        Const_Value_Struct structure = {0};
        assert(type_kind_eq(c->source_code_location_type, TYPE_STRUCT));
        structure.spec = c->source_code_location_type.spec.structt;

        assert(structure.spec->fields_count == 3);
        structure.fields = arena_alloc(&default_arena, 3 * sizeof(*structure.fields));

        structure.fields[0] = const_value_string(sv_from_cstr(n->token.pos.path));
        structure.fields[1] = const_value_u64(n->token.pos.row + 1);
        structure.fields[2] = const_value_u64(n->token.pos.col + 1);
        return const_value_struct(structure);
    }

    case TOKEN_DIRECTIVE_MAIN:
        return const_value_fn(get_main(c));

    case TOKEN_DIRECTIVE_PLATFORM:
        return get_platform(c, NULL);

    default:
        unreachable();
    }
}

static Const_Value const_value_neg(Type type, Const_Value value) {
    if (type_is_vector(type)) {
        value.as.vector.data =
            arena_clone(&default_arena, value.as.vector.data, value.as.vector.count * sizeof(*value.as.vector.data));

        for (size_t i = 0; i < value.as.vector.count; i++) {
            value.as.vector.data[i] = const_value_neg(*value.as.vector.element_type, value.as.vector.data[i]);
        }
        return value;
    }

    if (type_is_float(type, false)) {
        value.as.real = -value.as.real;
        return value;
    }

    return const_value_int(int128_neg(value.as.integer));
}

static Const_Value const_value_bnot(Type type, Const_Value value) {
    if (type_is_vector(type)) {
        value.as.vector.data =
            arena_clone(&default_arena, value.as.vector.data, value.as.vector.count * sizeof(*value.as.vector.data));

        for (size_t i = 0; i < value.as.vector.count; i++) {
            value.as.vector.data[i] = const_value_bnot(*value.as.vector.element_type, value.as.vector.data[i]);
        }
        return value;
    }

    return const_value_int(int128_not(value.as.integer));
}

static Const_Value const_value_lnot(Type type, Const_Value value, Node *expr) {
    if (type_is_vector(type)) {
        value.as.vector.data =
            arena_clone(&default_arena, value.as.vector.data, value.as.vector.count * sizeof(*value.as.vector.data));

        for (size_t i = 0; i < value.as.vector.count; i++) {
            value.as.vector.data[i] = const_value_lnot(*value.as.vector.element_type, value.as.vector.data[i], expr);
        }

        value.as.vector.element_type = expr->type.spec.vector.element;
        return value;
    }

    return const_value_u64(int128_is_zero(value.as.integer));
}

Const_Value eval_const_expr_unary(Compiler *c, Node_Unary *unary, bool casting_untyped) {
    Node *n = (Node *) unary;
    if (unary->overload) {
        error_node(EK_ERROR, n, "Cannot call operator overload in compile time expressions");
        error_node(EK_NOTE, (Node *) unary->overload->defined_as, "This is the overload used");
        exit(c, 1);
    }

    Const_Value value = {0};

    static_assert(COUNT_TOKENS == 96, "");
    switch (n->token.kind) {
    case TOKEN_SUB:
        value = eval_const_expr(c, unary->value, false, casting_untyped);
        unwrap_const_value_polymorph(&value);
        return const_value_neg(unary->value->type, value);

    case TOKEN_MUL:
        value = eval_const_expr(c, unary->value, false, casting_untyped);
        if (value.kind == CONST_VALUE_VAR) {
            return const_value_of_var(value.as.var);
        }

        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);

    case TOKEN_BAND:
        value = eval_const_expr(c, unary->value, true, casting_untyped);
        if (value.kind == CONST_VALUE_TYPE) {
            type_change_ref(&value.as.type, +1);
        }
        return value;

    case TOKEN_BNOT:
        value = eval_const_expr(c, unary->value, false, casting_untyped);
        unwrap_const_value_polymorph(&value);
        return const_value_bnot(unary->value->type, value);

    case TOKEN_LNOT:
        value = eval_const_expr(c, unary->value, false, casting_untyped);
        unwrap_const_value_polymorph(&value);
        return const_value_lnot(unary->value->type, value, n);

    case TOKEN_SIZEOF:
        if (c->dont_allow_polymorphs) {
            eval_const_expr(c, unary->value, false, casting_untyped);
        }

        if (unary->value->type.kind == TYPE_POLYMORPH &&
            !unary->value->type.spec.polymorph.definition->is_monomorphized) //
        {
            return const_value_u64(0);
        }
        return const_value_u64(compile_sizeof(c, &unary->value->type));

    case TOKEN_TYPEOF: {
        finalize_untyped_type(c, unary->value);
        Type type = unary->value->type;
        type.is_meta = true;
        return const_value_type(type);
    }

    default:
        unreachable();
    }
}

static Const_Value const_value_add(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_add(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    if (type_is_float(type, false)) {
        lhs.as.real += rhs.as.real;
        return lhs;
    }

    return const_value_int(int128_add(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_sub(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_sub(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    if (type_is_float(type, false)) {
        lhs.as.real -= rhs.as.real;
        return lhs;
    }

    return const_value_int(int128_sub(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_mul(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_mul(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    if (type_is_float(type, false)) {
        lhs.as.real *= rhs.as.real;
        return lhs;
    }

    return const_value_int(int128_mul(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_div(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_div(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    if (type_is_float(type, false)) {
        lhs.as.real /= rhs.as.real;
        return lhs;
    }

    if (int128_is_zero(rhs.as.integer)) {
        error_node(EK_ERROR, binary->rhs, "Cannot divide by zero");
        exit(c, 1);
    }

    return const_value_int(int128_div(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_mod(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_mod(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    if (type_is_float(type, false)) {
        lhs.as.real = fmod(lhs.as.real, rhs.as.real);
        return lhs;
    }

    if (int128_is_zero(rhs.as.integer)) {
        error_node(EK_ERROR, binary->rhs, "Cannot divide by zero");
        exit(c, 1);
    }

    return const_value_int(int128_mod(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_shl(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_shl(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    return const_value_int(int128_shl(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_shr(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_shr(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    return const_value_int(int128_shr(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_or(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_or(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    return const_value_int(int128_or(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_and(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_and(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    return const_value_int(int128_and(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_xor(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_xor(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        return lhs;
    }

    return const_value_int(int128_xor(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_gt(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_gt(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        lhs.as.vector.element_type = binary->node.type.spec.vector.element;
        return lhs;
    }

    if (type_is_float(type, false)) {
        return const_value_u64(lhs.as.real > rhs.as.real);
    }

    return const_value_u64(int128_gt(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_ge(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_ge(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        lhs.as.vector.element_type = binary->node.type.spec.vector.element;
        return lhs;
    }

    if (type_is_float(type, false)) {
        return const_value_u64(lhs.as.real >= rhs.as.real);
    }

    return const_value_u64(int128_ge(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_lt(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_lt(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        lhs.as.vector.element_type = binary->node.type.spec.vector.element;
        return lhs;
    }

    if (type_is_float(type, false)) {
        return const_value_u64(lhs.as.real < rhs.as.real);
    }

    return const_value_u64(int128_lt(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

static Const_Value const_value_le(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary) {
    unused(c);
    if (type_is_vector(type)) {
        lhs.as.vector.data =
            arena_clone(&default_arena, lhs.as.vector.data, lhs.as.vector.count * sizeof(*lhs.as.vector.data));

        for (size_t i = 0; i < lhs.as.vector.count; i++) {
            lhs.as.vector.data[i] =
                const_value_le(c, *lhs.as.vector.element_type, lhs.as.vector.data[i], rhs.as.vector.data[i], binary);
        }
        lhs.as.vector.element_type = binary->node.type.spec.vector.element;
        return lhs;
    }

    if (type_is_float(type, false)) {
        return const_value_u64(lhs.as.real <= rhs.as.real);
    }

    return const_value_u64(int128_le(lhs.as.integer, rhs.as.integer, type_is_signed(type)));
}

Const_Value eval_const_expr_binary(Compiler *c, Node_Binary *binary, bool casting_untyped) {
    Node *n = (Node *) binary;

    Const_Value lhs = {0};
    Const_Value rhs = {0};
    if (type_eq(binary->lhs->type, (Type) {.kind = TYPE_STRING}) && token_kind_to_power(n->token.kind) == POWER_CMP) {
        lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
        unwrap_const_value_polymorph_default(&lhs, binary->lhs->type);
        assert(lhs.kind == CONST_VALUE_STRING);

        rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
        unwrap_const_value_polymorph_default(&rhs, binary->rhs->type);
        assert(rhs.kind == CONST_VALUE_STRING);

        const int ordering = sv_cmp(lhs.as.string, rhs.as.string);
        switch (n->token.kind) {
        case TOKEN_GT:
            return const_value_u64(ordering > 0);

        case TOKEN_GE:
            return const_value_u64(ordering >= 0);

        case TOKEN_LT:
            return const_value_u64(ordering < 0);

        case TOKEN_LE:
            return const_value_u64(ordering <= 0);

        case TOKEN_EQ:
            return const_value_u64(ordering == 0);

        case TOKEN_NE:
            return const_value_u64(ordering != 0);

        default:
            unreachable();
        }
    }

    if (binary->overload) {
        error_node(EK_ERROR, n, "Cannot call operator overload in compile time expressions");
        error_node(EK_NOTE, (Node *) binary->overload->defined_as, "This is the overload used");
        exit(c, 1);
    }

    {
        typedef Const_Value (*Op)(Compiler *c, Type type, Const_Value lhs, Const_Value rhs, Node_Binary *binary);

        static_assert(COUNT_TOKENS == 96, "");
        static const Op ops[COUNT_TOKENS] = {
            [TOKEN_ADD] = const_value_add,
            [TOKEN_SUB] = const_value_sub,
            [TOKEN_MUL] = const_value_mul,
            [TOKEN_DIV] = const_value_div,
            [TOKEN_MOD] = const_value_mod,

            [TOKEN_SHL] = const_value_shl,
            [TOKEN_SHR] = const_value_shr,
            [TOKEN_BOR] = const_value_or,
            [TOKEN_BAND] = const_value_and,
            [TOKEN_BXOR] = const_value_xor,

            [TOKEN_GT] = const_value_gt,
            [TOKEN_GE] = const_value_ge,
            [TOKEN_LT] = const_value_lt,
            [TOKEN_LE] = const_value_le,
        };

        const Op op = ops[n->token.kind];
        if (op) {
            lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
            rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
            unwrap_const_value_polymorph(&lhs);
            unwrap_const_value_polymorph(&rhs);
            return op(c, binary->lhs->type, lhs, rhs, binary);
        }
    }

    static_assert(COUNT_TOKENS == 96, "");
    switch (n->token.kind) {
    case TOKEN_LOR:
        lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
        unwrap_const_value_polymorph(&lhs);
        assert(lhs.kind == CONST_VALUE_INT);
        if (!int128_is_zero(lhs.as.integer)) {
            return lhs;
        }

        rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
        unwrap_const_value_polymorph(&rhs);
        assert(rhs.kind == CONST_VALUE_INT);
        return rhs;

    case TOKEN_LAND:
        lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
        unwrap_const_value_polymorph(&lhs);
        assert(lhs.kind == CONST_VALUE_INT);
        if (!int128_is_zero(lhs.as.integer)) {
            return lhs;
        }

        rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
        unwrap_const_value_polymorph(&rhs);
        assert(rhs.kind == CONST_VALUE_INT);
        return rhs;

    case TOKEN_LXOR:
        lhs = eval_const_expr(c, binary->lhs, false, casting_untyped);
        rhs = eval_const_expr(c, binary->rhs, false, casting_untyped);
        unwrap_const_value_polymorph(&lhs);
        unwrap_const_value_polymorph(&rhs);

        assert(lhs.kind == CONST_VALUE_INT);
        assert(rhs.kind == CONST_VALUE_INT);
        return const_value_u64(int128_ne(lhs.as.integer, rhs.as.integer));

    case TOKEN_EQ:
        return eval_const_binary_equality(c, binary, casting_untyped);

    case TOKEN_NE:
        return const_value_lnot(n->type, eval_const_binary_equality(c, binary, casting_untyped), n);

    case TOKEN_MAP:
        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);

    default:
        unreachable();
        break;
    }
}

Const_Value eval_const_expr_member(Compiler *c, Node_Member *member, bool casting_untyped) {
    Node *n = (Node *) member;
    if (member->is_enum) {
        return const_value_int(member->enum_value);
    }

    if (member->method) {
        return const_value_fn(member->method);
    }

    if (type_meta_kind_eq(member->lhs->type, TYPE_TRAIT) && member->rhs) {
        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);
    }

    Const_Value lhs = eval_const_expr(c, member->lhs, false, casting_untyped);
    while (lhs.kind == CONST_VALUE_VAR) {
        lhs = const_value_of_var(lhs.as.var);
    }
    unwrap_const_value_polymorph_default(&lhs, member->lhs->type);

    if (type_eq(member->lhs->type, (Type) {.kind = TYPE_ERROR})) {
        assert(member->rhs);
        assert(lhs.kind == CONST_VALUE_INT);
        assert(member->rhs->type.is_meta && type_is_error_enum(type_without_meta(member->rhs->type)));

        const size_t actual = lhs.as.integer.low >> 32;
        if (actual != member->rhs->type.spec.enumm.definition->error_enums_list_index) {
            error_token_range(
                EK_ERROR,
                member->dot,
                member->rhs_end,
                "Type Mismatch: Accessing %s, but real type is %s",
                type_to_cstr(type_without_meta(member->rhs->type)),
                actual ? type_to_cstr(type_without_meta(c->error_enums_list.data[actual - 1]->node.type)) : "null");
            exit(c, 1);
        }
        return lhs;
    }

    static_assert(COUNT_CONST_VALUES == 15, "");
    switch (lhs.kind) {
    case CONST_VALUE_TRAIT: {
        if (member->rhs) {
            if (!lhs.as.trait.type || !type_eq(n->type, *lhs.as.trait.type)) {
                error_token_range(
                    EK_ERROR,
                    member->dot,
                    member->rhs_end,
                    "Type Mismatch: Accessing %s, but real type is %s",
                    type_to_cstr(n->type),
                    lhs.as.trait.type ? type_to_cstr(*lhs.as.trait.type) : "null");
                exit(c, 1);
            }

            assert(lhs.as.trait.data); // The type is checked, that means a real value exists
            return *lhs.as.trait.data;
        } else if (member->is_trait) {
            if (!lhs.as.trait.impl) {
                error_node(EK_ERROR, n, "Cannot access method of null trait");
                exit(c, 1);
            }

            Node_Fn *fn = lhs.as.trait.impl->methods[member->trait_method].fn;
            return const_value_fn(
                create_trait_method_wrapper(&default_arena, fn, lhs.as.trait.impl->trait, member->trait_method));
        } else if (member->field_index == 0) {
            if (lhs.as.trait.type) {
                return const_value_type(*lhs.as.trait.type);
            }

            return const_value_u64(0);
        } else if (member->field_index == 1 || member->field_index == 2) {
            error_node(EK_ERROR, n, "Cannot access pointers in constant expressions");
            exit(c, 1);
        } else {
            unreachable();
        }
    }

    case CONST_VALUE_UNION:
        if (member->rhs) {
            if (member->union_index != lhs.as.unionn.index) {
                const Type_Union *spec = lhs.as.unionn.spec;
                error_token_range(
                    EK_ERROR,
                    member->dot,
                    member->rhs_end,
                    "Type Mismatch: Accessing %s, but real type is %s",
                    member->union_index ? type_to_cstr(spec->variants[member->union_index - 1].type) : "null",
                    lhs.as.unionn.index ? type_to_cstr(spec->variants[lhs.as.unionn.index - 1].type) : "null");
                exit(c, 1);
            }

            assert(lhs.as.unionn.real); // The type is checked, that means a real value exists
            return *lhs.as.unionn.real;
        } else if (member->field_index == 0) {
            return const_value_u64(lhs.as.unionn.index);
        } else {
            unreachable();
        }

    case CONST_VALUE_STRUCT:
        return lhs.as.structt.fields[member->field_index];

    case CONST_VALUE_ARRAY:
        if (member->field_index == 0) {
            error_node(EK_ERROR, n, "Cannot access pointers in constant expressions");
            exit(c, 1);
        } else if (member->field_index == 1) {
            return const_value_u64(lhs.as.array.count);
        } else {
            unreachable();
        }

    case CONST_VALUE_DYNAMIC_ARRAY:
    case CONST_VALUE_MAP:
        if (member->field_index == 0 || member->field_index == 3) {
            error_node(EK_ERROR, n, "This expression is not constant at compile time");
            exit(c, 1);
        }

        assert(member->field_index == 1 || member->field_index == 2);
        return const_value_u64(0); // Dynamic arrays in constant expressions can only be empty ones

    case CONST_VALUE_STRING:
        if (member->field_index == 0) {
            error_node(EK_ERROR, n, "Cannot access pointers in constant expressions");
            exit(c, 1);
        } else if (member->field_index == 1) {
            return const_value_u64(lhs.as.string.count);
        } else {
            unreachable();
        }

    case CONST_VALUE_VECTOR:
        todo(); // @vector

    case CONST_VALUE_MODULE: {
        Node_Atom *definition = member->module_access_definition;
        assert(definition);

        if (n->type.is_meta) {
            return const_value_type(n->type);
        }

        if (!definition->definition_spec->is_const) {
            error_node(EK_ERROR, n, "Cannot use variables in a constant expression");
            exit(c, 1);
        }

        return definition->definition_spec->const_value;
    }

    default:
        unreachable();
    }
}

Const_Value eval_const_expr_interpolation(Compiler *c, Node_Interpolation *interpolation, bool casting_untyped) {
    Node *n = (Node *) interpolation;
    interpolation->is_constant = true;

    const size_t start = default_sb.count;
    ll_foreach(it, &interpolation->children) {
        assert(type_eq(it->type, c->format_type));

        Type it_type_save;
        if (it->auto_casts) {
            assert(it->auto_casts_count == 1);
            assert(it->auto_casts[0].kind == AUTO_CAST_TO_TRAIT);
            it_type_save = it->type;
            it->type = it->auto_casts->from;
        }

        Const_Value result = eval_const_expr_impl(c, it, false, casting_untyped);
        unwrap_const_value_polymorph_default(&result, it->type);
        sb_push_const_value_raw(&default_sb, it->type, result);

        if (it->auto_casts) {
            it->type = it_type_save;
        }
    }

    const Const_Value string = const_value_string(arena_sb_to_sv(&default_arena, &default_sb, start));
    assert(type_kind_eq(n->type, TYPE_UNION));
    return const_value_to_union(n->type, 1 + interpolation->is_constant, string);
}

Const_Value eval_const_expr_compound(Compiler *c, Node_Compound *compound, bool casting_untyped) {
    Node *n = (Node *) compound;
    Type  n_type = n->type;
    if (n->type.kind == TYPE_SLICE) {
        n_type = (Type) {
            .kind = TYPE_ARRAY,
            .spec.array.count = compound->slice_literal_array_count,
            .spec.array.element = n_type.spec.slice.element,
        };
    }

    Const_Value value = default_const_value(n_type);
    if (compound->is_not_compound) {
        Node *expr = compound->children.head;
        if (expr) {
            if (expr->kind == NODE_BINARY && expr->token.kind == TOKEN_SET) {
                expr = ((Node_Binary *) expr)->rhs;
            }
            value = eval_const_expr(c, expr, false, casting_untyped);
            unwrap_const_value_polymorph_default(&value, expr->type);
        }

        if (type_is_union(n_type, true)) {
            Const_Value_Union unionn = {0};
            unionn.spec = n_type.spec.unionn;
            unionn.real = arena_clone(&default_arena, &value, sizeof(value));
            unionn.c_union_real_type = &expr->type;
            value = const_value_union(unionn);
        }
        return value;
    }

    size_t ordered_iota = 0;
    ll_foreach(iter, &compound->children) {
        size_t it_iota = 0;
        Node  *it = iter;
        if (it->kind == NODE_BINARY && it->token.kind == TOKEN_SET) {
            Node_Binary *it_binary = (Node_Binary *) it;
            it_iota = it->token.as.integer;
            it = it_binary->rhs;
        } else {
            it_iota = ordered_iota++;
        }

        Const_Value *dst = NULL;
        if (n_type.kind == TYPE_STRUCT) {
            dst = &value.as.structt.fields[it_iota];
        } else if (n_type.kind == TYPE_ARRAY) {
            dst = &value.as.array.data[it_iota];
        } else if (n_type.kind == TYPE_VECTOR) {
            dst = &value.as.vector.data[it_iota];
        } else {
            unreachable();
        }

        *dst = eval_const_expr(c, it, false, casting_untyped);
        unwrap_const_value_polymorph_default(dst, it->type);
    }

    if (n->type.kind == TYPE_SLICE) {
        value.as.array.is_slice = true;
    }
    return value;
}

Const_Value eval_const_expr_call(Compiler *c, Node_Call *call, bool casting_untyped) {
    Node *n = (Node *) call;
    if (call->is_monomorphization_of_polymorphic_type) {
        return const_value_type(n->type);
    }

    if (!call->is_type_cast) {
        error_node(EK_ERROR, call->fn_source, "Cannot call functions in a constant expression");
        exit(c, 1);
    }
    Node *from = call->args.head;

    Const_Value value = eval_const_expr(c, from, false, casting_untyped);
    unwrap_const_value_polymorph_default(&value, from->type);
    if (value.kind == CONST_VALUE_VAR || (!n->type.is_meta && n->type.ref)) {
        if (type_kind_eq(n->type, TYPE_TRAIT) && !n->type.ref) {
            return const_value_to_trait(n, &from->type, call->type_cast_trait_impl, value);
        }

        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);
    }

    static_assert(COUNT_TYPE_CASTS == 7, "");
    switch (call->type_cast) {
    case TYPE_CAST_NOP:
        return value;

    case TYPE_CAST_NORMAL:
        if (type_is_float(n->type, false) && !type_is_float(from->type, false)) {
            // !Float -> Float
            assert(value.kind == CONST_VALUE_INT);
            return const_value_float(int128_to_double(value.as.integer));
        }

        if (!type_is_float(n->type, false) && type_is_float(from->type, false)) {
            // Float -> !Float
            assert(value.kind == CONST_VALUE_FLOAT);
            if (isinf(value.as.real)) {
                error_node(
                    EK_ERROR,
                    from,
                    "This expression evaluates to infinity, which cannot be casted to %s",
                    type_to_cstr(n->type));
                exit(c, 1);
            }

            if (isnan(value.as.real)) {
                error_node(
                    EK_ERROR,
                    from,
                    "This expression evaluates to NaN, which cannot be casted to %s",
                    type_to_cstr(n->type));
                exit(c, 1);
            }

            double min64 = 0.0;
            double max64 = 0.0;

            const bool is_signed = type_is_signed(n->type);
            if (is_signed) {
                min64 = -pow(2, 63);
                max64 = pow(2, 63) - 1;
            } else {
                min64 = 0;
                max64 = pow(2, 64) - 1;
            }
            const Int_Limit limit = get_int_limit(n->type);

            bool ok = true;
            if (value.as.real < min64 || value.as.real > max64) {
                ok = false;
            }

            Int128 result = {0};
            if (ok) {
                result = is_signed ? int128_from_i64((i64) value.as.real) : int128_from_u64((u64) value.as.real);
                ok = int128_ge(result, limit.min, true) && int128_le(result, limit.max, true);
            }

            if (!ok) {
                error_node(
                    EK_ERROR,
                    from,
                    "Number '%.14g' is invalid for %s, which must be in range [%s, %s]",
                    value.as.real,
                    type_to_cstr(n->type),
                    int128_to_cstr(limit.min),
                    int128_to_cstr(limit.max));
                exit(c, 1);
            }

            return const_value_int(result);
        }

        if (value.kind == CONST_VALUE_INT) {
            const bool   is_to_signed = type_is_signed(n->type);
            const size_t to_size = compile_sizeof(c, &n->type);
            const u64    int_value = i64_from_int128(c, from, value.as.integer, false, NULL);

            if (is_to_signed) {
                switch (to_size) {
                case 1:
                    value = const_value_i64((i8) int_value);
                    break;

                case 2:
                    value = const_value_i64((i16) int_value);
                    break;

                case 4:
                    value = const_value_i64((i32) int_value);
                    break;

                case 8:
                    value = const_value_i64((i64) int_value);
                    break;
                }
            } else {
                switch (to_size) {
                case 1:
                    value = const_value_u64((u8) int_value);
                    break;

                case 2:
                    value = const_value_u64((u16) int_value);
                    break;

                case 4:
                    value = const_value_u64((u32) int_value);
                    break;

                case 8:
                    value = const_value_u64((u64) int_value);
                    break;
                }
            }
        }

        return value;

    case TYPE_CAST_TO_BOOL:
        return const_value_u64(!int128_is_zero(value.as.integer));

    case TYPE_CAST_TO_TRAIT:
        return const_value_to_trait(n, &from->type, call->type_cast_trait_impl, value);

    case TYPE_CAST_TO_UNION:
        return const_value_to_union(n->type, call->type_cast_union_index, value);

    case TYPE_CAST_ARRAY_TO_SLICE:
        assert(value.kind == CONST_VALUE_ARRAY);
        value.as.array.is_slice = true;
        return value;

    case TYPE_CAST_POINTER_TO_SLICE:
        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);
        break;

    default:
        unreachable();
    }
}

Const_Value eval_const_expr_index(Compiler *c, Node_Index *index, bool casting_untyped) {
    Node *n = (Node *) index;
    if (index->overload) {
        error_node(EK_ERROR, n, "Cannot call operator overload in compile time expressions");
        error_node(EK_NOTE, (Node *) index->overload->defined_as, "This is the overload used");
        exit(c, 1);
    }

    Const_Value a, b;
    Const_Value lhs = eval_const_expr(c, index->lhs, false, casting_untyped);
    unwrap_const_value_polymorph_default(&lhs, index->lhs->type);
    if (index->is_ranged) {
        if (type_is_pointer(index->lhs->type)) {
            error_node(EK_ERROR, n, "Cannot construct slices from pointers in constant expressions");
            exit(c, 1);
        }

        static_assert(COUNT_CONST_VALUES == 15, "");
        switch (lhs.kind) {
        case CONST_VALUE_ARRAY: {
            Const_Value_Array array = lhs.as.array;

            i64 begin = 0;
            if (index->a) {
                a = eval_const_expr(c, index->a, false, casting_untyped);
                unwrap_const_value_polymorph_default(&a, index->a->type);
                begin = i64_from_int128(c, index->a, a.as.integer, true, "beginning of range");
            }

            i64 end = array.count;
            if (index->b) {
                b = eval_const_expr(c, index->b, false, casting_untyped);
                unwrap_const_value_polymorph_default(&b, index->b->type);
                end = i64_from_int128(c, index->b, b.as.integer, true, "end of range");
            }

            if (begin > end) {
                index->lhs = NULL;
                error_node(EK_ERROR, n, "Range (%zd..%zd) is invalid: Beginning of range is more than end", begin, end);
                exit(c, 1);
            }

            if (begin < 0 || end < 0 || (size_t) begin > array.count || (size_t) end > array.count) {
                index->lhs = NULL;
                error_node(
                    EK_ERROR, n, "Range (%zd..%zd) is out of bounds in array of length %zu", begin, end, array.count);
                exit(c, 1);
            }

            array.data += begin;
            array.count = end - begin;
            array.is_slice = true;
            return const_value_array(array);
        }

        case CONST_VALUE_DYNAMIC_ARRAY: {
            i64 begin = 0;
            if (index->a) {
                a = eval_const_expr(c, index->a, false, casting_untyped);
                unwrap_const_value_polymorph_default(&a, index->a->type);
                begin = i64_from_int128(c, index->a, a.as.integer, true, "beginning of range");
            }

            i64 end = 0;
            if (index->b) {
                b = eval_const_expr(c, index->b, false, casting_untyped);
                unwrap_const_value_polymorph_default(&b, index->b->type);
                end = i64_from_int128(c, index->b, b.as.integer, true, "end of range");
            }

            if (begin > end) {
                index->lhs = NULL;
                error_node(EK_ERROR, n, "Range (%zd..%zd) is invalid: Beginning of range is more than end", begin, end);
                exit(c, 1);
            }

            // Constant dynamic arrays can only be empty
            if (begin < 0 || end < 0 || (size_t) begin > 0 || (size_t) end > 0) {
                index->lhs = NULL;
                error_node(EK_ERROR, n, "Range (%zd..%zd) is out of bounds in dynamic array of length 0", begin, end);
                exit(c, 1);
            }

            return lhs;
        }

        case CONST_VALUE_STRING: {
            SV sv = lhs.as.string;

            i64 begin = 0;
            if (index->a) {
                a = eval_const_expr(c, index->a, false, casting_untyped);
                unwrap_const_value_polymorph_default(&a, index->a->type);
                begin = i64_from_int128(c, index->a, a.as.integer, true, "beginning of range");
            }

            i64 end = sv.count;
            if (index->b) {
                b = eval_const_expr(c, index->b, false, casting_untyped);
                unwrap_const_value_polymorph_default(&b, index->b->type);
                end = i64_from_int128(c, index->b, b.as.integer, true, "end of range");
            }

            if (begin > end) {
                index->lhs = NULL;
                error_node(EK_ERROR, n, "Range (%zd..%zd) is invalid: Beginning of range is more than end", begin, end);
                exit(c, 1);
            }

            if (begin < 0 || end < 0 || (size_t) begin > sv.count || (size_t) end > sv.count) {
                index->lhs = NULL;
                error_node(
                    EK_ERROR, n, "Range (%zd..%zd) is out of bounds in string of length %zu", begin, end, sv.count);
                exit(c, 1);
            }

            sv.data += begin;
            sv.count = end - begin;
            return const_value_string(sv);
        }

        case CONST_VALUE_VECTOR:
            todo(); // @vector

        default:
            unreachable();
        }
    } else {
        a = eval_const_expr(c, index->a, false, casting_untyped);
        unwrap_const_value_polymorph_default(&a, index->a->type);
        const i64 at = i64_from_int128(c, index->a, a.as.integer, true, "index");

        static_assert(COUNT_CONST_VALUES == 15, "");
        switch (lhs.kind) {
        case CONST_VALUE_ARRAY: {
            if (at < 0 || (size_t) at >= lhs.as.array.count) {
                error_node(
                    EK_ERROR, index->a, "Index %zd is out of bounds in array of length %zu", at, lhs.as.array.count);
                exit(c, 1);
            };

            return lhs.as.array.data[at];
        }

        case CONST_VALUE_DYNAMIC_ARRAY:
            error_node(EK_ERROR, index->a, "Index %zd is out of bounds in dynamic array of length 0", at);
            exit(c, 1);

        case CONST_VALUE_STRING: {
            if (at < 0 || (size_t) at >= lhs.as.string.count) {
                error_node(
                    EK_ERROR, index->a, "Index %zd is out of bounds in string of length %zu", at, lhs.as.string.count);
                exit(c, 1);
            };

            return const_value_u64(lhs.as.string.data[at]);
        }

        case CONST_VALUE_VECTOR:
            todo(); // @vector

        default:
            unreachable();
        }
    }
}

Const_Value eval_const_expr_if(Compiler *c, Node_If *iff, bool casting_untyped) {
    Node *n = (Node *) iff;
    if (iff->is_compile_time) {
        Const_Value value = eval_const_expr(c, iff->compile_time_real, false, casting_untyped);
        unwrap_const_value_polymorph_default(&value, iff->compile_time_real->type);
        if (type_kind_eq(n->type, TYPE_INT) || casting_untyped) {
            assert(value.kind == CONST_VALUE_INT);
            check_int_limit(c, iff->compile_time_real, value.as.integer);
        }
        return value;
    }

    const bool is_or_was_int = type_kind_eq(n->type, TYPE_INT) || casting_untyped;
    if (!is_or_was_int && !iff->is_compile_time) {
        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        afprintf(stderr, ANSI_COLOR_YELLOW | ANSI_BOLD, "    Use '#if' instead.\n\n");
        exit(c, 1);
    }

    Const_Value condition = {0};
    if (!casting_untyped) {
        condition = eval_const_expr(c, iff->condition, false, casting_untyped);
        unwrap_const_value_polymorph_default(&condition, iff->condition->type);
        assert(condition.kind == CONST_VALUE_INT);
    }

    if (is_or_was_int) {
        Const_Value consequence = eval_const_expr(c, iff->consequence, false, casting_untyped);
        unwrap_const_value_polymorph_default(&consequence, iff->consequence->type);
        assert(consequence.kind == CONST_VALUE_INT);
        check_int_limit(c, iff->consequence, consequence.as.integer);

        Const_Value antecedence = eval_const_expr(c, iff->antecedence, false, casting_untyped);
        unwrap_const_value_polymorph_default(&antecedence, iff->antecedence->type);
        assert(antecedence.kind == CONST_VALUE_INT);
        check_int_limit(c, iff->antecedence, antecedence.as.integer);

        if (casting_untyped) {
            return default_const_value(n->type);
        }
        return int128_is_zero(condition.as.integer) ? antecedence : consequence;
    }

    return eval_const_expr(
        c, int128_is_zero(condition.as.integer) ? iff->antecedence : iff->consequence, false, casting_untyped);
}

static_assert(COUNT_NODES == 35, "");
Const_Value eval_const_expr_impl(Compiler *c, Node *n, bool ref, bool casting_untyped) {
    if (!n) {
        return (Const_Value) {0};
    }

    if (n->emit_type_info) {
        if (c->dont_allow_polymorphs) {
            Type *emit_type_info_save = n->emit_type_info;
            n->emit_type_info = NULL;
            eval_const_expr(c, n, ref, casting_untyped);
            n->emit_type_info = emit_type_info_save;
        }

        return const_value_type(*n->emit_type_info);
    }

    if (ref && !n->type.is_meta) {
        if (n->kind != NODE_ATOM || n->token.kind != TOKEN_IDENT) {
            if (n->kind == NODE_MEMBER) {
                Node_Member *member = (Node_Member *) n;
                if (member->module_access_definition) {
                    Node_Atom *var = member->module_access_definition;
                    assert(!var->definition_spec->is_const); // The analyzer should have already checked this
                    return const_value_var(var);
                }
            }
            error_node(EK_ERROR, n, "Can only take reference to variables in a constant expression");
            exit(c, 1);
        }
    }

    switch (n->kind) {
    case NODE_ATOM:
        return eval_const_expr_atom(c, (Node_Atom *) n, ref, casting_untyped);

    case NODE_EMBED: {
        Node_Embed *embed = (Node_Embed *) n;
        assert(embed->read);
        return const_value_string(embed->contents);
    }

    case NODE_THROW:
        error_node(EK_ERROR, n, "This expression is not constant at compile time");
        exit(c, 1);
        break;

    case NODE_UNARY:
        return eval_const_expr_unary(c, (Node_Unary *) n, casting_untyped);

    case NODE_BINARY:
        return eval_const_expr_binary(c, (Node_Binary *) n, casting_untyped);

    case NODE_MEMBER:
        return eval_const_expr_member(c, (Node_Member *) n, casting_untyped);

    case NODE_IMPORT:
        assert(n->type.kind == TYPE_MODULE);
        return const_value_module(n->type.spec.module);

    case NODE_POLYMORPH: {
        Const_Value_Polymorph spec = {0};
        spec.polymorph = (Node_Polymorph *) n;
        spec.is_definition = true;
        return const_value_polymorph(spec);
    }

    case NODE_DISTINCT:
        assert(n->type.is_meta);
        return const_value_type(n->type);

    case NODE_INTERPOLATION:
        return eval_const_expr_interpolation(c, (Node_Interpolation *) n, casting_untyped);

    case NODE_FN: {
        Node_Fn *fn = (Node_Fn *) n;
        if (fn->is_type) {
            return const_value_type(fn->node.type);
        } else {
            return const_value_fn(fn);
        }
    }

    case NODE_MAP:
    case NODE_ENUM:
    case NODE_TRAIT:
    case NODE_UNION:
    case NODE_STRUCT:
        return const_value_type(n->type);

    case NODE_COMPOUND:
        return eval_const_expr_compound(c, (Node_Compound *) n, casting_untyped);

    case NODE_CALL:
        return eval_const_expr_call(c, (Node_Call *) n, casting_untyped);

    case NODE_RANGE:
        unreachable();

    case NODE_INDEX:
        return eval_const_expr_index(c, (Node_Index *) n, casting_untyped);

    case NODE_INDEXABLE: {
        Node_Indexable *indexable = (Node_Indexable *) n;
        if (c->dont_allow_polymorphs) {
            eval_const_expr(c, indexable->count, false, casting_untyped);
            eval_const_expr(c, indexable->element, false, casting_untyped);
        }
        return const_value_type(n->type);
    }

    case NODE_IF:
        return eval_const_expr_if(c, (Node_If *) n, casting_untyped);

    default:
        unreachable();
        break;
    }
}

Const_Value eval_const_expr(Compiler *c, Node *n, bool ref, bool casting_untyped) {
    Const_Value result = {0};
    if (!n) {
        return result;
    }

    Type n_type_save;
    if (n->auto_casts) {
        assert(n->auto_casts_count == 1); // Functions cannot be called in constant expressions
        n_type_save = n->type;
        n->type = n->auto_casts->from;
    }

    result = eval_const_expr_impl(c, n, ref, casting_untyped);
    if (n->auto_casts) {
        n->type = n_type_save;

        static_assert(COUNT_AUTO_CASTS == 6, "");
        switch (n->auto_casts[0].kind) {
        case AUTO_CAST_SAME:
            // Pass
            break;

        case AUTO_CAST_TO_TRAIT:
            result = const_value_to_trait(n, &n->auto_casts[0].from, n->auto_casts[0].trait_impl, result);
            break;

        case AUTO_CAST_TO_UNION:
            result = const_value_to_union(n->type, n->auto_casts[0].union_index, result);
            break;

        case AUTO_CAST_ARRAY_TO_SLICE:
            assert(result.kind == CONST_VALUE_ARRAY);
            result.as.array.is_slice = true;
            break;

        case AUTO_CAST_DYNAMIC_ARRAY_TO_SLICE: {
            assert(result.kind == CONST_VALUE_DYNAMIC_ARRAY);
            Const_Value_Array array = {0};
            array.element_type = result.as.dynamic_array;
            array.is_slice = true;
            result = const_value_array(array);
        } break;

        default:
            unreachable();
        }
    }

    return result;
}

// TODO: Make all errors "not constant at compile time" whenever relevant for consistency
