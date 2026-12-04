#include "vkpy.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"

typedef struct {
    char *data;
    size_t length, capacity;
} TextBuffer;

typedef struct {
    char text[512];
    int quoted;
} ExprToken;

typedef struct {
    char name[64];
    int kind;
} ExprValue;

typedef struct Translator Translator;

typedef struct {
    const ExprToken *tokens;
    size_t count, position;
    Translator *translator;
} Expression;

typedef enum { BLOCK_FUNCTION, BLOCK_IF, BLOCK_WHILE, BLOCK_FOR } BlockType;

typedef struct {
    BlockType type;
    size_t indent;
    char start[64], otherwise[64], end[64], continue_label[64], iterator[64];
    char stop[64], step[64], negative[64], body[64];
    int has_else, has_body;
} Block;

struct Translator {
    TextBuffer output;
    unsigned temporary, label;
    Block blocks[128];
    size_t block_count;
    char known_names[512][64];
    int known_kinds[512];
    size_t known_count;
    size_t line_number;
    char *message;
    size_t message_size;
};

static int reserve(TextBuffer *buffer, size_t extra) {
    if (extra > SIZE_MAX - buffer->length - 1) return 0;
    size_t required = buffer->length + extra + 1;
    if (required <= buffer->capacity) return 1;
    size_t capacity = buffer->capacity ? buffer->capacity : 256;
    while (capacity < required) {
        if (capacity > SIZE_MAX / 2) return 0;
        capacity *= 2;
    }
    char *grown = realloc(buffer->data, capacity);
    if (!grown) return 0;
    buffer->data = grown;
    buffer->capacity = capacity;
    return 1;
}

static int append(TextBuffer *buffer, const char *text, size_t length) {
    if (!reserve(buffer, length)) return 0;
    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return 1;
}

static int emit(Translator *translator, const char *format, ...) {
    char line[8192];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t)length >= sizeof(line) ||
            !append(&translator->output, line, (size_t)length) ||
            !append(&translator->output, "\n", 1)) {
        if (!translator->message[0]) snprintf(translator->message, translator->message_size,
                "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
        return 0;
    }
    return 1;
}

static int fail(Translator *translator, const char *format, ...) {
    if (!translator->message[0]) {
        va_list arguments;
        va_start(arguments, format);
        vsnprintf(translator->message, translator->message_size, format, arguments);
        va_end(arguments);
    }
    return 0;
}

static int valid_identifier(const char *name) {
    if (!name || !(isalpha((unsigned char)name[0]) || name[0] == '_')) return 0;
    if (!strncmp(name, "__py_", 5)) return 0;
    for (size_t index = 1; name[index]; index++)
        if (!(isalnum((unsigned char)name[index]) || name[index] == '_')) return 0;
    return 1;
}

static void new_temporary(Translator *translator, char name[64]) {
    snprintf(name, 64, "__py_tmp_%u", ++translator->temporary);
}

static void new_label(Translator *translator, char name[64]) {
    snprintf(name, 64, "__py_label_%u", ++translator->label);
}

static int known_kind(const Translator *translator, const char *name) {
    for (size_t index = 0; index < translator->known_count; index++)
        if (!strcmp(translator->known_names[index], name)) return translator->known_kinds[index];
    return 0;
}

static void remember_kind(Translator *translator, const char *name, int kind) {
    for (size_t index = 0; index < translator->known_count; index++) {
        if (!strcmp(translator->known_names[index], name)) {
            translator->known_kinds[index] = kind;
            return;
        }
    }
    if (translator->known_count < sizeof(translator->known_names) / sizeof(translator->known_names[0])) {
        size_t index = translator->known_count++;
        snprintf(translator->known_names[index], sizeof(translator->known_names[index]), "%s", name);
        translator->known_kinds[index] = kind;
    }
}

static int emit_quoted(Translator *translator, const char *variable, const char *text, size_t length) {
    char prefix[96];
    int prefix_length = snprintf(prefix, sizeof(prefix), "text %s \"", variable);
    if (prefix_length < 0 || (size_t)prefix_length >= sizeof(prefix) ||
            !append(&translator->output, prefix, (size_t)prefix_length))
        return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)text[index];
        char escaped[2] = {(char)character, '\0'};
        if (character == '\\' || character == '"') {
            if (!append(&translator->output, "\\", 1) || !append(&translator->output, escaped, 1))
                return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
        } else if (character == '\n') {
            if (!append(&translator->output, "\\n", 2))
                return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
        } else if (character == '\r') {
            if (!append(&translator->output, "\\r", 2))
                return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
        } else if (character == '\t') {
            if (!append(&translator->output, "\\t", 2))
                return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
        } else if (character == 0) {
            return fail(translator, "Line %zu: NUL characters are not supported in Python strings.", translator->line_number);
        } else if (!append(&translator->output, escaped, 1))
            return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
    }
    if (!append(&translator->output, "\"\n", 2))
        return fail(translator, "Line %zu: generated output is too large or memory is exhausted.", translator->line_number);
    return 1;
}

static int decode_python_string(Translator *translator, const char *token, char *decoded, size_t capacity) {
    size_t length = strlen(token);
    if (length < 2 || (token[0] != '\'' && token[0] != '"') || token[length - 1] != token[0])
        return fail(translator, "Line %zu: malformed or multiline Python string literal.", translator->line_number);
    size_t used = 0;
    for (size_t index = 1; index + 1 < length; index++) {
        unsigned char character = (unsigned char)token[index];
        if (character == '\\') {
            if (++index + 1 >= length) return fail(translator, "Line %zu: incomplete Python string escape.", translator->line_number);
            switch (token[index]) {
                case 'n': character = '\n'; break;
                case 'r': character = '\r'; break;
                case 't': character = '\t'; break;
                case '\\': character = '\\'; break;
                case '\'': character = '\''; break;
                case '"': character = '"'; break;
                default: return fail(translator, "Line %zu: unsupported Python string escape.", translator->line_number);
            }
        }
        if (!character) return fail(translator, "Line %zu: NUL characters are not supported in Python strings.", translator->line_number);
        if (used + 1 >= capacity) return fail(translator, "Line %zu: string literal is too long.", translator->line_number);
        decoded[used++] = (char)character;
    }
    decoded[used] = '\0';
    return 1;
}

