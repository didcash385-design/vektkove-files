#include "vklang.h"

#include "vkpy.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} LangBuffer;

typedef struct {
    int python_block;
    int wrapper;
} LangBlock;

static int reserve(LangBuffer *buffer, size_t extra) {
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

static int append(LangBuffer *buffer, const char *text, size_t length) {
    if (!reserve(buffer, length)) return 0;
    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return 1;
}

static void trim(char **start, size_t *length) {
    while (*length && isspace((unsigned char)**start)) { (*start)++; (*length)--; }
    while (*length && isspace((unsigned char)(*start)[*length - 1])) (*length)--;
}

static int starts(const char *text, size_t length, const char *prefix) {
    size_t prefix_length = strlen(prefix);
    return length >= prefix_length && !memcmp(text, prefix, prefix_length);
}

static int append_python_line(LangBuffer *python, size_t indent, const char *text, size_t length) {
    for (size_t i = 0; i < indent; i++)
        if (!append(python, "    ", 4)) return 0;
    return append(python, text, length) && append(python, "\n", 1);
}

static int append_python_block(LangBuffer *python, size_t indent, const char *text,
        size_t length, LangBlock blocks[128], size_t *block_count, size_t *python_depth,
        int wrapper) {
    if (*block_count == 128) return 0;
    if (length && !append_python_line(python, *python_depth, text, length)) return 0;
    blocks[*block_count].python_block = !wrapper;
    blocks[*block_count].wrapper = wrapper;
    (*block_count)++;
    if (!wrapper) (*python_depth)++;
    (void)indent;
    return 1;
}

static void close_block(LangBlock blocks[128], size_t *block_count, size_t *python_depth) {
    if (!*block_count) return;
    LangBlock block = blocks[--(*block_count)];
    if (block.python_block && *python_depth) (*python_depth)--;
}

static void strip_comment(char *line, int lua) {
    char quote = '\0';
    int escaped = 0;
    for (size_t i = 0; line[i]; i++) {
        char c = line[i];
        if (quote) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == quote) quote = '\0';
        } else if (c == '"' || c == '\'') quote = c;
        else if ((!lua && c == '/' && line[i + 1] == '/') || (lua && c == '-' && line[i + 1] == '-')) {
            line[i] = '\0';
            return;
        }
    }
}

static int normalize_operators(char *text, size_t capacity) {
    char output[4097];
    size_t used = 0;
    char quote = '\0';
    int escaped = 0;
    for (size_t i = 0; text[i]; i++) {
        char c = text[i];
        const char *replacement = NULL;
        size_t skip = 0;
        if (quote) {
            if (used + 1 >= sizeof(output)) return 0;
            output[used++] = c;
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == quote) quote = '\0';
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '&' && text[i + 1] == '&') { replacement = " and "; skip = 1; }
        else if (c == '|' && text[i + 1] == '|') { replacement = " or "; skip = 1; }
        else if (c == '!' && text[i + 1] != '=') replacement = "not ";
        else if (starts(text + i, strlen(text + i), "true") &&
                (i == 0 || !isalnum((unsigned char)text[i - 1])) &&
                !isalnum((unsigned char)text[i + 4])) { replacement = "True"; skip = 3; }
        else if (starts(text + i, strlen(text + i), "false") &&
                (i == 0 || !isalnum((unsigned char)text[i - 1])) &&
                !isalnum((unsigned char)text[i + 5])) { replacement = "False"; skip = 4; }
        if (replacement) {
            size_t n = strlen(replacement);
            if (used + n >= sizeof(output)) return 0;
            memcpy(output + used, replacement, n);
            used += n;
            i += skip;
        } else {
            if (used + 1 >= sizeof(output)) return 0;
            output[used++] = c;
        }
    }
    output[used] = '\0';
    if (used + 1 > capacity) return 0;
    memcpy(text, output, used + 1);
    return 1;
}

static void remove_semicolon(char *text) {
    size_t length = strlen(text);
    while (length && isspace((unsigned char)text[length - 1])) text[--length] = '\0';
    if (length && text[length - 1] == ';') text[length - 1] = '\0';
}

