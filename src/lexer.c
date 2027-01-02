#include "lexer.h"
#include "basic.h"
#include "error.h"
#include "token.h"
#include "unicode.h"
#include <ctype.h>
#include <errno.h>

static void lexer_load_first_line_into_pos(Lexer *l)
{
    l->pos.line = l->sv;
    const char *p = memchr(l->pos.line.data, '\n', l->pos.line.count);
    l->pos.line.count = p ? (size_t) (p - l->pos.line.data) : l->pos.line.count;
    if (l->inside_string_or_comment) {
        return;
    }

    bool is_conflict = false;
    if (sv_has_prefix(l->pos.line, SV_Lit("<<<<<<<")) || sv_has_prefix(l->pos.line, SV_Lit(">>>>>>>"))) {
        is_conflict = l->pos.line.count == 7 || isspace(l->pos.line.data[7]);
    } else {
        is_conflict = sv_eq(l->pos.line, SV_Lit("======="));
    }

    if (is_conflict) {
        error_parts(EK_ERROR, l->pos.line, l->pos, "Unresolved git conflict artifacts");
        exit(1);
    }
}

bool lexer_open(Lexer *l, const char *path)
{
    memset(l, 0, sizeof(*l));
    if (!read_file(path, &l->sv, &default_arena, true)) {
        return false;
    }

    l->pos.path = path;
    lexer_load_first_line_into_pos(l);
    return true;
}

static void next_char(Lexer *l)
{
    if (*l->sv.data == '\n') {
#ifdef PROFILING
        total_lines_processed++;
#endif // PROFILING

        if (l->sv.count > 1) {
            l->pos.row++;
            l->pos.col = 0;

            l->sv.data++;
            l->sv.count--;

            lexer_load_first_line_into_pos(l);
            return;
        }
    } else {
        l->pos.col++;
    }

    l->sv.data++;
    l->sv.count--;
}

static char peek_char(Lexer *l, size_t n)
{
    if (l->sv.count > n) {
        return l->sv.data[n];
    }

    return 0;
}

static char read_char(Lexer *l)
{
    next_char(l);
    return l->sv.data[-1];
}

static bool match_char(Lexer *l, char ch)
{
    if (l->sv.count && *l->sv.data == ch) {
        next_char(l);
        return true;
    }
    return false;
}

static void error_unterminated(Lexer *l, Pos begin, const char *label)
{
    error_range(EK_ERROR, begin, l->pos, "Unterminated %s", label);
    exit(1);
}

static void skip_whitespace(Lexer *l)
{
    l->newline = false;
    if (l->make_next_newline) {
        l->newline = true;
        l->make_next_newline = false;
    }

    while (l->sv.count) {
        switch (*l->sv.data) {
        case ' ':
        case '\t':
        case '\r':
            next_char(l);
            break;

        case '\n':
            next_char(l);
            l->newline = true;
            break;

        case '#':
            if (l->pos.col == 0 && l->pos.row == 0 && peek_char(l, 1) == '!') {
                while (l->sv.count && *l->sv.data != '\n') {
                    next_char(l);
                }
            } else {
                return;
            }
            break;

        case '/':
            if (peek_char(l, 1) == '/') {
                l->inside_string_or_comment = true;
                while (l->sv.count && *l->sv.data != '\n') {
                    next_char(l);
                }
                l->inside_string_or_comment = false;
            } else if (peek_char(l, 1) == '*') {
                l->inside_string_or_comment = true;
                const Pos begin = l->pos;

                size_t depth = 0;
                while (l->sv.count >= 2) {
                    if (l->sv.data[0] == '/' && l->sv.data[1] == '*') {
                        depth++;
                    } else if (l->sv.data[0] == '*' && l->sv.data[1] == '/') {
                        depth--;
                        if (!depth) {
                            break;
                        }
                    }

                    next_char(l);
                }

                if (depth) {
                    error_unterminated(l, begin, "comment");
                }

                // Skip the '*/'
                next_char(l);
                next_char(l);
                l->inside_string_or_comment = false;
            } else {
                return;
            }
            break;

        default:
            return;
        }
    }
}

