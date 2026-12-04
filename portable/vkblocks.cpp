#include "vkblocks.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"


typedef enum { F_IF, F_WHILE, F_FOR, F_TRY, F_FUNCTION } Kind;
typedef enum { INDENT_EXPLICIT, INDENT_PENDING, INDENT_INFERRED } IndentationState;

typedef struct {
    Kind kind;
    unsigned id;
    unsigned branch;
    int has_else;
    int in_catch;
    size_t line;
    size_t indentation;
    IndentationState indentation_state;
    char counter[64];
    char step[64];
} Frame;

typedef struct {
    char *data;
    size_t length, capacity;
    size_t *map;
    size_t map_length, map_capacity;
    Frame *frames;
    size_t depth, frame_capacity;
    unsigned counter;
    size_t line;
    char **labels;
    size_t label_count, label_capacity;
    char *error;
    size_t error_size;
    size_t *error_line;
    int failed;
} Ctx;

typedef struct {
    Ctx *c;
    const char *s;
    size_t pos;
} Parser;

#define MAX_BYTES (64u * 1024u * 1024u)

static int fail(Ctx *c, const char *format, ...) {
    if (!c->failed) {
        va_list args;
        va_start(args, format);
        vsnprintf(c->error, c->error_size, format, args);
        va_end(args);
        if (c->error_line) *c->error_line = c->line;
        c->failed = 1;
    }
    return 0;
}

static int emit_raw(Ctx *c, const char *text, size_t length) {
    if (c->length + length + 2 > MAX_BYTES) return fail(c, "expanded source exceeds limits.");
    if (c->length + length + 2 > c->capacity) {
        size_t capacity = c->capacity ? c->capacity : 1024;
        while (capacity < c->length + length + 2) capacity *= 2;
        char *grown = realloc(c->data, capacity);
        if (!grown) return fail(c, "out of memory.");
        c->data = grown;
        c->capacity = capacity;
    }
    if (c->map_length == c->map_capacity) {
        size_t capacity = c->map_capacity ? c->map_capacity * 2 : 128;
        size_t *grown = realloc(c->map, capacity * sizeof(*grown));
        if (!grown) return fail(c, "out of memory.");
        c->map = grown;
        c->map_capacity = capacity;
    }
    memcpy(c->data + c->length, text, length);
    c->length += length;
    c->data[c->length++] = '\n';
    c->data[c->length] = '\0';
    c->map[c->map_length++] = c->line;
    return 1;
}

static int emit(Ctx *c, const char *format, ...) {
    char small[512];
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int needed = vsnprintf(small, sizeof(small), format, args);
    va_end(args);
    int ok;
    if (needed < 0) ok = fail(c, "internal formatting error.");
    else if ((size_t)needed < sizeof(small)) ok = emit_raw(c, small, (size_t)needed);
    else {
        char *big = malloc((size_t)needed + 1);
        if (!big) ok = fail(c, "out of memory.");
        else {
            vsnprintf(big, (size_t)needed + 1, format, copy);
            ok = emit_raw(c, big, (size_t)needed);
            free(big);
        }
    }
    va_end(copy);
    return ok;
}

static int is_space(char ch) { return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f' || ch == '\r'; }
static int ident_start(char ch) { return isalpha((unsigned char)ch) || ch == '_'; }
static int ident_char(char ch) { return isalnum((unsigned char)ch) || ch == '_'; }

static int word_equals(const char *text, size_t length, const char *word) {
    size_t n = strlen(word);
    if (length != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)text[i]) != word[i]) return 0;
    return 1;
}

/* Returns a malloc'd statement without comments, advancing *pos past ';'. */
static char *next_statement(const char *s, size_t length, size_t *pos) {
    size_t start = *pos, i = start;
    int quoted = 0, done = 0;
    while (i < length) {
        char ch = s[i];
        if (quoted) {
            if (ch == '\\' && i + 1 < length) i++;
            else if (ch == '"') quoted = 0;
        } else if (ch == '"') quoted = 1;
        else if (ch == '#') { done = 1; break; }
        else if (ch == ';') break;
        i++;
    }
    size_t end = i;
    if (done) *pos = length;
    else *pos = i < length ? i + 1 : length;
    while (start < end && is_space(s[start])) start++;
    while (end > start && is_space(s[end - 1])) end--;
    char *statement = malloc(end - start + 1);
    if (!statement) return NULL;
    memcpy(statement, s + start, end - start);
    statement[end - start] = '\0';
    return statement;
}

/* Next whitespace-delimited token; quoted text stays in one token. */
static size_t next_token(const char *s, size_t *pos, size_t *start) {
    while (s[*pos] && is_space(s[*pos])) (*pos)++;
    if (!s[*pos]) return 0;
    *start = *pos;
    int quoted = 0;
    while (s[*pos] && (quoted || !is_space(s[*pos]))) {
        if (quoted) {
            if (s[*pos] == '\\' && s[*pos + 1]) (*pos)++;
            else if (s[*pos] == '"') quoted = 0;
        } else if (s[*pos] == '"') quoted = 1;
        (*pos)++;
    }
    return *pos - *start;
}

static size_t count_tokens(const char *s) {
    size_t pos = 0, start, count = 0;
    while (next_token(s, &pos, &start)) count++;
    return count;
}

static int prefixed_label_keyword(const char *text, size_t length) {
    if (length > 3 && (!strncmp(text, "vk_", 3) || !strncmp(text, "do_", 3) || !strncmp(text, "op_", 3))) {
        text += 3;
        length -= 3;
    }
    return word_equals(text, length, "label") || word_equals(text, length, "mark") ||
        word_equals(text, length, "anchor");
}