static int tokenize_expression(Translator *translator, const char *source, ExprToken tokens[256], size_t *count) {
    size_t position = 0;
    *count = 0;
    while (source[position]) {
        unsigned char character = (unsigned char)source[position];
        if (isspace(character)) { position++; continue; }
        if (*count == 256) return fail(translator, "Line %zu: expression has too many tokens.", translator->line_number);
        ExprToken *token = &tokens[(*count)++];
        size_t used = 0;
        if (character == '\'' || character == '"') {
            token->quoted = 1;
            char quote = (char)character;
            token->text[used++] = (char)character;
            position++;
            int closed = 0;
            while (source[position]) {
                char next = source[position++];
                if (used + 2 >= sizeof(token->text)) return fail(translator, "Line %zu: string literal is too long.", translator->line_number);
                token->text[used++] = next;
                if (next == '\\' && source[position]) token->text[used++] = source[position++];
                else if (next == quote) { closed = 1; break; }
            }
            if (!closed) return fail(translator, "Line %zu: unterminated Python string literal.", translator->line_number);
            token->text[used] = '\0';
            continue;
        }
        token->quoted = 0;
        if (isalpha(character) || character == '_') {
            while (isalnum((unsigned char)source[position]) || source[position] == '_') {
                if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: identifier is too long.", translator->line_number);
                token->text[used++] = source[position++];
            }
        } else if (isdigit(character)) {
            while (isdigit((unsigned char)source[position])) {
                if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: number is too long.", translator->line_number);
                token->text[used++] = source[position++];
            }
            if (source[position] == '.') {
                token->text[used++] = source[position++];
                while (isdigit((unsigned char)source[position])) {
                    if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: number is too long.", translator->line_number);
                    token->text[used++] = source[position++];
                }
            }
            if (source[position] == 'e' || source[position] == 'E') {
                if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: number is too long.", translator->line_number);
                token->text[used++] = source[position++];
                if (source[position] == '+' || source[position] == '-') {
                    if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: number is too long.", translator->line_number);
                    token->text[used++] = source[position++];
                }
                size_t exponent_start = used;
                while (isdigit((unsigned char)source[position])) {
                    if (used + 1 >= sizeof(token->text)) return fail(translator, "Line %zu: number is too long.", translator->line_number);
                    token->text[used++] = source[position++];
                }
                if (used == exponent_start) return fail(translator, "Line %zu: malformed numeric literal.", translator->line_number);
            }
        } else {
            const char *two = source + position;
            if ((!strncmp(two, "==", 2) || !strncmp(two, "!=", 2) || !strncmp(two, "<=", 2) ||
                    !strncmp(two, ">=", 2) || !strncmp(two, "**", 2)) && source[position + 1]) {
                token->text[used++] = source[position++];
                token->text[used++] = source[position++];
            } else if (strchr("+-*/%<>()[],{}:", character)) {
                token->text[used++] = source[position++];
            } else {
                return fail(translator, "Line %zu: unsupported expression token near '%c'.", translator->line_number, character);
            }
        }
        token->text[used] = '\0';
    }
    return 1;
}

static int parse_expression(Expression *expression, int minimum_precedence, ExprValue *result);

static int parse_arguments(Expression *expression, ExprValue arguments[64], size_t *count) {
    *count = 0;
    if (expression->position < expression->count &&
            !strcmp(expression->tokens[expression->position].text, ")")) {
        expression->position++;
        return 1;
    }
    while (expression->position < expression->count) {
        if (*count == 64) return fail(expression->translator, "Line %zu: a call may have at most 64 arguments.", expression->translator->line_number);
        if (!parse_expression(expression, 1, &arguments[*count])) return 0;
        (*count)++;
        if (expression->position >= expression->count) break;
        const char *separator = expression->tokens[expression->position++].text;
        if (!strcmp(separator, ")")) return 1;
        if (strcmp(separator, ",")) return 0;
        if (expression->position < expression->count &&
                !strcmp(expression->tokens[expression->position].text, ")")) {
            expression->position++;
            return 1;
        }
    }
    return 0;
}