static void error_invalid(Pos pos, SV sv, const char *label)
{
    const SV     sv_save = sv;
    const Rune   rune = read_rune_from_sv(&sv);
    const size_t count = sv_save.count - sv.count;

    error_parts_begin(EK_ERROR, sv_drop(sv_save, count), pos);
    fprintf(stderr, "Invalid %s '", label);
    if (count == 1) {
        print_char_safe(stderr, rune);
    } else {
        print_rune(stderr, rune);
    }
    fprintf(stderr, "'");

    if (!isprint(*sv.data)) {
        if (count == 1) {
            fprintf(stderr, " (The byte is 0x%X)", (uint8_t) rune);
        } else {
            fprintf(stderr, " (The sequence is U+%X)", rune);
        }
    }
    error_finalize();
    exit(1);
}

static bool escape_char(char *ch)
{
    switch (*ch) {
    case 'e':
        *ch = '\033';
        break;

    case 'n':
        *ch = '\n';
        break;

    case 'r':
        *ch = '\r';
        break;

    case 't':
        *ch = '\t';
        break;

    case 'v':
        *ch = '\v';
        break;

    case 'f':
        *ch = '\f';
        break;

    case '0':
        *ch = '\0';
        break;

    case '\'':
        *ch = '\'';
        break;

    case '"':
        *ch = '\"';
        break;

    case '\\':
        *ch = '\\';
        break;

    default:
        return false;
    }

    return true;
}

// For \uXXXX and \UXXXXXXXX. Assume that the '\' has been read.
static bool parse_rune_from_escape_sequence(Lexer *l, Rune *out, Pos begin, const char *label)
{
    size_t count = 0;

    assert(l->sv.count);
    if (match_char(l, 'u')) {
        count = 4;
    } else if (match_char(l, 'U')) {
        count = 8;
    } else {
        return false;
    }

    if (l->sv.count < count) {
        error_unterminated(l, begin, label);
    }

    char buffer[16] = {0};
    for (size_t i = 0; i < count; i++) {
        if (!isxdigit(*l->sv.data)) {
            error_invalid(l->pos, l->sv, "hexadecimal digit");
        }
        buffer[i] = read_char(l);
    }

    *out = strtoul(buffer, NULL, 16);
    return true;
}

static Rune next_rune_with_parsed_escape(Lexer *l, Pos begin, const char *label)
{
    if (!l->sv.count) {
        error_unterminated(l, begin, label);
    }

    Rune rune = 0;
    if (*l->sv.data == '\\') {
        next_char(l);
        if (!l->sv.count) {
            error_unterminated(l, begin, label);
        }

        if (parse_rune_from_escape_sequence(l, &rune, begin, label)) {
            return rune;
        }

        char ch = *l->sv.data;
        if (!escape_char(&ch)) {
            error_invalid(l->pos, l->sv, "escape character");
        }

        next_char(l);
        return ch;
    }

    const SV sv_save = l->sv;
    rune = read_rune_from_sv(&l->sv);
    const size_t count = sv_save.count - l->sv.count;
    if (count == 1) {
        l->sv = sv_save;
        next_char(l); // For tracking newlines
    } else {
        l->pos.col += count;
    }
    return rune;
}