static int normalize_parameters(char *parameters, char output[2048]) {
    output[0] = '\0';
    char *cursor = parameters;
    while (*cursor) {
        char *end = strchr(cursor, ',');
        size_t length = end ? (size_t)(end - cursor) : strlen(cursor);
        char *part = cursor;
        trim(&part, &length);
        if (length) {
            char copy[256];
            if (length >= sizeof(copy)) return 0;
            memcpy(copy, part, length);
            copy[length] = '\0';
            char *name = strrchr(copy, ' ');
            name = name ? name + 1 : copy;
            if (!*name) return 0;
            size_t used = strlen(output);
            int written = snprintf(output + used, 2048 - used, "%s%s", used ? ", " : "", name);
            if (written < 0 || (size_t)written >= 2048 - used) return 0;
        }
        if (!end) break;
        cursor = end + 1;
    }
    return 1;
}

static void strip_declaration(char *text) {
    static const char *types[] = {
        "const ", "static ", "public ", "private ", "protected ", "final ",
        "unsigned ", "signed ", "long ", "short ", "int ", "float ", "double ",
        "bool ", "boolean ", "char ", "string ", "String ", "auto ", "var ",
        "let ", "local ", "std::string "
    };
    int changed;
    do {
        changed = 0;
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
            size_t length = strlen(types[i]);
            if (!strncmp(text, types[i], length)) {
                memmove(text, text + length, strlen(text + length) + 1);
                changed = 1;
                break;
            }
        }
    } while (changed);
}

static int normalize_c_for(const char *text, char statement[3072]) {
    const char *open = strchr(text, '(');
    const char *close = strrchr(text, ')');
    if (!open || !close || close[1]) return 0;
    char clauses[2048];
    size_t clause_length = (size_t)(close - open - 1);
    if (!clause_length || clause_length >= sizeof(clauses)) return 0;
    memcpy(clauses, open + 1, clause_length);
    clauses[clause_length] = '\0';
    char *first_separator = strchr(clauses, ';');
    char *second_separator = first_separator ? strchr(first_separator + 1, ';') : NULL;
    if (!first_separator || !second_separator || strchr(second_separator + 1, ';')) return 0;
    *first_separator = '\0';
    *second_separator = '\0';
    char *initial = clauses;
    char *condition = first_separator + 1;
    char *increment = second_separator + 1;
    size_t initial_length = strlen(initial), condition_length = strlen(condition), increment_length = strlen(increment);
    trim(&initial, &initial_length);
    trim(&condition, &condition_length);
    trim(&increment, &increment_length);
    initial[initial_length] = '\0';
    condition[condition_length] = '\0';
    increment[increment_length] = '\0';
    strip_declaration(initial);
    char *equals = strchr(initial, '=');
    if (!equals) return 0;
    *equals = '\0';
    char *variable = initial;
    size_t variable_length = strlen(variable);
    trim(&variable, &variable_length);
    variable[variable_length] = '\0';
    char *start = equals + 1;
    size_t start_length = strlen(start);
    trim(&start, &start_length);
    start[start_length] = '\0';
    if (!variable_length || !start_length) return 0;

    char *comparison = strstr(condition, "<=");
    int inclusive = comparison != NULL;
    if (!comparison) comparison = strchr(condition, '<');
    if (!comparison || strchr(comparison + (inclusive ? 2 : 1), '<')) return 0;
    *comparison = '\0';
    char *condition_variable = condition;
    size_t condition_variable_length = strlen(condition_variable);
    trim(&condition_variable, &condition_variable_length);
    condition_variable[condition_variable_length] = '\0';
    char *stop = comparison + (inclusive ? 2 : 1);
    size_t stop_length = strlen(stop);
    trim(&stop, &stop_length);
    stop[stop_length] = '\0';
    if (strcmp(variable, condition_variable) || !stop_length) return 0;

    char expected_increment[256];
    snprintf(expected_increment, sizeof(expected_increment), "%s++", variable);
    if (strcmp(increment, expected_increment)) {
        snprintf(expected_increment, sizeof(expected_increment), "++%s", variable);
        if (strcmp(increment, expected_increment)) {
            snprintf(expected_increment, sizeof(expected_increment), "%s += 1", variable);
            if (strcmp(increment, expected_increment)) return 0;
        }
    }
    int written = snprintf(statement, 3072, "for %s in range(%s, %s%s):",
            variable, start, stop, inclusive ? " + 1" : "");
    return written > 0 && written < 3072;
}