static int parse_primary(Expression *expression, ExprValue *result) {
    if (expression->position >= expression->count) return 0;
    const ExprToken *token = &expression->tokens[expression->position++];
    Translator *translator = expression->translator;
    if (token->quoted) {
        char decoded[2048], temporary[64];
        if (!decode_python_string(translator, token->text, decoded, sizeof(decoded))) return 0;
        new_temporary(translator, temporary);
        if (!emit_quoted(translator, temporary, decoded, strlen(decoded))) return 0;
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        result->kind = 1;
        remember_kind(translator, temporary, result->kind);
        return 1;
    }
    if (!strcmp(token->text, "(")) {
        if (!parse_expression(expression, 1, result) || expression->position >= expression->count ||
                strcmp(expression->tokens[expression->position++].text, ")")) return 0;
        return 1;
    }
    if (!strcmp(token->text, "[")) {
        char temporary[64];
        new_temporary(translator, temporary);
        if (!emit(translator, "list %s", temporary)) return 0;
        result->kind = 2;
        remember_kind(translator, temporary, result->kind);
        if (expression->position < expression->count &&
                !strcmp(expression->tokens[expression->position].text, "]")) {
            expression->position++;
            snprintf(result->name, sizeof(result->name), "%s", temporary);
            return 1;
        }
        for (;;) {
            ExprValue item;
            if (!parse_expression(expression, 1, &item) ||
                    !emit(translator, "list_append %s $%s", temporary, item.name)) return 0;
            if (expression->position >= expression->count) return 0;
            const char *separator = expression->tokens[expression->position++].text;
            if (!strcmp(separator, "]")) break;
            if (strcmp(separator, ",")) return 0;
            if (expression->position < expression->count &&
                    !strcmp(expression->tokens[expression->position].text, "]")) {
                expression->position++;
                break;
            }
        }
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        return 1;
    }
    if (!strcmp(token->text, "{")) {
        char temporary[64];
        new_temporary(translator, temporary);
        if (!emit(translator, "map %s", temporary)) return 0;
        result->kind = 3;
        remember_kind(translator, temporary, result->kind);
        if (expression->position < expression->count &&
                !strcmp(expression->tokens[expression->position].text, "}")) {
            expression->position++;
            snprintf(result->name, sizeof(result->name), "%s", temporary);
            return 1;
        }
        for (;;) {
            if (expression->position >= expression->count || !expression->tokens[expression->position].quoted)
                return 0;
            char key[2048], key_variable[64];
            if (!decode_python_string(translator, expression->tokens[expression->position++].text, key, sizeof(key)) ||
                    expression->position >= expression->count ||
                    strcmp(expression->tokens[expression->position++].text, ":")) return 0;
            new_temporary(translator, key_variable);
            if (!emit_quoted(translator, key_variable, key, strlen(key))) return 0;
            ExprValue value;
            if (!parse_expression(expression, 1, &value) ||
                    !emit(translator, "map_set %s $%s $%s", temporary, key_variable, value.name)) return 0;
            if (expression->position >= expression->count) return 0;
            const char *separator = expression->tokens[expression->position++].text;
            if (!strcmp(separator, "}")) break;
            if (strcmp(separator, ",")) return 0;
            if (expression->position < expression->count &&
                    !strcmp(expression->tokens[expression->position].text, "}")) {
                expression->position++;
                break;
            }
        }
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        return 1;
    }
    if (isdigit((unsigned char)token->text[0])) {
        char temporary[64];
        new_temporary(translator, temporary);
        if (!emit(translator, "set %s %s", temporary, token->text)) return 0;
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        result->kind = 0;
        remember_kind(translator, temporary, result->kind);
        return 1;
    }
    if (!strcmp(token->text, "True") || !strcmp(token->text, "False")) {
        char temporary[64];
        new_temporary(translator, temporary);
        if (!emit(translator, "set %s %d", temporary, !strcmp(token->text, "True"))) return 0;
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        result->kind = 0;
        remember_kind(translator, temporary, result->kind);
        return 1;
    }
    if (!valid_identifier(token->text)) return 0;
    if (!strcmp(token->text, "None"))
        return fail(translator, "Line %zu: Python None is not supported in this translator subset.", translator->line_number);
    if (expression->position < expression->count &&
            !strcmp(expression->tokens[expression->position].text, "(")) {
        expression->position++;
        ExprValue arguments[64];
        size_t argument_count = 0;
        if (!parse_arguments(expression, arguments, &argument_count)) return 0;
        char temporary[64];
        new_temporary(translator, temporary);
        if (!strcmp(token->text, "len")) {
            if (argument_count != 1)
                return fail(translator, "Line %zu: len() requires exactly one argument.", translator->line_number);
            if (!emit(translator, "set %s $%s", temporary, arguments[0].name) ||
                    !emit(translator, "length %s", temporary)) return 0;
        } else {
            char line[8192];
            int length = snprintf(line, sizeof(line), "call %s %s", temporary, token->text);
            for (size_t argument = 0; argument < argument_count && length > 0 && (size_t)length < sizeof(line); argument++)
                length += snprintf(line + length, sizeof(line) - (size_t)length, " $%s", arguments[argument].name);
            if (length < 0 || (size_t)length >= sizeof(line) ||
                    !emit(translator, "%s", line)) return 0;
        }
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        result->kind = 0;
        remember_kind(translator, temporary, result->kind);
        return 1;
    }
    char temporary[64];
    new_temporary(translator, temporary);
    if (!emit(translator, "set %s $%s", temporary, token->text)) return 0;
    snprintf(result->name, sizeof(result->name), "%s", temporary);
    result->kind = known_kind(translator, token->text);
    remember_kind(translator, temporary, result->kind);
    while (expression->position < expression->count &&
            !strcmp(expression->tokens[expression->position].text, "[")) {
        if (result->kind == 1)
            return fail(translator, "Line %zu: Python string indexing is unsupported.", translator->line_number);
        expression->position++;
        if (expression->position >= expression->count) return 0;
        int is_text_key = expression->tokens[expression->position].quoted;
        ExprValue key;
        if (!parse_expression(expression, 1, &key) || expression->position >= expression->count ||
                strcmp(expression->tokens[expression->position++].text, "]")) return 0;
        char indexed[64];
        new_temporary(translator, indexed);
        if (is_text_key) {
            if (!emit(translator, "map_get %s $%s $%s", indexed, temporary, key.name)) return 0;
        } else if (!emit(translator, "list_get %s $%s $%s", indexed, temporary, key.name)) return 0;
        snprintf(temporary, sizeof(temporary), "%s", indexed);
        snprintf(result->name, sizeof(result->name), "%s", indexed);
        result->kind = 0;
        remember_kind(translator, indexed, result->kind);
    }
    return 1;
}

static int precedence(const char *operation) {
    if (!strcmp(operation, "or")) return 1;
    if (!strcmp(operation, "and")) return 2;
    if (!strcmp(operation, "==") || !strcmp(operation, "!=") || !strcmp(operation, "<") ||
            !strcmp(operation, "<=") || !strcmp(operation, ">") || !strcmp(operation, ">=")) return 3;
    if (!strcmp(operation, "+") || !strcmp(operation, "-")) return 4;
    if (!strcmp(operation, "*") || !strcmp(operation, "/") || !strcmp(operation, "%")) return 5;
    if (!strcmp(operation, "**")) return 6;
    return 0;
}