Token lexer_get_string(Lexer *l, Pos pos, Pos begin)
{
    l->inside_string_or_comment = true;
    const size_t default_sb_count_save = default_sb.count;

    Token token = {
        .kind = TOKEN_STRING,
        .pos = pos,
        .sv = l->sv,
    };

    const bool is_raw = (token.sv.data[-1] == '\\');
    while (l->sv.count) {
        if (is_raw) {
            if (*l->sv.data == '\n') {
                skip_whitespace(l);
                if (l->sv.count && *l->sv.data == '\\') {
                    next_char(l);
                    sb_push(&default_sb, '\n');
                    continue;
                } else {
                    break;
                }
            }

            sb_push(&default_sb, read_char(l));
            continue;
        }

        if (*l->sv.data == '"') {
            break;
        }

        if (*l->sv.data == '\\' && l->sv.count > 1 && l->sv.data[1] == '{') {
            next_char(l);
            token.kind = TOKEN_ISTRING;
            break;
        }

        if (!l->sv.count) {
            error_unterminated(l, begin, "string");
        }

        char ch = read_char(l);
        if (ch == '\\') {
            if (!l->sv.count) {
                error_unterminated(l, begin, "string");
            }

            Rune rune = 0;
            if (parse_rune_from_escape_sequence(l, &rune, begin, "string")) {
                sb_push_rune(&default_sb, rune);
                continue;
            }

            ch = *l->sv.data;
            if (!escape_char(&ch)) {
                error_invalid(l->pos, l->sv, "escape character");
            }
            next_char(l);
        }
        sb_push(&default_sb, ch);
    }

    if (!is_raw) {
        if (!l->sv.count) {
            error_unterminated(l, begin, "string");
        }
        next_char(l);
    }

    token.sv.count -= l->sv.count;
    token.as.string.count = default_sb.count - default_sb_count_save;
    token.as.string.data = arena_clone(&default_arena, default_sb.data + default_sb_count_save, token.as.string.count);
    default_sb.count = default_sb_count_save;
    l->inside_string_or_comment = false;
    l->make_next_newline = is_raw;
    return token;
}

static bool lexer_rune_is_ident(Lexer *l, size_t *count, bool allow_nonspacing_mark)
{
    if (!l->sv.count) {
        return false;
    }

    SV   sv = l->sv;
    Rune r = read_rune_from_sv(&sv);
    if (count) {
        *count = l->sv.count - sv.count;
    }

    if (rune_is_nonspacing_mark(r) && allow_nonspacing_mark) {
        return true;
    }
    return r == '_' || rune_is_alpha(r) || rune_is_number(r);
}

static bool lexer_read_if_rune_is_ident(Lexer *l, bool allow_nonspacing_mark)
{
    if (!l->sv.count) {
        return false;
    }

    size_t count = 0;
    if (!lexer_rune_is_ident(l, &count, allow_nonspacing_mark)) {
        return false;
    }

    sv_drop_mut(&l->sv, count);
    l->pos.col += count;
    return true;
}