static int add_label(Ctx *c, const char *name, size_t length) {
    if (c->label_count == c->label_capacity) {
        size_t capacity = c->label_capacity ? c->label_capacity * 2 : 32;
        char **grown = realloc(c->labels, capacity * sizeof(*grown));
        if (!grown) return fail(c, "out of memory.");
        c->labels = grown;
        c->label_capacity = capacity;
    }
    char *copy = malloc(length + 1);
    if (!copy) return fail(c, "out of memory.");
    memcpy(copy, name, length);
    copy[length] = '\0';
    c->labels[c->label_count++] = copy;
    return 1;
}

static int is_label(const Ctx *c, const char *name, size_t length) {
    for (size_t i = 0; i < c->label_count; i++)
        if (strlen(c->labels[i]) == length && !memcmp(c->labels[i], name, length)) return 1;
    return 0;
}

static char *new_temp(Ctx *c) {
    char *name = malloc(24);
    if (name) snprintf(name, 24, "__vkt%u", ++c->counter);
    return name;
}

static void skip(Parser *p) { while (is_space(p->s[p->pos])) p->pos++; }

static int at_word(Parser *p, const char *word) {
    size_t n = strlen(word);
    if (!word_equals(p->s + p->pos, n, word) && 1) {
        /* word_equals compares exact length, so test the prefix manually */
    }
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)p->s[p->pos + i]) != word[i]) return 0;
    return !ident_char(p->s[p->pos + n]);
}