static const char *operation_name(const char *operation) {
    if (!strcmp(operation, "+")) return "add";
    if (!strcmp(operation, "-")) return "subtract";
    if (!strcmp(operation, "*")) return "multiply";
    if (!strcmp(operation, "/")) return "divide";
    if (!strcmp(operation, "%")) return "modulo";
    if (!strcmp(operation, "**")) return "power";
    if (!strcmp(operation, "==")) return "equal";
    if (!strcmp(operation, "!=")) return "not_equal";
    if (!strcmp(operation, "<")) return "less";
    if (!strcmp(operation, "<=")) return "less_equal";
    if (!strcmp(operation, ">")) return "greater";
    if (!strcmp(operation, ">=")) return "greater_equal";
    if (!strcmp(operation, "and")) return "and";
    if (!strcmp(operation, "or")) return "or";
    return NULL;
}

static int parse_expression(Expression *expression, int minimum_precedence, ExprValue *result) {
    if (expression->position < expression->count &&
            (!strcmp(expression->tokens[expression->position].text, "-") ||
             !strcmp(expression->tokens[expression->position].text, "not"))) {
        const char *unary = expression->tokens[expression->position++].text;
        ExprValue operand;
        if (!parse_expression(expression, !strcmp(unary, "not") ? 3 : 6, &operand)) return 0;
        char temporary[64];
        new_temporary(expression->translator, temporary);
        if (!strcmp(unary, "not")) {
            char false_label[64], end_label[64];
            new_label(expression->translator, false_label);
            new_label(expression->translator, end_label);
            if (!emit(expression->translator, "set %s 0", temporary) ||
                    !emit(expression->translator, "unless $%s %s", operand.name, false_label) ||
                    !emit(expression->translator, "jump %s", end_label) ||
                    !emit(expression->translator, "label %s", false_label) ||
                    !emit(expression->translator, "set %s 1", temporary) ||
                    !emit(expression->translator, "label %s", end_label)) return 0;
        } else if (!emit(expression->translator, "set %s $%s", temporary, operand.name) ||
                !emit(expression->translator, "negate %s", temporary)) return 0;
        snprintf(result->name, sizeof(result->name), "%s", temporary);
        result->kind = 0;
        remember_kind(expression->translator, temporary, result->kind);
    } else if (!parse_primary(expression, result)) return 0;
    while (expression->position < expression->count) {
        const char *op_text = expression->tokens[expression->position].text;
        int level = precedence(op_text);
        if (level < minimum_precedence || !level) break;
        expression->position++;
        ExprValue right;
        int next_minimum = level + (strcmp(op_text, "**") ? 1 : 0);
        if (!parse_expression(expression, next_minimum, &right)) return 0;
        if (level == 3 && strcmp(op_text, "==") && strcmp(op_text, "!=") &&
                (result->kind == 1 || right.kind == 1))
            return fail(expression->translator, "Line %zu: ordering text values is unsupported.", expression->translator->line_number);
        if (!strcmp(op_text, "+") && result->kind == 1 && right.kind == 1) {
            if (!emit(expression->translator, "concat %s $%s", result->name, right.name)) return 0;
            result->kind = 1;
            remember_kind(expression->translator, result->name, result->kind);
            continue;
        }
        const char *command = operation_name(op_text);
        if (!command || !emit(expression->translator, "set %s $%s", result->name, result->name) ||
                !emit(expression->translator, "%s %s $%s", command, result->name, right.name)) return 0;
        result->kind = 0;
        remember_kind(expression->translator, result->name, result->kind);
    }
    return 1;
}

static int expression_value(Translator *translator, const char *source, ExprValue *result) {
    ExprToken tokens[256];
    size_t count = 0;
    if (!tokenize_expression(translator, source, tokens, &count)) return 0;
    if (!count) return fail(translator, "Line %zu: expression is empty.", translator->line_number);
    Expression expression = {tokens, count, 0, translator};
    if (!parse_expression(&expression, 1, result) || expression.position != count) {
        if (!translator->message[0])
            fail(translator, "Line %zu: unsupported or malformed Python expression: %s", translator->line_number, source);
        return 0;
    }
    return 1;
}

static int split_range_arguments(Translator *translator, const char *source,
        char arguments[3][2048], size_t *argument_count) {
    size_t length = strlen(source);
    if (strncmp(source, "range(", 6) || length < 7 || source[length - 1] != ')')
        return fail(translator, "Line %zu: for loops require range(stop) or range(start, stop).", translator->line_number);
    *argument_count = 0;
    const char *start = source + 6;
    const char *end = source + length - 1;
    const char *part = start;
    unsigned parentheses = 0, brackets = 0, braces = 0;
    char quote = '\0';
    int escaped = 0;
    for (const char *cursor = start; cursor <= end; cursor++) {
        char character = cursor == end ? ',' : *cursor;
        if (quote) {
            if (escaped) escaped = 0;
            else if (character == '\\') escaped = 1;
            else if (character == quote) quote = '\0';
            continue;
        }
        if (character == '\'' || character == '"') { quote = character; continue; }
        if (character == '(') parentheses++;
        else if (character == ')') {
            if (!parentheses) return fail(translator, "Line %zu: malformed range() arguments.", translator->line_number);
            parentheses--;
        } else if (character == '[') brackets++;
        else if (character == ']') {
            if (!brackets) return fail(translator, "Line %zu: malformed range() arguments.", translator->line_number);
            brackets--;
        } else if (character == '{') braces++;
        else if (character == '}') {
            if (!braces) return fail(translator, "Line %zu: malformed range() arguments.", translator->line_number);
            braces--;
        } else if (character == ',' && !parentheses && !brackets && !braces) {
            if (*argument_count == 3)
                return fail(translator, "Line %zu: range() supports one, two, or three arguments in this translator subset.", translator->line_number);
            const char *trimmed_start = part;
            const char *trimmed_end = cursor;
            while (trimmed_start < trimmed_end && isspace((unsigned char)*trimmed_start)) trimmed_start++;
            while (trimmed_end > trimmed_start && isspace((unsigned char)trimmed_end[-1])) trimmed_end--;
            size_t argument_length = (size_t)(trimmed_end - trimmed_start);
            if (!argument_length || argument_length >= sizeof(arguments[0]))
                return fail(translator, "Line %zu: malformed range() arguments.", translator->line_number);
            memcpy(arguments[*argument_count], trimmed_start, argument_length);
            arguments[*argument_count][argument_length] = '\0';
            (*argument_count)++;
            part = cursor + 1;
        }
    }
    if (quote || parentheses || brackets || braces || !*argument_count)
        return fail(translator, "Line %zu: malformed range() arguments.", translator->line_number);
    return 1;
}