static_assert(COUNT_TOKENS == 97, "");
Token lexer_iter(Lexer *l)
{
    skip_whitespace(l);

    Token token = {
        .pos = l->pos,
        .sv = l->sv,
        .newline = l->newline,
    };

    if (!l->sv.count) {
        return token;
    }

    if (isdigit(*l->sv.data)) {
        token.kind = TOKEN_INT;

        int         base = 10;
        const char *digit = "digit";
        if (*l->sv.data == '0' && peek_char(l, 1) == 'b') {
            base = 2;
            digit = "binary digit";
            next_char(l);
            next_char(l);
            while (l->sv.count > 0 && ((*l->sv.data >= '0' && *l->sv.data <= '1') || *l->sv.data == '_')) {
                next_char(l);
            }
        } else if (*l->sv.data == '0' && peek_char(l, 1) == 'o') {
            base = 8;
            digit = "octal digit";
            next_char(l);
            next_char(l);
            while (l->sv.count > 0 && ((*l->sv.data >= '0' && *l->sv.data <= '7') || *l->sv.data == '_')) {
                next_char(l);
            }
        } else if (*l->sv.data == '0' && peek_char(l, 1) == 'x') {
            base = 16;
            digit = "hexadecimal digit";
            next_char(l);
            next_char(l);
            while (l->sv.count > 0 && (isxdigit(*l->sv.data) || *l->sv.data == '_')) {
                next_char(l);
            }
        } else if (*l->sv.data == '0' && peek_char(l, 1) == 'h') {
            base = 16;
            digit = "hexadecimal digit";
            next_char(l);
            next_char(l);
            token.kind = TOKEN_FLOAT;
            while (l->sv.count > 0 && (isxdigit(*l->sv.data) || *l->sv.data == '_')) {
                next_char(l);
            }
        } else {
            next_char(l);
            while (l->sv.count > 0 && (isdigit(*l->sv.data) || *l->sv.data == '_')) {
                next_char(l);
            }

            if (peek_char(l, 0) == '.' && isdigit(peek_char(l, 1))) {
                next_char(l);
                next_char(l);
                token.kind = TOKEN_FLOAT;
                while (l->sv.count > 0 && (isdigit(*l->sv.data) || *l->sv.data == '_')) {
                    next_char(l);
                }
            }

            if (peek_char(l, 0) == 'e') {
                const char ahead = peek_char(l, 1);
                if (isdigit(ahead) || ahead == '-') {
                    next_char(l);
                    next_char(l);
                    token.kind = TOKEN_FLOAT;
                    while (l->sv.count > 0 && (isdigit(*l->sv.data) || *l->sv.data == '_')) {
                        next_char(l);
                    }
                }
            }
        }
        token.sv.count -= l->sv.count;

        if (l->sv.count && lexer_rune_is_ident(l, NULL, true)) {
            error_invalid(l->pos, l->sv, digit);
        }

        if (base != 10 && token.sv.count == 2) {
            error_token(EK_ERROR, token, "Numeric prefix without any following digits is not allowed");
            exit(1);
        }

        char *buffer = arena_alloc(&temp_arena, token.sv.count + 1);
        for (size_t i = (base != 10) * 2, j = 0; i < token.sv.count; i++) {
            const char it = token.sv.data[i];
            if (it != '_') {
                buffer[j++] = it;
            }
        }

        errno = 0;
        if (token.kind == TOKEN_FLOAT && base == 10) {
            token.as.f64 = strtod(buffer, NULL);
        } else {
#ifdef PLATFORM_X86_64_WINDOWS
            token.as.integer = strtoull(buffer, NULL, base);
#else
            token.as.integer = strtoul(buffer, NULL, base);
#endif // PLATFORM_X86_64_WINDOWS
        }
        arena_reset(&temp_arena, buffer);

        if (!errno || (token.kind == TOKEN_FLOAT && base == 10)) {
            return token;
        }

        error_parts(EK_ERROR, token.sv, token.pos, "Number '" SV_Fmt "' is too large", SV_Arg(token.sv));
        exit(1);
    }

    if (lexer_read_if_rune_is_ident(l, false)) {
        while (lexer_read_if_rune_is_ident(l, true));
        token.sv.count -= l->sv.count;

        if (sv_match(token.sv, "true")) {
            token.kind = TOKEN_BOOL;
            token.as.integer = true;
        } else if (sv_match(token.sv, "false")) {
            token.kind = TOKEN_BOOL;
            token.as.integer = false;
        } else if (sv_match(token.sv, "null")) {
            token.kind = TOKEN_NULL;
        } else if (sv_match(token.sv, "map")) {
            token.kind = TOKEN_MAP;
        } else if (sv_match(token.sv, "enum")) {
            token.kind = TOKEN_ENUM;
        } else if (sv_match(token.sv, "trait")) {
            token.kind = TOKEN_TRAIT;
        } else if (sv_match(token.sv, "union")) {
            token.kind = TOKEN_UNION;
        } else if (sv_match(token.sv, "struct")) {
            token.kind = TOKEN_STRUCT;
        } else if (sv_match(token.sv, "range")) {
            token.kind = TOKEN_RANGE;
        } else if (sv_match(token.sv, "sizeof")) {
            token.kind = TOKEN_SIZEOF;
        } else if (sv_match(token.sv, "typeof")) {
            token.kind = TOKEN_TYPEOF;
        } else if (sv_match(token.sv, "offsetof")) {
            token.kind = TOKEN_OFFSETOF;
        } else if (sv_match(token.sv, "inline")) {
            token.kind = TOKEN_INLINE;
        } else if (sv_match(token.sv, "distinct")) {
            token.kind = TOKEN_DISTINCT;
        } else if (sv_match(token.sv, "operator")) {
            token.kind = TOKEN_OPERATOR;
        } else if (sv_match(token.sv, "if")) {
            token.kind = TOKEN_IF;
        } else if (sv_match(token.sv, "then")) {
            token.kind = TOKEN_THEN;
        } else if (sv_match(token.sv, "else")) {
            token.kind = TOKEN_ELSE;
        } else if (sv_match(token.sv, "for")) {
            token.kind = TOKEN_FOR;
        } else if (sv_match(token.sv, "case")) {
            token.kind = TOKEN_CASE;
        } else if (sv_match(token.sv, "defer")) {
            token.kind = TOKEN_DEFER;
        } else if (sv_match(token.sv, "break")) {
            token.kind = TOKEN_BREAK;
        } else if (sv_match(token.sv, "continue")) {
            token.kind = TOKEN_CONTINUE;
        } else if (sv_match(token.sv, "return")) {
            token.kind = TOKEN_RETURN;
        } else if (sv_match(token.sv, "extern")) {
            token.kind = TOKEN_EXTERN;
        } else {
            token.kind = TOKEN_IDENT;
        }

        return token;
    }

    switch (read_char(l)) {
    case ';':
        token.kind = TOKEN_EOL;
        break;

    case '.':
        if (match_char(l, '.')) {
            if (match_char(l, '.')) {
                token.kind = TOKEN_SPREAD;
            } else {
                token.kind = TOKEN_SLICE;
            }
        } else {
            token.kind = TOKEN_DOT;
        }
        break;

    case ':':
        token.kind = TOKEN_COLON;
        break;

    case ',':
        token.kind = TOKEN_COMMA;
        break;

    case '$':
        token.kind = TOKEN_DOLLAR;
        break;

    case '?':
        token.kind = TOKEN_QUESTION;
        break;

    case '(':
        token.kind = TOKEN_LPAREN;
        break;

    case ')':
        token.kind = TOKEN_RPAREN;
        break;

    case '{':
        token.kind = TOKEN_LBRACE;
        break;

    case '}':
        token.kind = TOKEN_RBRACE;
        break;

    case '[':
        token.kind = TOKEN_LBRACKET;
        if (l->after_operator_keyword) {
            if (match_char(l, ']')) {
                token.kind = TOKEN_OPERATOR_INDEX;
            } else if (sv_has_prefix(l->sv, sv_from_cstr("..]"))) {
                sv_drop_mut(&l->sv, 3);
                l->pos.col += 3;
                token.kind = TOKEN_OPERATOR_SLICE;
            }
            l->after_operator_keyword = false;
        }
        break;

    case ']':
        token.kind = TOKEN_RBRACKET;
        break;

    case '\'':
        token.kind = TOKEN_CHAR;
        token.as.integer = next_rune_with_parsed_escape(l, token.pos, "character");
        if (!match_char(l, '\'')) {
            error_unterminated(l, token.pos, "character");
        }
        break;

    case '"':
    case '\\':
        token = lexer_get_string(l, token.pos, token.pos);
        token.newline = l->newline;
        token.sv.data--;
        token.sv.count++;
        return token;

    case '+':
        token.kind = TOKEN_ADD;
        if (match_char(l, '=')) {
            token.kind = TOKEN_ADD_SET;
        }
        break;

    case '-':
        token.kind = TOKEN_SUB;
        if (match_char(l, '>')) {
            token.kind = TOKEN_ARROW;
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_SUB_SET;
        }
        break;

    case '*':
        token.kind = TOKEN_MUL;
        if (match_char(l, '=')) {
            token.kind = TOKEN_MUL_SET;
        }
        break;

    case '/':
        token.kind = TOKEN_DIV;
        if (match_char(l, '=')) {
            token.kind = TOKEN_DIV_SET;
        }
        break;

    case '%':
        token.kind = TOKEN_MOD;
        if (match_char(l, '=')) {
            token.kind = TOKEN_MOD_SET;
        }
        break;

    case '|':
        token.kind = TOKEN_BOR;
        if (match_char(l, '|')) {
            token.kind = TOKEN_LOR;
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_BOR_SET;
        }
        break;

    case '&':
        token.kind = TOKEN_BAND;
        if (match_char(l, '&')) {
            token.kind = TOKEN_LAND;
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_BAND_SET;
        }
        break;

    case '^':
        token.kind = TOKEN_BXOR;
        if (match_char(l, '^')) {
            token.kind = TOKEN_LXOR;
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_BXOR_SET;
        }
        break;

    case '~':
        token.kind = TOKEN_BNOT;
        break;

    case '!':
        if (match_char(l, '=')) {
            token.kind = TOKEN_NE;
        } else {
            token.kind = TOKEN_LNOT;
        }
        break;

    case '>':
        if (match_char(l, '>')) {
            token.kind = TOKEN_SHR;
            if (match_char(l, '=')) {
                token.kind = TOKEN_SHR_SET;
            }
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_GE;
        } else {
            token.kind = TOKEN_GT;
        }
        break;

    case '<':
        if (match_char(l, '<')) {
            token.kind = TOKEN_SHL;
            if (match_char(l, '=')) {
                token.kind = TOKEN_SHL_SET;
            }
        } else if (match_char(l, '=')) {
            token.kind = TOKEN_LE;
            if (l->after_operator_keyword) {
                if (match_char(l, '>')) {
                    token.kind = TOKEN_OPERATOR_CMP;
                }
                l->after_operator_keyword = false;
            }
        } else {
            token.kind = TOKEN_LT;
        }
        break;

    case '=':
        if (match_char(l, '=')) {
            token.kind = TOKEN_EQ;
        } else {
            token.kind = TOKEN_SET;
        }
        break;

    case '@':
        if (lexer_read_if_rune_is_ident(l, false)) {
            while (lexer_read_if_rune_is_ident(l, true));
        }
        token.sv.count -= l->sv.count;

        if (sv_match(token.sv, "@hash") || sv_match(token.sv, "@format")) {
            token.kind = TOKEN_IDENT;
        } else {
            error_parts(EK_ERROR, token.sv, token.pos, "Invalid hook method '" SV_Fmt "'", SV_Arg(token.sv));
            exit(1);
        }
        return token;

    case '#':
        if (lexer_read_if_rune_is_ident(l, false)) {
            while (lexer_read_if_rune_is_ident(l, true));
        }
        token.sv.count -= l->sv.count;

        if (sv_match(token.sv, "#if")) {
            token.kind = TOKEN_DIRECTIVE_IF;
        } else if (sv_match(token.sv, "#assert")) {
            token.kind = TOKEN_DIRECTIVE_ASSERT;
        } else if (sv_match(token.sv, "#link")) {
            token.kind = TOKEN_DIRECTIVE_LINK;
        } else if (sv_match(token.sv, "#embed")) {
            token.kind = TOKEN_DIRECTIVE_EMBED;
        } else if (sv_match(token.sv, "#import")) {
            token.kind = TOKEN_DIRECTIVE_IMPORT;
        } else if (sv_match(token.sv, "#atomic")) {
            token.kind = TOKEN_DIRECTIVE_ATOMIC;
        } else if (sv_match(token.sv, "#static")) {
            token.kind = TOKEN_DIRECTIVE_STATIC;
        } else if (sv_match(token.sv, "#thread")) {
            token.kind = TOKEN_DIRECTIVE_THREAD;
        } else if (sv_match(token.sv, "#private")) {
            token.kind = TOKEN_DIRECTIVE_PRIVATE;
        } else if (sv_match(token.sv, "#linkopt")) {
            token.kind = TOKEN_DIRECTIVE_LINKOPT;
        } else if (sv_match(token.sv, "#library")) {
            token.kind = TOKEN_DIRECTIVE_LIBRARY;
        } else if (sv_match(token.sv, "#reference")) {
            token.kind = TOKEN_DIRECTIVE_REFERENCE;
        } else if (sv_match(token.sv, "#location")) {
            token.kind = TOKEN_DIRECTIVE_LOCATION;
        } else if (sv_match(token.sv, "#caller_location")) {
            token.kind = TOKEN_DIRECTIVE_CALLER_LOCATION;
        } else if (sv_match(token.sv, "#main")) {
            token.kind = TOKEN_DIRECTIVE_MAIN;
        } else if (sv_match(token.sv, "#platform")) {
            token.kind = TOKEN_DIRECTIVE_PLATFORM;
        } else {
            error_parts(EK_ERROR, token.sv, token.pos, "Invalid compile time directive '" SV_Fmt "'", SV_Arg(token.sv));
            exit(1);
        }
        return token;

    default:
        error_invalid(token.pos, token.sv, "character");
        break;
    }

    token.sv.count -= l->sv.count;
    return token;
}

#ifdef PROFILING
size_t total_lines_processed;
#endif // PROFILING