static char *dup_text(const char *text, size_t length) {
    char *copy = malloc(length + 1);
    if (!copy) return NULL;
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static char *parse_or(Parser *p);

static char *function_call(Parser *p, const char *name, size_t name_length) {
    Ctx *c = p->c;
    char **arguments = NULL;
    size_t count = 0, capacity = 0;
    int ok = 1;
    p->pos++;
    skip(p);
    if (p->s[p->pos] != ')') {
        while (ok) {
            if (count == 253) { ok = fail(c, "function call has too many arguments."); break; }
            char *value = parse_or(p);
            if (!value) { ok = 0; break; }
            char *temp = new_temp(c);
            if (!temp) { free(value); ok = fail(c, "out of memory."); break; }
            ok = emit(c, "set %s %s", temp, value);
            free(value);
            if (!ok) { free(temp); break; }
            if (count == capacity) {
                size_t next = capacity ? capacity * 2 : 4;
                char **grown = realloc(arguments, next * sizeof(*arguments));
                if (!grown) { free(temp); ok = fail(c, "out of memory."); break; }
                arguments = grown;
                capacity = next;
            }
            arguments[count++] = temp;
            skip(p);
            if (p->s[p->pos] != ',') break;
            p->pos++;
            skip(p);
            if (p->s[p->pos] == ')') { ok = fail(c, "expected an argument after ','."); break; }
        }
    }
    if (ok && p->s[p->pos] != ')') ok = fail(c, "expected ')' after function arguments.");
    if (ok) p->pos++;

    char *result = NULL, *temp = ok ? new_temp(c) : NULL;
    if (ok && !temp) ok = fail(c, "out of memory.");
    if (ok) {
        size_t length = 6 + strlen(temp) + name_length;
        for (size_t i = 0; i < count; i++) length += 2 + strlen(arguments[i]);
        char *instruction = malloc(length + 1);
        if (!instruction) ok = fail(c, "out of memory.");
        else {
            int written = snprintf(instruction, length + 1, "call %s %.*s", temp, (int)name_length, name);
            size_t used = (size_t)written;
            for (size_t i = 0; i < count; i++) {
                written = snprintf(instruction + used, length + 1 - used, " $%s", arguments[i]);
                used += (size_t)written;
            }
            ok = emit_raw(c, instruction, used);
            free(instruction);
        }
        if (ok) {
            result = malloc(strlen(temp) + 2);
            if (result) snprintf(result, strlen(temp) + 2, "$%s", temp);
            else fail(c, "out of memory.");
        }
    }
    free(temp);
    for (size_t i = 0; i < count; i++) free(arguments[i]);
    free(arguments);
    return result;
}

static char *binary(Parser *p, const char *op, char *left, char *right) {
    if (!left || !right) { free(left); free(right); return NULL; }
    char *temp = new_temp(p->c);
    char *result = NULL;
    if (temp && emit(p->c, "set %s %s", temp, left) && emit(p->c, "%s %s %s", op, temp, right)) {
        result = malloc(strlen(temp) + 2);
        if (result) snprintf(result, strlen(temp) + 2, "$%s", temp);
    }
    if (!result) fail(p->c, "out of memory.");
    free(temp); free(left); free(right);
    return result;
}

static char *unary(Parser *p, const char *op, char *operand) {
    if (!operand) return NULL;
    char *temp = new_temp(p->c);
    char *result = NULL;
    int ok = 0;
    if (temp) {
        if (!strcmp(op, "negate")) ok = emit(p->c, "set %s 0", temp) && emit(p->c, "subtract %s %s", temp, operand);
        else ok = emit(p->c, "set %s %s", temp, operand) && emit(p->c, "%s %s", op, temp);
    }
    if (ok) {
        result = malloc(strlen(temp) + 2);
        if (result) snprintf(result, strlen(temp) + 2, "$%s", temp);
    }
    if (!result) fail(p->c, "out of memory.");
    free(temp); free(operand);
    return result;
}

static char *parse_primary(Parser *p) {
    Ctx *c = p->c;
    skip(p);
    char ch = p->s[p->pos];
    if (ch == '(') {
        p->pos++;
        char *inner = parse_or(p);
        if (!inner) return NULL;
        skip(p);
        if (p->s[p->pos] != ')') { free(inner); fail(c, "expected ')' in expression."); return NULL; }
        p->pos++;
        return inner;
    }
    if (ch == '"') {
        size_t start = p->pos++;
        while (p->s[p->pos] && p->s[p->pos] != '"') {
            if (p->s[p->pos] == '\\' && p->s[p->pos + 1]) p->pos++;
            p->pos++;
        }
        if (p->s[p->pos] != '"') { fail(c, "unterminated text in expression."); return NULL; }
        p->pos++;
        return dup_text(p->s + start, p->pos - start);
    }
    if (isdigit((unsigned char)ch) || (ch == '.' && isdigit((unsigned char)p->s[p->pos + 1]))) {
        size_t start = p->pos;
        while (isdigit((unsigned char)p->s[p->pos])) p->pos++;
        if (p->s[p->pos] == '.') {
            p->pos++;
            while (isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        if ((p->s[p->pos] == 'e' || p->s[p->pos] == 'E') &&
                (isdigit((unsigned char)p->s[p->pos + 1]) ||
                 ((p->s[p->pos + 1] == '+' || p->s[p->pos + 1] == '-') && isdigit((unsigned char)p->s[p->pos + 2])))) {
            p->pos += 2;
            while (isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        return dup_text(p->s + start, p->pos - start);
    }
    int dollar = ch == '$';
    if (dollar) p->pos++;
    if (ident_start(p->s[p->pos])) {
        size_t start = p->pos;
        while (ident_char(p->s[p->pos])) p->pos++;
        size_t length = p->pos - start;
        skip(p);
        if (p->s[p->pos] == '(')
            return function_call(p, p->s + start - (dollar ? 1 : 0), length + (dollar ? 1 : 0));
        if (!dollar) {
            if (word_equals(p->s + start, length, "true")) return dup_text("1", 1);
            if (word_equals(p->s + start, length, "false")) return dup_text("0", 1);
            if (word_equals(p->s + start, length, "and") || word_equals(p->s + start, length, "or") ||
                    word_equals(p->s + start, length, "not")) {
                fail(c, "unexpected '%.*s' in expression.", (int)length, p->s + start);
                return NULL;
            }
        }
        char *name = malloc(length + 2);
        if (!name) { fail(c, "out of memory."); return NULL; }
        name[0] = '$';
        memcpy(name + 1, p->s + start, length);
        name[length + 1] = '\0';
        return name;
    }
    if (ch) fail(c, "unexpected '%c' in expression.", ch);
    else fail(c, "expression ended unexpectedly.");
    return NULL;
}

static char *parse_unary(Parser *p);

static char *parse_power(Parser *p) {
    char *base = parse_primary(p);
    if (!base) return NULL;
    skip(p);
    if (p->s[p->pos] == '*' && p->s[p->pos + 1] == '*') {
        p->pos += 2;
        return binary(p, "power", base, parse_unary(p));
    }
    return base;
}

static char *parse_unary(Parser *p) {
    skip(p);
    if (p->s[p->pos] == '-') {
        p->pos++;
        char *operand = parse_unary(p);
        if (!operand) return NULL;
        if (isdigit((unsigned char)operand[0]) || operand[0] == '.') {
            char *negative = malloc(strlen(operand) + 2);
            if (!negative) { free(operand); fail(p->c, "out of memory."); return NULL; }
            negative[0] = '-';
            strcpy(negative + 1, operand);
            free(operand);
            return negative;
        }
        return unary(p, "negate", operand);
    }
    if (p->s[p->pos] == '+') { p->pos++; return parse_unary(p); }
    return parse_power(p);
}

static char *parse_mul(Parser *p) {
    char *left = parse_unary(p);
    while (left) {
        skip(p);
        char ch = p->s[p->pos];
        const char *op = ch == '*' && p->s[p->pos + 1] != '*' ? "multiply" : ch == '/' ? "divide" : ch == '%' ? "modulo" : NULL;
        if (!op) break;
        p->pos++;
        left = binary(p, op, left, parse_unary(p));
    }
    return left;
}

static char *parse_add(Parser *p) {
    char *left = parse_mul(p);
    while (left) {
        skip(p);
        char ch = p->s[p->pos];
        if (ch != '+' && ch != '-') break;
        p->pos++;
        left = binary(p, ch == '+' ? "add" : "subtract", left, parse_mul(p));
    }
    return left;
}

static const char *comparison_operator(Parser *p, size_t *width) {
    skip(p);
    const char *s = p->s + p->pos;
    *width = 2;
    if (!strncmp(s, "==", 2)) return "equal";
    if (!strncmp(s, "!=", 2)) return "not_equal";
    if (!strncmp(s, "<=", 2)) return "less_equal";
    if (!strncmp(s, ">=", 2)) return "greater_equal";
    *width = 1;
    if (*s == '<') return "less";
    if (*s == '>') return "greater";
    return NULL;
}

static char *parse_cmp(Parser *p) {
    char *left = parse_add(p);
    if (!left) return NULL;
    size_t width;
    const char *op = comparison_operator(p, &width);
    if (!op) return left;
    char *previous = new_temp(p->c);
    char *current = new_temp(p->c);
    char *result = new_temp(p->c);
    int ok = previous && current && result;
    if (!ok) fail(p->c, "out of memory.");
    if (ok) ok = emit(p->c, "set %s %s", previous, left);
    free(left);
    while (ok && op) {
        p->pos += width;
        char *right = parse_add(p);
        if (!right) { ok = 0; break; }
        ok = emit(p->c, "set %s %s", current, right) &&
            emit(p->c, "set %s $%s", result, previous) &&
            emit(p->c, "%s %s $%s", op, result, current) &&
            emit(p->c, "unless $%s %s_end", result, result) &&
            emit(p->c, "set %s $%s", previous, current);
        free(right);
        if (ok) op = comparison_operator(p, &width);
    }
    if (ok) ok = emit(p->c, "label %s_end", result);
    char *operand = NULL;
    if (ok) {
        operand = malloc(strlen(result) + 2);
        if (operand) snprintf(operand, strlen(result) + 2, "$%s", result);
        else fail(p->c, "out of memory.");
    }
    free(previous);
    free(current);
    free(result);
    return operand;
}

static char *parse_not(Parser *p) {
    skip(p);
    if (at_word(p, "not") || (p->s[p->pos] == '!' && p->s[p->pos + 1] != '=')) {
        p->pos += p->s[p->pos] == '!' ? 1 : 3;
        return unary(p, "not", parse_not(p));
    }
    return parse_cmp(p);
}

static char *logical(Parser *p, char *left, int is_and, char *(*parse_right)(Parser *)) {
    char *temp = new_temp(p->c);
    if (!temp) { free(left); fail(p->c, "out of memory."); return NULL; }
    int ok = emit(p->c, "set %s %s", temp, left) &&
        emit(p->c, "not %s", temp) && emit(p->c, "not %s", temp) &&
        emit(p->c, "%s $%s %s_end", is_and ? "unless" : "if", temp, temp);
    free(left);
    char *right = ok ? parse_right(p) : NULL;
    if (right) {
        ok = emit(p->c, "set %s %s", temp, right) &&
            emit(p->c, "not %s", temp) && emit(p->c, "not %s", temp) &&
            emit(p->c, "label %s_end", temp);
        free(right);
    } else ok = 0;
    char *result = NULL;
    if (ok) {
        result = malloc(strlen(temp) + 2);
        if (result) snprintf(result, strlen(temp) + 2, "$%s", temp);
        else fail(p->c, "out of memory.");
    }
    free(temp);
    return result;
}

static char *parse_and(Parser *p) {
    char *left = parse_not(p);
    while (left) {
        skip(p);
        if (at_word(p, "and")) p->pos += 3;
        else if (p->s[p->pos] == '&' && p->s[p->pos + 1] == '&') p->pos += 2;
        else break;
        left = logical(p, left, 1, parse_not);
    }
    return left;
}

static char *parse_or(Parser *p) {
    char *left = parse_and(p);
    while (left) {
        skip(p);
        if (at_word(p, "or")) p->pos += 2;
        else if (p->s[p->pos] == '|' && p->s[p->pos + 1] == '|') p->pos += 2;
        else break;
        left = logical(p, left, 0, parse_and);
    }
    return left;
}

/* Compiles an expression to flat instructions and returns its operand text. */
static char *compile_expr(Ctx *c, const char *text) {
    Parser p = {c, text, 0};
    char *operand = parse_or(&p);
    if (!operand) return NULL;
    skip(&p);
    if (p.s[p.pos]) {
        free(operand);
        fail(c, "unexpected '%s' in expression.", p.s + p.pos);
        return NULL;
    }
    return operand;
}

static Frame *push_frame(Ctx *c, Kind kind) {
    if (c->depth == c->frame_capacity) {
        size_t capacity = c->frame_capacity ? c->frame_capacity * 2 : 16;
        Frame *grown = realloc(c->frames, capacity * sizeof(*grown));
        if (!grown) { fail(c, "out of memory."); return NULL; }
        c->frames = grown;
        c->frame_capacity = capacity;
    }
    Frame *frame = &c->frames[c->depth++];
    memset(frame, 0, sizeof(*frame));
    frame->kind = kind;
    frame->id = ++c->counter;
    frame->line = c->line;
    return frame;
}

static Frame *top_frame(Ctx *c, Kind kind, const char *keyword) {
    if (!c->depth || c->frames[c->depth - 1].kind != kind) {
        fail(c, "'%s' does not match an open block.", keyword);
        return NULL;
    }
    return &c->frames[c->depth - 1];
}

static Frame *loop_frame(Ctx *c, const char *keyword) {
    for (size_t i = c->depth; i > 0; i--)
        if (c->frames[i - 1].kind == F_WHILE || c->frames[i - 1].kind == F_FOR) return &c->frames[i - 1];
    fail(c, "'%s' must appear inside a while or for loop.", keyword);
    return NULL;
}

static int emit_branch_test(Ctx *c, const char *expression, const Frame *frame) {
    char *operand = compile_expr(c, expression);
    if (!operand) return 0;
    int ok = emit(c, "unless %s __vk%u_b%u", operand, frame->id, frame->branch);
    free(operand);
    return ok;
}

static int valid_identifier(const char *text, size_t length) {
    if (!length || !ident_start(text[0])) return 0;
    for (size_t i = 1; i < length; i++) if (!ident_char(text[i])) return 0;
    return 1;
}

static int store_operand(Ctx *c, char *destination, size_t size, const char *operand) {
    if (strlen(operand) >= size) return fail(c, "expression is too long here; assign it to a variable first.");
    strcpy(destination, operand);
    return 1;
}

static int start_for(Ctx *c, const char *rest) {
    size_t pos = 0, start = 0;
    size_t var_length = next_token(rest, &pos, &start);
    const char *var = rest + start;
    if (!valid_identifier(var, var_length)) return fail(c, "for needs a loop variable name.");
    char name[128];
    if (var_length >= sizeof(name)) return fail(c, "loop variable name is too long.");
    memcpy(name, var, var_length);
    name[var_length] = '\0';
    size_t keyword_length = next_token(rest, &pos, &start);
    if (!word_equals(rest + start, keyword_length, "in")) return fail(c, "expected 'in' after the for variable.");
    while (is_space(rest[pos])) pos++;
    const char *source = rest + pos;
    Frame *frame = push_frame(c, F_FOR);
    if (!frame) return 0;
    unsigned id = frame->id;
    if (!strncmp(source, "range", 5) && (source[5] == '(' || is_space(source[5]))) {
        const char *args = source + 5;
        while (is_space(*args)) args++;
        char *parts[3] = {NULL, NULL, NULL};
        size_t count = 0;
        int ok = 1;
        if (*args == '(') {
            size_t depth = 0, begin = 1, i = 0;
            int quoted = 0;
            size_t length = strlen(args);
            for (i = 0; i < length && ok; i++) {
                char ch = args[i];
                if (quoted) { if (ch == '\\') i++; else if (ch == '"') quoted = 0; continue; }
                if (ch == '"') quoted = 1;
                else if (ch == '(') depth++;
                else if (ch == ')' || (ch == ',' && depth == 1)) {
                    if (ch == ')') { if (--depth == 0) { if (i + 1 != length) ok = fail(c, "unexpected text after range(...)."); } }
                    if (ok && (ch == ',' || depth == 0)) {
                        if (count == 3) { ok = fail(c, "range takes at most three arguments."); break; }
                        parts[count++] = dup_text(args + begin, i - begin);
                        begin = i + 1;
                    }
                    if (depth == 0) break;
                }
            }
            if (ok && depth != 0) ok = fail(c, "range( is missing ')'.");
        } else {
            size_t apos = 0, astart, alen;
            while ((alen = next_token(args, &apos, &astart))) {
                if (count == 3) { ok = fail(c, "range takes at most three arguments."); break; }
                parts[count++] = dup_text(args + astart, alen);
            }
        }
        if (ok && (count < 1 || count > 3)) ok = fail(c, "range needs one to three arguments.");
        char *values[3] = {NULL, NULL, NULL};
        for (size_t i = 0; ok && i < count; i++) {
            if (!parts[i]) ok = fail(c, "out of memory.");
            else if (!(values[i] = compile_expr(c, parts[i]))) ok = 0;
        }
        if (ok) {
            const char *begin = count > 1 ? values[0] : "0";
            const char *finish = count > 1 ? values[1] : values[0];
            const char *step = count > 2 ? values[2] : "1";
            snprintf(frame->step, sizeof(frame->step), "$__vk%u_s", id);
            if (ok) ok = store_operand(c, frame->counter, sizeof(frame->counter), name);
            if (ok) ok = emit(c, "set __vk%u_s %s", id, step) && emit(c, "set __vk%u_e %s", id, finish) &&
                emit(c, "set __vk%u_p $__vk%u_s", id, id) && emit(c, "equal __vk%u_p 0", id) &&
                emit(c, "unless $__vk%u_p __vk%u_v", id, id) && emit(c, "throw \"range step must not be zero.\"") &&
                emit(c, "label __vk%u_v", id) && emit(c, "set __vk%u_p $__vk%u_s", id, id) &&
                emit(c, "greater __vk%u_p 0", id) && emit(c, "set %s %s", name, begin) &&
                emit(c, "label __vk%u_t", id) && emit(c, "set __vk%u_c $%s", id, name) &&
                emit(c, "if $__vk%u_p __vk%u_pos", id, id) &&
                emit(c, "greater __vk%u_c $__vk%u_e", id, id) && emit(c, "jump __vk%u_chk", id) &&
                emit(c, "label __vk%u_pos", id) && emit(c, "less __vk%u_c $__vk%u_e", id, id) &&
                emit(c, "label __vk%u_chk", id) &&
                emit(c, "unless $__vk%u_c __vk%u_x", id, id);
        }
        for (size_t i = 0; i < 3; i++) { free(parts[i]); free(values[i]); }
        return ok;
    }
    char *list = compile_expr(c, source);
    if (!list) return 0;
    snprintf(frame->counter, sizeof(frame->counter), "__vk%u_i", id);
    snprintf(frame->step, sizeof(frame->step), "1");
    int ok = emit(c, "set __vk%u_l %s", id, list) && emit(c, "set __vk%u_n $__vk%u_l", id, id) &&
        emit(c, "length __vk%u_n", id) && emit(c, "set __vk%u_i 0", id) && emit(c, "set %s 0", name) &&
        emit(c, "label __vk%u_t", id) && emit(c, "set __vk%u_c $__vk%u_i", id, id) &&
        emit(c, "less __vk%u_c $__vk%u_n", id, id) && emit(c, "unless $__vk%u_c __vk%u_x", id, id) &&
        emit(c, "list_get %s $__vk%u_l $__vk%u_i", name, id, id);
    free(list);
    return ok;
}

static int parallel_assignment(Ctx *c, const char *stmt) {
    size_t position = 0;
    if (!ident_start(stmt[position])) return 0;
    while (ident_char(stmt[position])) position++;
    while (is_space(stmt[position])) position++;
    if (stmt[position] != ',') return 0;

    struct Item { char *name; char *temp; };
    Item *items = NULL;
    size_t count = 0, capacity = 0;
    position = 0;
    int ok = 1;
    while (ok) {
        while (is_space(stmt[position])) position++;
        size_t start = position;
        if (!ident_start(stmt[position])) { ok = fail(c, "multiple assignment needs variable names."); break; }
        while (ident_char(stmt[position])) position++;
        if (count == capacity) {
            size_t next = capacity ? capacity * 2 : 4;
            Item *grown = realloc(items, next * sizeof(*items));
            if (!grown) { ok = fail(c, "out of memory."); break; }
            items = grown;
            capacity = next;
        }
        items[count].name = dup_text(stmt + start, position - start);
        items[count].temp = NULL;
        if (!items[count].name) { ok = fail(c, "out of memory."); break; }
        count++;
        while (is_space(stmt[position])) position++;
        if (stmt[position] == '=') { position++; break; }
        if (stmt[position] != ',') { ok = fail(c, "multiple assignment needs '='."); break; }
        position++;
    }

    size_t value_count = 0, start = position, depth = 0;
    int quoted = 0;
    while (ok) {
        char ch = stmt[position];
        if (quoted && ch == '\\' && stmt[position + 1]) { position += 2; continue; }
        if (ch == '"') quoted = !quoted;
        else if (!quoted && ch == '(') depth++;
        else if (!quoted && ch == ')' && depth) depth--;
        if (!ch || (!quoted && !depth && ch == ',')) {
            if (value_count >= count) { ok = fail(c, "multiple assignment needs the same number of names and values."); break; }
            char *expression = dup_text(stmt + start, position - start);
            char *operand = expression ? compile_expr(c, expression) : NULL;
            if (!expression) ok = fail(c, "out of memory.");
            else if (!operand) ok = 0;
            if (ok) {
                items[value_count].temp = new_temp(c);
                if (!items[value_count].temp) ok = fail(c, "out of memory.");
                else ok = emit(c, "set %s %s", items[value_count].temp, operand);
            }
            free(expression);
            free(operand);
            value_count++;
            if (!ch) break;
            start = position + 1;
        }
        if (!ch) break;
        position++;
    }
    if (ok && value_count != count) ok = fail(c, "multiple assignment needs the same number of names and values.");
    for (size_t i = 0; ok && i < count; i++)
        ok = emit(c, "set %s $%s", items[i].name, items[i].temp);
    for (size_t i = 0; i < count; i++) { free(items[i].name); free(items[i].temp); }
    free(items);
    return ok ? 1 : -1;
}

static int assignment(Ctx *c, const char *stmt) {
    int parallel = parallel_assignment(c, stmt);
    if (parallel) return parallel;
    size_t i = 0;
    if (!ident_start(stmt[0])) return 0;
    while (ident_char(stmt[i])) i++;
    size_t name_length = i;
    while (is_space(stmt[i])) i++;
    const char *op = NULL;
    size_t width = 0;
    if (!stmt[i]) return 0;
    if (stmt[i] == '=' && stmt[i + 1] != '=') { op = "set"; width = 1; }
    else if (stmt[i + 1] == '=' && stmt[i + 2] != '=') {  /* stmt[i] != 0, so i+1 is in range */
        switch (stmt[i]) {
            case '+': op = "add"; break;
            case '-': op = "subtract"; break;
            case '*': op = "multiply"; break;
            case '/': op = "divide"; break;
            case '%': op = "modulo"; break;
            default: break;
        }
        width = 2;
    }
    if (!op) return 0;
    char *name = dup_text(stmt, name_length);
    char *operand = name ? compile_expr(c, stmt + i + width) : NULL;
    int ok = operand && emit(c, "%s %s %s", op, name, operand);
    if (!name) fail(c, "out of memory.");
    free(name);
    free(operand);
    return ok ? 1 : -1;
}

static int start_structured_function(Ctx *c, const char *rest) {
    size_t position = 0;
    if (!ident_start(rest[position])) return fail(c, "function needs a name.");
    while (ident_char(rest[position])) position++;
    size_t name_length = position;
    while (is_space(rest[position])) position++;
    if (rest[position] != '(') {
        if (!push_frame(c, F_FUNCTION)) return 0;
        return emit(c, "function %s", rest);
    }

    size_t capacity = strlen(rest) + 10;
    char *instruction = malloc(capacity);
    if (!instruction) return fail(c, "out of memory.");
    int written = snprintf(instruction, capacity, "function %.*s", (int)name_length, rest);
    size_t used = (size_t)written;
    position++;
    while (is_space(rest[position])) position++;
    int ok = 1;
    if (rest[position] != ')') {
        while (ok) {
            size_t start = position;
            if (!ident_start(rest[position])) { ok = fail(c, "function needs parameter names."); break; }
            while (ident_char(rest[position])) position++;
            written = snprintf(instruction + used, capacity - used, " %.*s", (int)(position - start), rest + start);
            used += (size_t)written;
            while (is_space(rest[position])) position++;
            if (rest[position] != ',') break;
            position++;
            while (is_space(rest[position])) position++;
            if (rest[position] == ')') { ok = fail(c, "expected a parameter after ','."); break; }
        }
    }
    if (ok && rest[position] != ')') ok = fail(c, "expected ')' after function parameters.");
    if (ok) {
        position++;
        while (is_space(rest[position])) position++;
        if (rest[position]) ok = fail(c, "unexpected text after function parameters.");
    }
    if (ok) ok = push_frame(c, F_FUNCTION) && emit_raw(c, instruction, used);
    free(instruction);
    return ok;
}

static int statement(Ctx *c, char *stmt) {
    if (!*stmt) return 1;
    size_t statement_length = strlen(stmt);
    int has_colon = statement_length && stmt[statement_length - 1] == ':';
    static const char *const block_words[] = {"if", "elif", "else", "while", "for", "try", "catch", "function", "fn", NULL};
    size_t pos = 0, start;
    size_t first_length = next_token(stmt, &pos, &start);
    if (first_length > 1 && stmt[start + first_length - 1] == ':' && !stmt[pos]) {
        for (size_t i = 0; block_words[i]; i++) {
            if (word_equals(stmt + start, first_length - 1, block_words[i])) {
                stmt[start + --first_length] = '\0';
                pos = start + first_length;
                break;
            }
        }
    }
    size_t ntok = count_tokens(stmt);
    char keyword[24];
    size_t kw = first_length < sizeof(keyword) ? first_length : sizeof(keyword) - 1;
    for (size_t i = 0; i < kw; i++) keyword[i] = (char)tolower((unsigned char)stmt[start + i]);
    keyword[kw] = '\0';
    if (first_length >= sizeof(keyword)) keyword[0] = '\0';

    for (size_t i = 0; block_words[i]; i++) {
        if (!strcmp(keyword, block_words[i])) {
            size_t length = strlen(stmt);
            if (length && stmt[length - 1] == ':') {
                stmt[--length] = '\0';
                while (length && is_space(stmt[length - 1])) stmt[--length] = '\0';
            }
            ntok = count_tokens(stmt);
            break;
        }
    }
    const char *rest = stmt + pos;
    while (is_space(*rest)) rest++;
    size_t second_pos = pos, second_start, second_length = next_token(stmt, &second_pos, &second_start);
    size_t third_start, third_length = 0;
    if (second_length) third_length = next_token(stmt, &second_pos, &third_start);
    Frame *frame;

    if (has_colon && (!strcmp(keyword, "function") || !strcmp(keyword, "fn")))
        return start_structured_function(c, rest);
    if ((!strcmp(keyword, "end_function") || !strcmp(keyword, "end_fn")) &&
            c->depth && c->frames[c->depth - 1].kind == F_FUNCTION) {
        if (*rest) return fail(c, "end_function takes no operands.");
        c->depth--;
        return emit_raw(c, "end_function", strlen("end_function"));
    }

    if (!strcmp(keyword, "if") && !(ntok == 3 && is_label(c, stmt + third_start, third_length))) {
        if (!*rest) return fail(c, "if needs a condition.");
        if (!(frame = push_frame(c, F_IF))) return 0;
        return emit_branch_test(c, rest, frame);
    }
    if (!strcmp(keyword, "elif")) {
        if (!(frame = top_frame(c, F_IF, "elif"))) return 0;
        if (frame->has_else) return fail(c, "elif cannot follow else.");
        if (!*rest) return fail(c, "elif needs a condition.");
        if (!emit(c, "jump __vk%u_e", frame->id) || !emit(c, "label __vk%u_b%u", frame->id, frame->branch)) return 0;
        frame->branch++;
        return emit_branch_test(c, rest, frame);
    }
    if (!strcmp(keyword, "else")) {
        if (*rest) return fail(c, "else takes no operands; use elif for another condition.");
        if (!(frame = top_frame(c, F_IF, "else"))) return 0;
        if (frame->has_else) return fail(c, "if already has an else.");
        frame->has_else = 1;
        if (!emit(c, "jump __vk%u_e", frame->id) || !emit(c, "label __vk%u_b%u", frame->id, frame->branch)) return 0;
        frame->branch++;
        return 1;
    }
    if (!strcmp(keyword, "end_if")) {
        if (!(frame = top_frame(c, F_IF, "end_if"))) return 0;
        unsigned id = frame->id, branch = frame->branch;
        int has_else = frame->has_else;
        c->depth--;
        if (!has_else && !emit(c, "label __vk%u_b%u", id, branch)) return 0;
        return emit(c, "label __vk%u_e", id);
    }
    if (!strcmp(keyword, "while")) {
        if (!*rest) return fail(c, "while needs a condition.");
        if (!(frame = push_frame(c, F_WHILE))) return 0;
        unsigned id = frame->id;
        char *operand;
        if (!emit(c, "label __vk%u_t", id)) return 0;
        if (!(operand = compile_expr(c, rest))) return 0;
        int ok = emit(c, "unless %s __vk%u_x", operand, id);
        free(operand);
        return ok;
    }
    if (!strcmp(keyword, "end_while")) {
        if (!(frame = top_frame(c, F_WHILE, "end_while"))) return 0;
        unsigned id = frame->id;
        c->depth--;
        return emit(c, "jump __vk%u_t", id) && emit(c, "label __vk%u_x", id);
    }
    if (!strcmp(keyword, "for")) return start_for(c, rest);
    if (!strcmp(keyword, "end_for")) {
        if (!(frame = top_frame(c, F_FOR, "end_for"))) return 0;
        unsigned id = frame->id;
        char counter[64], step[64];
        memcpy(counter, frame->counter, sizeof(counter));
        memcpy(step, frame->step, sizeof(step));
        c->depth--;
        return emit(c, "label __vk%u_n", id) && emit(c, "add %s %s", counter, step) &&
            emit(c, "jump __vk%u_t", id) && emit(c, "label __vk%u_x", id);
    }
    if (!strcmp(keyword, "break") || !strcmp(keyword, "continue")) {
        if (*rest) return fail(c, "%s takes no operands.", keyword);
        if (!(frame = loop_frame(c, keyword))) return 0;
        const char *branch = "jump";
        for (Frame *inner = frame + 1; inner < c->frames + c->depth; inner++)
            if (inner->kind == F_TRY && !inner->in_catch) { branch = "leave"; break; }
        if (!strcmp(keyword, "break")) return emit(c, "%s __vk%u_x", branch, frame->id);
        return emit(c, frame->kind == F_FOR ? "%s __vk%u_n" : "%s __vk%u_t", branch, frame->id);
    }
    if (!strcmp(keyword, "try") && ntok == 1) {
        if (!(frame = push_frame(c, F_TRY))) return 0;
        return emit(c, "set __vk%u_err \"\"", frame->id) && emit(c, "try __vk%u_c __vk%u_err", frame->id, frame->id);
    }
    if (!strcmp(keyword, "catch")) {
        if (!(frame = top_frame(c, F_TRY, "catch"))) return 0;
        if (frame->in_catch) return fail(c, "try already has a catch.");
        if (ntok > 2 || (ntok == 2 && !valid_identifier(rest, strlen(rest))))
            return fail(c, "catch takes at most one variable name.");
        frame->in_catch = 1;
        if (!emit(c, "end_try") || !emit(c, "jump __vk%u_e", frame->id) || !emit(c, "label __vk%u_c", frame->id)) return 0;
        return ntok == 2 ? emit(c, "set %s $__vk%u_err", rest, frame->id) : 1;
    }
    if (!strcmp(keyword, "end_try") && c->depth && c->frames[c->depth - 1].kind == F_TRY) {
        frame = &c->frames[c->depth - 1];
        if (!frame->in_catch) return fail(c, "try needs a catch.");
        unsigned id = frame->id;
        c->depth--;
        return emit(c, "label __vk%u_e", id);
    }

    int assigned = assignment(c, stmt);
    if (assigned) return assigned > 0;
    if (ntok > 1 && (!strcmp(keyword, "return") || !strcmp(keyword, "out") || !strcmp(keyword, "print") || !strcmp(keyword, "throw"))) {
        if (ntok == 2 && *rest != '(') return emit_raw(c, stmt, strlen(stmt));
        char *operand = compile_expr(c, rest);
        if (!operand) return 0;
        int ok = emit(c, "%s %s", keyword, operand);
        free(operand);
        return ok;
    }
    return emit_raw(c, stmt, strlen(stmt));
}

static int statement_word_is(const char *stmt, const char *word) {
    size_t pos = 0, start = 0;
    size_t length = next_token(stmt, &pos, &start);
    if (length && stmt[start + length - 1] == ':') length--;
    return word_equals(stmt + start, length, word);
}

static int closes_frame(const Frame *frame, const char *stmt) {
    return (frame->kind == F_IF && statement_word_is(stmt, "end_if")) ||
        (frame->kind == F_WHILE && statement_word_is(stmt, "end_while")) ||
        (frame->kind == F_FOR && statement_word_is(stmt, "end_for")) ||
        (frame->kind == F_TRY && statement_word_is(stmt, "end_try")) ||
        (frame->kind == F_FUNCTION && (statement_word_is(stmt, "end_function") || statement_word_is(stmt, "end_fn")));
}

static int continues_frame(const Frame *frame, const char *stmt) {
    return (frame->kind == F_IF && (statement_word_is(stmt, "elif") || statement_word_is(stmt, "else"))) ||
        (frame->kind == F_TRY && statement_word_is(stmt, "catch"));
}

static int close_indented_frame(Ctx *c) {
    const char *closer = c->frames[c->depth - 1].kind == F_IF ? "end_if" :
        c->frames[c->depth - 1].kind == F_WHILE ? "end_while" :
        c->frames[c->depth - 1].kind == F_FOR ? "end_for" :
        c->frames[c->depth - 1].kind == F_TRY ? "end_try" : "end_function";
    char text[16];
    snprintf(text, sizeof(text), "%s", closer);
    return statement(c, text);
}

static int prepare_indentation(Ctx *c, size_t indentation, const char *stmt) {
    while (c->depth) {
        Frame *frame = &c->frames[c->depth - 1];
        if (frame->indentation_state == INDENT_PENDING) {
            frame->indentation_state = indentation > frame->indentation ? INDENT_INFERRED : INDENT_EXPLICIT;
        }
        if (frame->indentation_state != INDENT_INFERRED || indentation > frame->indentation ||
                closes_frame(frame, stmt) ||
                (indentation == frame->indentation && continues_frame(frame, stmt))) break;
        if (!close_indented_frame(c)) return 0;
    }
    return 1;
}

int vk_blocks_desugar(const char *source, size_t length, char **output, size_t *output_length,
        size_t **line_map, size_t *line_count, char *error, size_t error_size) {
    Ctx c;
    memset(&c, 0, sizeof(c));
    c.error = error;
    c.error_size = error_size;
    if (error_size) error[0] = '\0';
    size_t error_line = 0;
    c.error_line = &error_line;
    int ok = 1;

    for (int pass = 0; pass < 2 && ok; pass++) {
        size_t start = 0;
        c.line = 1;
        while (start < length && ok) {
            size_t end = start;
            while (end < length && source[end] != '\n' && source[end] != '\r') end++;
            size_t indentation = 0, offset = start;
            while (offset < end && (source[offset] == ' ' || source[offset] == '\t')) {
                if (source[offset++] == '\t') indentation += 8 - indentation % 8;
                else indentation++;
            }
            size_t position = 0;
            int first_statement = 1;
            while (position < end - start && ok) {
                char *stmt = next_statement(source + start, end - start, &position);
                if (!stmt) { ok = fail(&c, "out of memory."); break; }
                if (pass == 0) {
                    size_t tpos = 0, tstart, tlength = next_token(stmt, &tpos, &tstart);
                    if (tlength && prefixed_label_keyword(stmt + tstart, tlength)) {
                        size_t nstart, nlength = next_token(stmt, &tpos, &nstart);
                        if (nlength) ok = add_label(&c, stmt + nstart, nlength);
                    }
                } else if (*stmt) {
                    if (first_statement) ok = prepare_indentation(&c, indentation, stmt);
                    first_statement = 0;
                    size_t depth = c.depth;
                    size_t stmt_length = strlen(stmt);
                    int has_colon = stmt_length && stmt[stmt_length - 1] == ':';
                    if (ok) ok = statement(&c, stmt);
                    if (ok && has_colon && c.depth > depth) {
                        c.frames[c.depth - 1].indentation = indentation;
                        c.frames[c.depth - 1].indentation_state = INDENT_PENDING;
                    }
                }
                free(stmt);
            }
            while (end < length && (source[end] == '\n' || source[end] == '\r')) {
                if (source[end++] == '\n') break;
            }
            start = end;
            c.line++;
        }
    }
    if (ok && c.line > 1) c.line--;
    while (ok && c.depth && c.frames[c.depth - 1].indentation_state == INDENT_INFERRED)
        ok = close_indented_frame(&c);
    if (ok && c.depth) {
        c.line = c.frames[c.depth - 1].line;
        ok = fail(&c, "block opened here is never closed (expected end_%s).",
                c.frames[c.depth - 1].kind == F_IF ? "if" : c.frames[c.depth - 1].kind == F_WHILE ? "while" :
                c.frames[c.depth - 1].kind == F_FOR ? "for" :
                c.frames[c.depth - 1].kind == F_TRY ? "try" : "function");
    }
    for (size_t i = 0; i < c.label_count; i++) free(c.labels[i]);
    free(c.labels);
    free(c.frames);
    if (!ok) {
        free(c.data);
        free(c.map);
        if (error_size && !error[0]) snprintf(error, error_size, "structured syntax error.");
        if (line_count) *line_count = error_line;
        return 0;
    }
    if (!c.data) {
        c.data = malloc(1);
        if (!c.data) { free(c.map); return 0; }
        c.data[0] = '\0';
    }
    *output = c.data;
    *output_length = c.length;
    *line_map = c.map;
    *line_count = c.map_length;
    return 1;
}