static int normalize_c_line(char *line, size_t line_number, LangBuffer *python,
        LangBlock blocks[128], size_t *block_count, size_t *depth, char *message, size_t message_size) {
    strip_comment(line, 0);
    char *text = line;
    size_t length = strlen(text);
    trim(&text, &length);
    text[length] = '\0';
    if (starts(text, length, "#include") || starts(text, length, "#define") ||
        starts(text, length, "using namespace") || starts(text, length, "package ")) return 1;

    size_t trailing_closes = 0;
    while (length && text[length - 1] == '}') {
        text[--length] = '\0';
        trailing_closes++;
    }
    trim(&text, &length);
    text[length] = '\0';
    if (!length && !trailing_closes) return 1;
    while (*text == '}') {
        close_block(blocks, block_count, depth);
        text++;
        while (*text && isspace((unsigned char)*text)) text++;
    }
    length = strlen(text);
    trim(&text, &length);
    text[length] = '\0';
    if (!length) {
        while (trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return 1;
    }
    int opens = 0;
    if (text[length - 1] == '{') { text[--length] = '\0'; opens = 1; }
    trim(&text, &length);
    text[length] = '\0';
    if (!length && opens) {
        int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 1);
        while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return ok;
    }
    if (!length) {
        while (trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return 1;
    }

    if (!strncmp(text, "class ", 6) || !strncmp(text, "public class ", 12) ||
        !strncmp(text, "final class ", 12) || !strncmp(text, "struct ", 7) ||
        !strncmp(text, "namespace ", 10)) {
        if (opens) {
            int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 1);
            while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
            return ok;
        }
        return 1;
    }
    if (!strncmp(text, "else", 4) && (text[4] == '\0' || text[4] == ' ')) {
        if (opens) {
            if (!append_python_line(python, *depth, "else:", 5)) return 0;
            int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0);
            while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
            return ok;
        }
        return append_python_line(python, *depth, "else:", 5);
    }
    if (!strncmp(text, "if ", 3) || !strncmp(text, "if(", 3) ||
        !strncmp(text, "while ", 6) || !strncmp(text, "while(", 6)) {
        char *open = strchr(text, '(');
        char *close = open ? strrchr(open, ')') : NULL;
        if (!open || !close || (close[1] && !isspace((unsigned char)close[1]))) {
            snprintf(message, message_size, "Line %zu: malformed C-family condition.", line_number);
            return 0;
        }
        *close = '\0';
        char condition[3072];
        snprintf(condition, sizeof(condition), "%s %s:", !strncmp(text, "if", 2) ? "if" : "while", open + 1);
        if (!normalize_operators(condition, sizeof(condition)) ||
            !append_python_line(python, *depth, condition, strlen(condition))) return 0;
        if (!opens) {
            snprintf(message, message_size, "Line %zu: C-family control statements require a braced body.", line_number);
            return 0;
        }
        int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0);
        while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return ok;
    }
    if (!strncmp(text, "for ", 4) || !strncmp(text, "for(", 4)) {
        char statement[3072];
        if (!normalize_c_for(text, statement) || !opens ||
            !append_python_line(python, *depth, statement, strlen(statement))) {
            snprintf(message, message_size, "Line %zu: only for loops with a start value, '<' or '<=', and a unit increment are supported.", line_number);
            return 0;
        }
        int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0);
        while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return ok;
    }

    if (opens && !strchr(text, '=') && strchr(text, '(') && strrchr(text, ')')) {
        char *open = strchr(text, '(');
        char *close = strrchr(open, ')');
        if (!strncmp(text, "int main(", 9) || !strncmp(text, "void main(", 10) ||
            !strncmp(text, "public static void main(", 24)) {
            int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 1);
            while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
            return ok;
        }
        char name[128], parameters[2048];
        char *name_start = open;
        while (name_start > text && (isalnum((unsigned char)name_start[-1]) || name_start[-1] == '_')) name_start--;
        size_t name_length = (size_t)(open - name_start);
        if (!name_length || name_length >= sizeof(name)) {
            snprintf(message, message_size, "Line %zu: unsupported function declaration.", line_number);
            return 0;
        }
        memcpy(name, name_start, name_length); name[name_length] = '\0';
        *close = '\0';
        if (!normalize_parameters(open + 1, parameters)) {
            snprintf(message, message_size, "Line %zu: unsupported function parameters.", line_number);
            return 0;
        }
        char definition[2304];
        snprintf(definition, sizeof(definition), "def %s(%s):", name, parameters);
        if (!append_python_line(python, *depth, definition, strlen(definition))) return 0;
        int ok = append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0);
        while (ok && trailing_closes > 0) { close_block(blocks, block_count, depth); trailing_closes--; }
        return ok;
    }
    if (opens) {
        snprintf(message, message_size, "Line %zu: unsupported C-family block.", line_number);
        return 0;
    }
    remove_semicolon(text);
    if (!strcmp(text, "return 0") && !*depth) return 1;
    if (!strncmp(text, "System.out.println(", 19)) {
        char *open = strchr(text, '('); char *close = strrchr(text, ')');
        if (!open || !close || close[1]) goto unsupported;
        memmove(text, "print(", 6);
        size_t tail = strlen(open + 1);
        memmove(text + 6, open + 1, tail);
        text[5 + tail] = '\0';
        size_t current = strlen(text);
        if (current + 2 >= 4097) goto unsupported;
        text[current] = ')'; text[current + 1] = '\0';
    } else if (!strncmp(text, "printf(", 7) || !strncmp(text, "puts(", 5)) {
        char *open = strchr(text, '('); char *close = strrchr(text, ')');
        if (!open || !close || close[1]) goto unsupported;
        char *argument = open + 1;
        char *comma = strchr(argument, ',');
        if (comma) {
            size_t format_length = (size_t)(comma - argument);
            while (format_length && isspace((unsigned char)argument[format_length - 1])) format_length--;
            size_t begin = 0;
            while (begin < format_length && isspace((unsigned char)argument[begin])) begin++;
            if (format_length - begin != 6 || argument[begin] != '"' ||
                argument[begin + 1] != '%' || !strchr("diufsge", argument[begin + 2]) ||
                argument[begin + 3] != '\\' || argument[begin + 4] != 'n' ||
                argument[begin + 5] != '"') goto unsupported;
            argument = comma + 1;
            size_t argument_length = (size_t)(close - argument);
            while (argument_length && isspace((unsigned char)argument[argument_length - 1])) argument_length--;
            while (argument_length && isspace((unsigned char)*argument)) { argument++; argument_length--; }
            if (!argument_length || argument_length >= 3000) goto unsupported;
            argument[argument_length] = '\0';
            char copy[3072];
            snprintf(copy, sizeof(copy), "print(%s)", argument);
            snprintf(text, 4097, "%s", copy);
        } else {
            memmove(text, "print(", 6);
            size_t tail = strlen(open + 1);
            memmove(text + 6, open + 1, tail);
            text[5 + tail] = '\0';
            size_t current = strlen(text);
            if (current + 2 >= 4097) goto unsupported;
            text[current] = ')'; text[current + 1] = '\0';
        }
    } else if (!strncmp(text, "std::cout << ", 13)) {
        char *expr = text + 13;
        char *end = strstr(expr, " << std::endl");
        if (end) *end = '\0';
        if (strstr(expr, " << ")) goto unsupported;
        char copy[3072]; snprintf(copy, sizeof(copy), "print(%s)", expr);
        snprintf(text, 4097, "%s", copy);
    } else strip_declaration(text);
    if (!normalize_operators(text, 4097) ||
        !append_python_line(python, *depth, text, strlen(text))) goto unsupported;
    while (trailing_closes > 0) {
        close_block(blocks, block_count, depth);
        trailing_closes--;
    }
    return 1;