static int close_block(Translator *translator, Block *block) {
    if (block->type == BLOCK_FUNCTION) return emit(translator, "end_function");
    else if (block->type == BLOCK_WHILE) {
        return emit(translator, "jump %s", block->start) && emit(translator, "label %s", block->end);
    } else if (block->type == BLOCK_FOR) {
        return emit(translator, "label %s", block->continue_label) &&
                emit(translator, "add %s $%s", block->iterator, block->step) &&
                emit(translator, "jump %s", block->start) &&
                emit(translator, "label %s", block->end);
    } else if (block->has_else) return emit(translator, "label %s", block->end);
    return emit(translator, "label %s", block->otherwise);
}

static int pop_block(Translator *translator) {
    Block *block = &translator->blocks[translator->block_count - 1];
    if (!block->has_body)
        return fail(translator, "Line %zu: expected an indented statement in this block.", translator->line_number);
    if (!close_block(translator, block)) return 0;
    translator->block_count--;
    return 1;
}

static int inside_function(const Translator *translator) {
    for (size_t index = 0; index < translator->block_count; index++)
        if (translator->blocks[index].type == BLOCK_FUNCTION) return 1;
    return 0;
}

static int translate_source(Translator *translator, const char *source, size_t length) {
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && source[end] != '\n' && source[end] != '\r') end++;
        translator->line_number++;
        size_t raw_length = end - start;
        if (raw_length > 4096) return fail(translator, "Line %zu: Python line exceeds the 4096-byte translator limit.", translator->line_number);
        char line[4097];
        memcpy(line, source + start, raw_length);
        line[raw_length] = '\0';
        start = end + 1;
        if (end < length && source[end] == '\r' && start < length && source[start] == '\n') start++;
        size_t indent = 0;
        while (line[indent] == ' ') indent++;
        if (line[indent] == '\t') return fail(translator, "Line %zu: tabs are not supported for Python indentation; use four spaces.", translator->line_number);
        char *content = line + indent;
        int quoted = 0; char quote = 0; int escaped = 0;
        for (char *cursor = content; *cursor; cursor++) {
            if (quoted) {
                if (escaped) escaped = 0;
                else if (*cursor == '\\') escaped = 1;
                else if (*cursor == quote) quoted = 0;
            } else if (*cursor == '\'' || *cursor == '"') { quoted = 1; quote = *cursor; }
            else if (*cursor == '#') { *cursor = '\0'; break; }
        }
        size_t content_length = strlen(content);
        while (content_length && isspace((unsigned char)content[content_length - 1])) content[--content_length] = '\0';
        while (*content && isspace((unsigned char)*content)) { content++; indent++; }
        if (!*content) continue;
        if (indent % 4) return fail(translator, "Line %zu: indentation must use multiples of four spaces.", translator->line_number);
        if (!indent && translator->block_count && translator->blocks[translator->block_count - 1].type == BLOCK_FUNCTION) {
            if (!pop_block(translator)) return 0;
        }
        int is_else = !strcmp(content, "else:");
        int is_elif = !strncmp(content, "elif ", 5) && content[strlen(content) - 1] == ':';
        if (is_else || is_elif) {
            while (translator->block_count && translator->blocks[translator->block_count - 1].indent > indent)
                if (!pop_block(translator)) return 0;
            if (!translator->block_count || translator->blocks[translator->block_count - 1].type != BLOCK_IF ||
                    translator->blocks[translator->block_count - 1].indent != indent ||
                    translator->blocks[translator->block_count - 1].has_else)
                return fail(translator, "Line %zu: else or elif must match an if at the same indentation and cannot follow else.", translator->line_number);
            Block *block = &translator->blocks[translator->block_count - 1];
            if (!block->has_body) return fail(translator, "Line %zu: expected an indented statement before else or elif.", translator->line_number);
            if (!emit(translator, "jump %s", block->end) || !emit(translator, "label %s", block->otherwise)) return 0;
            block->has_body = 0;
            if (is_else) {
                block->has_else = 1;
                continue;
            }
            content[strlen(content) - 1] = '\0';
            ExprValue condition;
            new_label(translator, block->otherwise);
            if (!expression_value(translator, content + 5, &condition) ||
                    !emit(translator, "unless $%s %s", condition.name, block->otherwise)) return 0;
            continue;
        }
        while (translator->block_count && indent <= translator->blocks[translator->block_count - 1].indent)
            if (!pop_block(translator)) return 0;
        if (translator->block_count && indent != translator->blocks[translator->block_count - 1].indent + 4)
            return fail(translator, "Line %zu: indentation does not match an enclosing block.", translator->line_number);
        if (!translator->block_count && indent)
            return fail(translator, "Line %zu: unexpected indentation.", translator->line_number);
        if (translator->block_count) translator->blocks[translator->block_count - 1].has_body = 1;
        if (!strncmp(content, "def ", 4)) {
            if (strchr(content, '.') || strchr(content, '=') || !strchr(content, '(') || !strstr(content, "):"))
                return fail(translator, "Line %zu: only def name(parameter, ...): is supported.", translator->line_number);
            if (translator->block_count >= 128) return fail(translator, "Line %zu: block nesting is too deep.", translator->line_number);
            char name[64], parameters[2048];
            const char *open = strchr(content + 4, '('), *close = strstr(open ? open : "", "):");
            size_t name_length = open ? (size_t)(open - (content + 4)) : 0;
            if (!open || !close || close[2] != '\0' || !name_length || name_length >= sizeof(name) ||
                    indent || translator->block_count) return fail(translator, "Line %zu: functions must be named top-level definitions.", translator->line_number);
            memcpy(name, content + 4, name_length); name[name_length] = '\0';
            if (!valid_identifier(name)) return fail(translator, "Line %zu: invalid function name.", translator->line_number);
            size_t parameter_length = (size_t)(close - open - 1);
            if (parameter_length >= sizeof(parameters)) return fail(translator, "Line %zu: function parameter list is too long.", translator->line_number);
            memcpy(parameters, open + 1, parameter_length); parameters[parameter_length] = '\0';
            char normalized_parameters[2048] = "";
            char seen_parameters[64][64];
            size_t seen_count = 0;
            char *parameter = parameters;
            while (*parameter) {
                while (isspace((unsigned char)*parameter)) parameter++;
                if (!*parameter) break;
                char *separator = strchr(parameter, ',');
                size_t length = separator ? (size_t)(separator - parameter) : strlen(parameter);
                while (length && isspace((unsigned char)parameter[length - 1])) length--;
                if (!length || length >= sizeof(seen_parameters[0]) || seen_count == 64)
                    return fail(translator, "Line %zu: function parameters must be simple names.", translator->line_number);
                char parameter_name[64];
                memcpy(parameter_name, parameter, length); parameter_name[length] = '\0';
                if (!valid_identifier(parameter_name))
                    return fail(translator, "Line %zu: invalid function parameter %s.", translator->line_number, parameter_name);
                for (size_t seen = 0; seen < seen_count; seen++)
                    if (!strcmp(seen_parameters[seen], parameter_name))
                        return fail(translator, "Line %zu: duplicate function parameter %s.", translator->line_number, parameter_name);
                snprintf(seen_parameters[seen_count++], sizeof(seen_parameters[0]), "%s", parameter_name);
                size_t used = strlen(normalized_parameters);
                int written = snprintf(normalized_parameters + used, sizeof(normalized_parameters) - used,
                        "%s%s", used ? " " : "", parameter_name);
                if (written < 0 || (size_t)written >= sizeof(normalized_parameters) - used)
                    return fail(translator, "Line %zu: function parameter list is too long.", translator->line_number);
                if (!separator) break;
                parameter = separator + 1;
            }
            if (!emit(translator, "function %s%s%s", name,
                    normalized_parameters[0] ? " " : "", normalized_parameters)) return 0;
            for (size_t parameter_index = 0; parameter_index < seen_count; parameter_index++)
                remember_kind(translator, seen_parameters[parameter_index], 0);
            Block *block = &translator->blocks[translator->block_count++];
            memset(block, 0, sizeof(*block)); block->type = BLOCK_FUNCTION; block->indent = indent;
            continue;
        }
        if (!strncmp(content, "if ", 3) && content[strlen(content) - 1] == ':') {
            if (translator->block_count >= 128) return fail(translator, "Line %zu: block nesting is too deep.", translator->line_number);
            content[strlen(content) - 1] = '\0';
            ExprValue condition;
            if (!expression_value(translator, content + 3, &condition)) return 0;
            Block *block = &translator->blocks[translator->block_count++];
            memset(block, 0, sizeof(*block)); block->type = BLOCK_IF; block->indent = indent;
            new_label(translator, block->otherwise); new_label(translator, block->end);
            if (!emit(translator, "unless $%s %s", condition.name, block->otherwise)) return 0;
            continue;
        }
        if (!strncmp(content, "while ", 6) && content[strlen(content) - 1] == ':') {
            if (translator->block_count >= 128) return fail(translator, "Line %zu: block nesting is too deep.", translator->line_number);
            content[strlen(content) - 1] = '\0';
            Block *block = &translator->blocks[translator->block_count++];
            memset(block, 0, sizeof(*block)); block->type = BLOCK_WHILE; block->indent = indent;
            new_label(translator, block->start); new_label(translator, block->end);
            if (!emit(translator, "label %s", block->start)) return 0;
            ExprValue condition;
            if (!expression_value(translator, content + 6, &condition) ||
                    !emit(translator, "unless $%s %s", condition.name, block->end)) return 0;
            continue;
        }
        if (!strncmp(content, "for ", 4) && content[strlen(content) - 1] == ':') {
            char *in_range = strstr(content + 4, " in range(");
            if (!in_range) return fail(translator, "Line %zu: for loops require 'for name in range(stop)', range(start, stop), or range(start, stop, step).", translator->line_number);
            size_t name_length = (size_t)(in_range - (content + 4));
            if (!name_length || name_length >= 64)
                return fail(translator, "Line %zu: invalid for-loop variable.", translator->line_number);
            char iterator[64];
            memcpy(iterator, content + 4, name_length);
            iterator[name_length] = '\0';
            if (!valid_identifier(iterator))
                return fail(translator, "Line %zu: invalid for-loop variable.", translator->line_number);
            char range_source[2048];
            const char *range = in_range + 4;
            size_t range_length = strlen(range) - 1;
            if (!range_length || range_length >= sizeof(range_source))
                return fail(translator, "Line %zu: malformed range() loop.", translator->line_number);
            memcpy(range_source, range, range_length);
            range_source[range_length] = '\0';
            char arguments[3][2048];
            size_t argument_count = 0;
            if (!split_range_arguments(translator, range_source, arguments, &argument_count))
                return 0;
            ExprValue start_value, stop_value, step_value;
            if (argument_count == 1) {
                if (!expression_value(translator, arguments[0], &stop_value)) return 0;
            } else {
                if (!expression_value(translator, arguments[0], &start_value) ||
                        !expression_value(translator, arguments[1], &stop_value)) return 0;
            }
            if (argument_count == 3) {
                if (!expression_value(translator, arguments[2], &step_value)) return 0;
            } else {
                new_temporary(translator, step_value.name);
                if (!emit(translator, "set %s 1", step_value.name)) return 0;
            }
            if (argument_count == 1) {
                if (!emit(translator, "set %s 0", iterator)) return 0;
            } else if (!emit(translator, "set %s $%s", iterator, start_value.name)) return 0;
            remember_kind(translator, iterator, 0);
            if (translator->block_count >= 128)
                return fail(translator, "Line %zu: block nesting is too deep.", translator->line_number);
            Block *block = &translator->blocks[translator->block_count++];
            memset(block, 0, sizeof(*block));
            block->type = BLOCK_FOR;
            block->indent = indent;
            snprintf(block->iterator, sizeof(block->iterator), "%s", iterator);
            snprintf(block->stop, sizeof(block->stop), "%s", stop_value.name);
            snprintf(block->step, sizeof(block->step), "%s", step_value.name);
            new_label(translator, block->start);
            new_label(translator, block->continue_label);
            new_label(translator, block->end);
            new_label(translator, block->negative);
            new_label(translator, block->body);
            char condition[64];
            new_temporary(translator, condition);
            char valid_step[64];
            new_label(translator, valid_step);
            if (!emit(translator, "set %s $%s", condition, block->step) ||
                    !emit(translator, "equal %s 0", condition) ||
                    !emit(translator, "unless $%s %s", condition, valid_step) ||
                    !emit(translator, "throw \"range() arg 3 must not be zero\"") ||
                    !emit(translator, "label %s", valid_step) ||
                    !emit(translator, "label %s", block->start) ||
                    !emit(translator, "set %s $%s", condition, block->step) ||
                    !emit(translator, "greater %s 0", condition) ||
                    !emit(translator, "unless $%s %s", condition, block->negative) ||
                    !emit(translator, "set %s $%s", condition, block->iterator) ||
                    !emit(translator, "less %s $%s", condition, block->stop) ||
                    !emit(translator, "unless $%s %s", condition, block->end) ||
                    !emit(translator, "jump %s", block->body) ||
                    !emit(translator, "label %s", block->negative) ||
                    !emit(translator, "set %s $%s", condition, block->iterator) ||
                    !emit(translator, "greater %s $%s", condition, block->stop) ||
                    !emit(translator, "unless $%s %s", condition, block->end) ||
                    !emit(translator, "label %s", block->body)) return 0;
            continue;
        }
        if (!strcmp(content, "pass")) continue;
        const char *append_method = strstr(content, ".append(");
        if (append_method && content[strlen(content) - 1] == ')') {
            size_t collection_length = (size_t)(append_method - content);
            if (!collection_length || collection_length >= 64) return fail(translator, "Line %zu: list append needs a simple variable name.", translator->line_number);
            char collection[64];
            memcpy(collection, content, collection_length); collection[collection_length] = '\0';
            if (!valid_identifier(collection)) return fail(translator, "Line %zu: list append needs a simple variable name.", translator->line_number);
            char argument[2048];
            size_t argument_length = strlen(append_method + 8);
            if (argument_length >= sizeof(argument)) return fail(translator, "Line %zu: list item expression is too long.", translator->line_number);
            memcpy(argument, append_method + 8, argument_length - 1); argument[argument_length - 1] = '\0';
            ExprValue item;
            if (!expression_value(translator, argument, &item) ||
                    !emit(translator, "list_append %s $%s", collection, item.name)) return 0;
            remember_kind(translator, collection, 2);
            continue;
        }
        if (!strcmp(content, "break") || !strcmp(content, "continue")) {
            Block *loop = NULL;
            for (size_t index = translator->block_count; index; index--)
                if (translator->blocks[index - 1].type == BLOCK_WHILE || translator->blocks[index - 1].type == BLOCK_FOR) {
                    loop = &translator->blocks[index - 1]; break;
                }
            if (!loop) return fail(translator, "Line %zu: %s is only supported inside loops.", translator->line_number, content);
            const char *target = !strcmp(content, "break") ? loop->end :
                    loop->type == BLOCK_FOR ? loop->continue_label : loop->start;
            if (!emit(translator, "jump %s", target)) return 0;
            continue;
        }
        if (!strncmp(content, "return ", 7)) {
            if (!inside_function(translator)) return fail(translator, "Line %zu: return is only supported inside a function.", translator->line_number);
            ExprValue value;
            if (!expression_value(translator, content + 7, &value) || !emit(translator, "return $%s", value.name)) return 0;
            continue;
        }
        if (!strcmp(content, "return")) return fail(translator, "Line %zu: return requires a value in this translator subset.", translator->line_number);
        if (!strncmp(content, "print(", 6) && content[strlen(content) - 1] == ')') {
            char *arguments = content + 6; arguments[strlen(arguments) - 1] = '\0';
            ExprValue value;
            if (!expression_value(translator, arguments, &value) || !emit(translator, "out $%s", value.name)) return 0;
            continue;
        }
        if (!strncmp(content, "import ", 7) || !strncmp(content, "from ", 5) || !strncmp(content, "class ", 6) ||
                !strncmp(content, "try:", 4) || !strncmp(content, "with ", 5) || !strncmp(content, "async ", 6) ||
                !strncmp(content, "await ", 6) || !strncmp(content, "yield", 5) || *content == '@')
            return fail(translator, "Line %zu: unsupported Python syntax: %s", translator->line_number, content);
        const char *assignment = NULL;
        char assignment_operator[4] = "";
        for (const char *cursor = content; *cursor; cursor++) {
            if (*cursor == '\'' || *cursor == '"') {
                char quote = *cursor++;
                while (*cursor && (*cursor != quote || cursor[-1] == '\\')) cursor++;
                if (!*cursor) break;
            }
            if (*cursor == '=' && cursor[1] != '=' &&
                    (cursor == content || !strchr("=!<>", cursor[-1]))) {
                size_t operator_length = cursor >= content + 2 && cursor[-1] == '*' && cursor[-2] == '*' ? 3 :
                        cursor > content && strchr("+-*/%", cursor[-1]) ? 2 : 1;
                if (operator_length > 1) {
                    memcpy(assignment_operator, cursor - operator_length + 1, operator_length);
                    assignment_operator[operator_length] = '\0';
                }
                assignment = cursor;
                break;
            }
        }
        if (assignment) {
            char target[256];
            size_t operator_prefix_length = assignment_operator[0] ? strlen(assignment_operator) - 1 : 0;
            size_t target_length = (size_t)(assignment - content) - operator_prefix_length;
            while (target_length && isspace((unsigned char)content[target_length - 1])) target_length--;
            size_t target_start = 0;
            while (target_start < target_length && isspace((unsigned char)content[target_start])) target_start++;
            if (target_length - target_start >= sizeof(target)) return fail(translator, "Line %zu: assignment target is too long.", translator->line_number);
            memcpy(target, content + target_start, target_length - target_start); target[target_length - target_start] = '\0';
            const char *value_source = assignment + 1;
            while (*value_source && isspace((unsigned char)*value_source)) value_source++;
            ExprValue value;
            if (!expression_value(translator, value_source, &value)) return 0;
            if (valid_identifier(target)) {
                if (!assignment_operator[0]) {
                    if (!emit(translator, "set %s $%s", target, value.name)) return 0;
                    remember_kind(translator, target, value.kind);
                } else {
                    int target_kind = known_kind(translator, target);
                    if (!strcmp(assignment_operator, "+=") && target_kind == 1 && value.kind == 1) {
                        if (!emit(translator, "concat %s $%s", target, value.name)) return 0;
                        remember_kind(translator, target, 1);
                    } else {
                        if (target_kind != 0 || value.kind != 0)
                            return fail(translator, "Line %zu: augmented assignment requires numeric values, except for text += text.", translator->line_number);
                        const char *command = !strcmp(assignment_operator, "+=") ? "add" :
                                !strcmp(assignment_operator, "-=") ? "subtract" :
                                !strcmp(assignment_operator, "*=") ? "multiply" :
                                !strcmp(assignment_operator, "/=") ? "divide" :
                                !strcmp(assignment_operator, "%=") ? "modulo" :
                                !strcmp(assignment_operator, "**=") ? "power" : NULL;
                        if (!command)
                            return fail(translator, "Line %zu: unsupported augmented assignment: %s", translator->line_number, assignment_operator);
                        if (!emit(translator, "%s %s $%s", command, target, value.name)) return 0;
                        remember_kind(translator, target, 0);
                    }
                }
            } else {
                if (assignment_operator[0])
                    return fail(translator, "Line %zu: augmented assignment only supports simple variable names.", translator->line_number);
                char *bracket = strchr(target, '[');
                size_t target_length = strlen(target);
                if (!bracket || target[target_length - 1] != ']') return fail(translator, "Line %zu: only variable or collection-item assignments are supported.", translator->line_number);
                size_t collection_length = (size_t)(bracket - target);
                if (!collection_length || collection_length >= 64) return fail(translator, "Line %zu: collection assignment needs a simple variable name.", translator->line_number);
                char collection[64], key_source[512];
                memcpy(collection, target, collection_length); collection[collection_length] = '\0';
                size_t key_length = target_length - collection_length - 2;
                if (!valid_identifier(collection) || key_length >= sizeof(key_source))
                    return fail(translator, "Line %zu: collection assignment needs a simple variable name and index.", translator->line_number);
                memcpy(key_source, bracket + 1, key_length); key_source[key_length] = '\0';
                while (isspace((unsigned char)*key_source)) memmove(key_source, key_source + 1, strlen(key_source));
                size_t trimmed = strlen(key_source);
                while (trimmed && isspace((unsigned char)key_source[trimmed - 1])) key_source[--trimmed] = '\0';
                int is_map_key = key_source[0] == '\'' || key_source[0] == '"';
                ExprValue key;
                if (!expression_value(translator, key_source, &key) ||
                        !emit(translator, "%s %s $%s $%s", is_map_key ? "map_set" : "list_set",
                            collection, key.name, value.name)) return 0;
            }
            continue;
        }
        return fail(translator, "Line %zu: unsupported Python statement: %s", translator->line_number, content);
    }
    while (translator->block_count) if (!pop_block(translator)) return 0;
    return 1;
}

int vkpy_transpile(const char *source, size_t length, char **output, size_t *output_length,
        char *message, size_t message_size) {
    if (!output || !output_length || !message || !message_size) return 0;
    if (!source && !length) source = "";
    if (!source) { snprintf(message, message_size, "Python source buffer is missing."); return 0; }
    *output = NULL;
    *output_length = 0;
    message[0] = '\0';
    Translator translator = {0};
    translator.message = message;
    translator.message_size = message_size;
    if (!translate_source(&translator, source, length)) {
        free(translator.output.data);
        return 0;
    }
    if (!translator.output.data) {
        translator.output.data = calloc(1, 1);
        if (!translator.output.data) { snprintf(message, message_size, "Out of memory."); return 0; }
    }
    *output = translator.output.data;
    *output_length = translator.output.length;
    return 1;
}
