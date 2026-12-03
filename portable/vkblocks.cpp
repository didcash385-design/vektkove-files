#include "vkblocks.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"


typedef enum { F_IF, F_WHILE, F_FOR, F_TRY } Kind;

typedef struct {
    Kind kind;
    unsigned id;
    unsigned branch;
    int has_else;
    int in_catch;
    size_t line;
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

static char *parse_cmp(Parser *p) {
    char *left = parse_add(p);
    while (left) {
        skip(p);
        const char *s = p->s + p->pos, *op = NULL;
        size_t width = 1;
        if (!strncmp(s, "==", 2)) { op = "equal"; width = 2; }
        else if (!strncmp(s, "!=", 2)) { op = "not_equal"; width = 2; }
        else if (!strncmp(s, "<=", 2)) { op = "less_equal"; width = 2; }
        else if (!strncmp(s, ">=", 2)) { op = "greater_equal"; width = 2; }
        else if (*s == '<') op = "less";
        else if (*s == '>') op = "greater";
        if (!op) break;
        p->pos += width;
        left = binary(p, op, left, parse_add(p));
    }
    return left;
}

static char *parse_not(Parser *p) {
    skip(p);
    if (at_word(p, "not") || (p->s[p->pos] == '!' && p->s[p->pos + 1] != '=')) {
        p->pos += p->s[p->pos] == '!' ? 1 : 3;
        return unary(p, "not", parse_not(p));
    }
    return parse_cmp(p);
}

static char *parse_and(Parser *p) {
    char *left = parse_not(p);
    while (left) {
        skip(p);
        if (at_word(p, "and")) p->pos += 3;
        else if (p->s[p->pos] == '&' && p->s[p->pos + 1] == '&') p->pos += 2;
        else break;
        left = binary(p, "and", left, parse_not(p));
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
        left = binary(p, "or", left, parse_and(p));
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

static int step_is_negative(const char *step) { return step[0] == '-'; }

static int store_operand(Ctx *c, char *destination, size_t size, const char *operand) {
    if (strlen(operand) >= size) return fail(c, "expression is too long here; assign it to a variable first.");
    strcpy(destination, operand);
    return 1;
}

static int start_for(Ctx *c, const char *rest) {
    size_t pos = 0, start;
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
            char step_ref[48];
            if (step[0] == '$') {
                snprintf(step_ref, sizeof(step_ref), "__vk%u_s", id);
                ok = emit(c, "set %s %s", step_ref, step);
                snprintf(frame->step, sizeof(frame->step), "$%s", step_ref);
            } else ok = store_operand(c, frame->step, sizeof(frame->step), step);
            if (ok) ok = store_operand(c, frame->counter, sizeof(frame->counter), name);
            if (ok) ok = emit(c, "set %s %s", name, begin) && emit(c, "set __vk%u_e %s", id, finish) &&
                emit(c, "label __vk%u_t", id) && emit(c, "set __vk%u_c $%s", id, name) &&
                emit(c, "%s __vk%u_c $__vk%u_e", step_is_negative(frame->step) ? "greater" : "less", id, id) &&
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

static int assignment(Ctx *c, const char *stmt) {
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

static int statement(Ctx *c, char *stmt) {
    if (!*stmt) return 1;
    size_t pos = 0, start;
    size_t first_length = next_token(stmt, &pos, &start);
    size_t ntok = count_tokens(stmt);
    char keyword[24];
    size_t kw = first_length < sizeof(keyword) ? first_length : sizeof(keyword) - 1;
    for (size_t i = 0; i < kw; i++) keyword[i] = (char)tolower((unsigned char)stmt[start + i]);
    keyword[kw] = '\0';
    if (first_length >= sizeof(keyword)) keyword[0] = '\0';

    static const char *const block_words[] = {"if", "elif", "else", "while", "for", "try", "catch", NULL};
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
        if (!strcmp(keyword, "break")) return emit(c, "jump __vk%u_x", frame->id);
        return emit(c, frame->kind == F_FOR ? "jump __vk%u_n" : "jump __vk%u_t", frame->id);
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
        unsigned id = frame->id;
        int in_catch = frame->in_catch;
        c->depth--;
        if (!in_catch && !(emit(c, "end_try") && emit(c, "label __vk%u_c", id))) return 0;
        return emit(c, "label __vk%u_e", id);
    }

    int assigned = assignment(c, stmt);
    if (assigned) return assigned > 0;
    if (ntok > 1 && (!strcmp(keyword, "return") || !strcmp(keyword, "out") || !strcmp(keyword, "print"))) {
        char *operand = compile_expr(c, rest);
        if (!operand) return 0;
        int ok = emit(c, "%s %s", keyword, operand);
        free(operand);
        return ok;
    }
    return emit_raw(c, stmt, strlen(stmt));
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
            size_t position = 0;
            while (position < end - start && ok) {
                char *stmt = next_statement(source + start, end - start, &position);
                if (!stmt) { ok = fail(&c, "out of memory."); break; }
                if (pass == 0) {
                    size_t tpos = 0, tstart, tlength = next_token(stmt, &tpos, &tstart);
                    if (tlength && prefixed_label_keyword(stmt + tstart, tlength)) {
                        size_t nstart, nlength = next_token(stmt, &tpos, &nstart);
                        if (nlength) ok = add_label(&c, stmt + nstart, nlength);
                    }
                } else ok = statement(&c, stmt);
                free(stmt);
            }
            while (end < length && (source[end] == '\n' || source[end] == '\r')) {
                if (source[end++] == '\n') break;
            }
            start = end;
            c.line++;
        }
    }
    if (ok && c.depth) {
        c.line = c.frames[c.depth - 1].line;
        ok = fail(&c, "block opened here is never closed (expected end_%s).",
                c.frames[c.depth - 1].kind == F_IF ? "if" : c.frames[c.depth - 1].kind == F_WHILE ? "while" :
                c.frames[c.depth - 1].kind == F_FOR ? "for" : "try");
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