unsupported:
    snprintf(message, message_size, "Line %zu: statement is outside the supported C/C++/Java subset.", line_number);
    return 0;
}

static int normalize_lua_line(char *line, size_t line_number, LangBuffer *python,
        LangBlock blocks[128], size_t *block_count, size_t *depth, char *message, size_t message_size) {
    strip_comment(line, 1);
    char *text = line;
    size_t length = strlen(text);
    trim(&text, &length);
    text[length] = '\0';
    if (!length) return 1;
    if (!strcmp(text, "end")) {
        if (!*block_count) {
            snprintf(message, message_size, "Line %zu: unexpected Lua 'end'.", line_number);
            return 0;
        }
        close_block(blocks, block_count, depth);
        return 1;
    }
    if (!strcmp(text, "else")) return append_python_line(python, *depth, "else:", 5);
    const char *prefix = NULL;
    if (!strncmp(text, "if ", 3) && (length > 5 && !strcmp(text + length - 5, " then"))) {
        text[length - 5] = '\0'; prefix = "if ";
    } else if (!strncmp(text, "while ", 6) && (length > 3 && !strcmp(text + length - 3, " do"))) {
        text[length - 3] = '\0'; prefix = "while ";
    }
    if (prefix) {
        char statement[3072];
        snprintf(statement, sizeof(statement), "%s%s:", prefix, text + strlen(prefix));
        if (!normalize_operators(statement, sizeof(statement)) ||
            !append_python_line(python, *depth, statement, strlen(statement)) ||
            !append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0)) return 0;
        return 1;
    }
    if (!strncmp(text, "function ", 9)) {
        size_t n = strlen(text);
        if (n < 11 || text[n - 1] != ')') goto unsupported;
        text[n - 1] = '\0';
        char *open = strchr(text + 9, '(');
        if (!open) goto unsupported;
        *open = '\0';
        char statement[2048];
        snprintf(statement, sizeof(statement), "def %s(%s):", text + 9, open + 1);
        if (!append_python_line(python, *depth, statement, strlen(statement)) ||
            !append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0)) return 0;
        return 1;
    }
    if (!strncmp(text, "for ", 4)) {
        char *equals = strchr(text + 4, '=');
        char *comma = equals ? strchr(equals + 1, ',') : NULL;
        char *do_suffix = strstr(text, " do");
        if (!equals || !comma || !do_suffix || do_suffix[3]) goto unsupported;
        *equals = '\0'; *comma = '\0'; *do_suffix = '\0';
        char variable[128], start[512], stop[512];
        char *var = text + 4; size_t vlen = strlen(var); trim(&var, &vlen); var[vlen] = '\0';
        char *from = equals + 1; size_t flen = (size_t)(comma - from); trim(&from, &flen); from[flen] = '\0';
        char *to = comma + 1; size_t tlen = (size_t)(do_suffix - to); trim(&to, &tlen); to[tlen] = '\0';
        snprintf(variable, sizeof(variable), "%s", var);
        snprintf(start, sizeof(start), "%s", from);
        snprintf(stop, sizeof(stop), "%s", to);
        char statement[1200];
        snprintf(statement, sizeof(statement), "for %s in range(%s, %s + 1):", variable, start, stop);
        if (!append_python_line(python, *depth, statement, strlen(statement)) ||
            !append_python_block(python, *depth, "", 0, blocks, block_count, depth, 0)) return 0;
        return 1;
    }
    if (starts(text, length, "local ")) memmove(text, text + 6, strlen(text + 6) + 1);
    if (!strncmp(text, "print(", 6)) {
        if (!append_python_line(python, *depth, text, strlen(text))) goto unsupported;
        return 1;
    }
    if (!normalize_operators(text, 4097) ||
        !append_python_line(python, *depth, text, strlen(text))) goto unsupported;
    return 1;
unsupported:
    snprintf(message, message_size, "Line %zu: statement is outside the supported Lua subset.", line_number);
    return 0;
}

int vklang_transpile(const char *language, const char *source, size_t length,
        char **output, size_t *output_length, char *message, size_t message_size) {
    if (!language || !source || !output || !output_length || !message || !message_size) return 0;
    int lua = !strcmp(language, "lua");
    if (!lua && strcmp(language, "c") && strcmp(language, "cpp") && strcmp(language, "java")) {
        snprintf(message, message_size, "Unknown source language.");
        return 0;
    }
    *output = NULL;
    *output_length = 0;
    message[0] = '\0';
    LangBuffer python = {0};
    LangBlock blocks[128] = {{0}};
    size_t block_count = 0, depth = 0, line_number = 0, start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && source[end] != '\n' && source[end] != '\r') end++;
        line_number++;
        size_t line_length = end - start;
        if (line_length > 4096) {
            snprintf(message, message_size, "Line %zu: source line exceeds 4096 bytes.", line_number);
            free(python.data);
            return 0;
        }
        char line[4097];
        memcpy(line, source + start, line_length);
        line[line_length] = '\0';
        start = end + 1;
        if (end < length && source[end] == '\r' && start < length && source[start] == '\n') start++;
        size_t previous_length = python.length;
        int ok = lua ? normalize_lua_line(line, line_number, &python, blocks,
                &block_count, &depth, message, message_size) :
            normalize_c_line(line, line_number, &python, blocks, &block_count, &depth, message, message_size);
        if (!ok) {
            if (!message[0]) snprintf(message, message_size, "Line %zu: could not normalize source.", line_number);
            free(python.data);
            return 0;
        }
        if (python.length == previous_length && !append(&python, "\n", 1)) {
            snprintf(message, message_size, "Out of memory.");
            free(python.data);
            return 0;
        }
    }
    if (block_count) {
        snprintf(message, message_size, "Line %zu: source ends before all blocks are closed.", line_number);
        free(python.data);
        return 0;
    }
    if (!python.data) {
        python.data = calloc(1, 1);
        if (!python.data) {
            snprintf(message, message_size, "Out of memory.");
            return 0;
        }
    }
    int ok = vkpy_transpile(python.data, python.length, output, output_length, message, message_size);
    free(python.data);
    return ok;
}
