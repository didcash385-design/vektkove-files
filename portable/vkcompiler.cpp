#include "vkcompiler.h"
#include "vkopcodes.h"
#include "vkcodec.h"
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <vector>
#include "vkcompat.h"

typedef VkBuffer Buffer;
typedef struct { const char *aliases; int opcode; int arity; } Definition;

static const Definition definitions[] = {
#define VK_COMMAND(mac, portable, arity, aliases) { aliases, portable, arity },
#include "vkcommands.inc"
#undef VK_COMMAND
};
#define DEFINITION_COUNT (sizeof(definitions) / sizeof(definitions[0]))

typedef struct { int opcode; int arity; const char *literal; char literal_buffer[8]; } Command;

static int lookup(const char *word, Command *command) {
    static const char *prefixes[] = {"", "vk_", "do_", "op_"};
    for (size_t index = 0; index < DEFINITION_COUNT; index++) {
        const char *cursor = definitions[index].aliases;
        while (*cursor) {
            const char *end = strchr(cursor, ' ');
            size_t length = end ? (size_t)(end - cursor) : strlen(cursor);
            size_t prefix_count = (definitions[index].opcode == OP_ADD || definitions[index].opcode == OP_IMPORT) ? 1 : 4;
            for (size_t prefix = 0; prefix < prefix_count; prefix++) {
                size_t plen = strlen(prefixes[prefix]);
                if (strlen(word) == plen + length && !strncmp(word, prefixes[prefix], plen) && !strncmp(word + plen, cursor, length)) {
                    command->opcode = definitions[index].opcode;
                    command->arity = definitions[index].arity;
                    command->literal = NULL;
                    return 1;
                }
            }
            cursor += length + (end ? 1 : 0);
        }
    }
    return 0;
}
static int arity_matches(size_t operand_count, int expected) {
    return expected >= 0 ? operand_count == (size_t)expected : operand_count >= (size_t)-expected;
}

static int buffer_append(Buffer *buffer, const void *bytes, size_t length) {
    if (length > SIZE_MAX - buffer->size) return 0;
    if (buffer->size + length > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity : 256;
        while (capacity < buffer->size + length) {
            if (capacity > SIZE_MAX / 2) { capacity = buffer->size + length; break; }
            capacity *= 2;
        }
        unsigned char *grown = realloc(buffer->data, capacity);
        if (!grown) return 0;
        buffer->data = grown; buffer->capacity = capacity;
    }
    if (length) memcpy(buffer->data + buffer->size, bytes, length);
    buffer->size += length;
    return 1;
}
static int append_operand(Buffer *buffer, const char *text, size_t length) {
    unsigned char header[4] = {(unsigned char)(length >> 24), (unsigned char)(length >> 16), (unsigned char)(length >> 8), (unsigned char)length};
    return buffer_append(buffer, header, 4) && buffer_append(buffer, text, length);
}

static char *copy_text(const char *text, size_t length) {
    char *copy = malloc(length + 1);
    if (copy) { memcpy(copy, text, length); copy[length] = '\0'; }
    return copy;
}

static int valid_name(const char *name) {
    if (!*name || isdigit((unsigned char)name[0])) return 0;
    for (const char *c = name; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_') return 0;
    return 1;
}

/* ---------- compiler ---------- */
static int tokenize(const char *line, size_t length, char ***tokens, size_t *token_count, const char **problem) {
    char **list = NULL; size_t count = 0, position = 0;
    *problem = NULL;
    while (position < length) {
        char character = line[position];
        if (character == ' ' || character == '\t' || character == '\v' || character == '\f') { position++; continue; }
        if (character == '#') break;
        size_t start = position;
        if (character == '"') {
            position++;
            int escaped = 0, closed = 0;
            while (position < length) {
                character = line[position++];
                if (!escaped && character == '"') { closed = 1; break; }
                escaped = (!escaped && character == '\\');
            }
            if (!closed) { *problem = "Unterminated string."; goto fail; }
        } else {
            while (position < length && line[position] != ' ' && line[position] != '\t' && line[position] != '\v' && line[position] != '\f' && line[position] != '#') position++;
        }
        char **grown = realloc(list, (count + 1) * sizeof(char *));
        if (!grown) { *problem = "Out of memory."; goto fail; }
        list = grown;
        list[count] = malloc(position - start + 1);
        if (!list[count]) { *problem = "Out of memory."; goto fail; }
        memcpy(list[count], line + start, position - start);
        list[count][position - start] = '\0';
        count++;
    }
    *tokens = list; *token_count = count;
    return 1;
fail:
    for (size_t index = 0; index < count; index++) free(list[index]);
    free(list);
    return 0;
}

static void free_tokens(char **tokens, size_t count) {
    for (size_t index = 0; index < count; index++) free(tokens[index]);
    free(tokens);
}

static int valid_name(const char *name);
static char *copy_text(const char *text, size_t length);

typedef struct { char *name; size_t arity, line, parent; } FunctionSignature;
typedef struct { char *name; size_t arity, line; } FunctionCall;

static void free_compile_functions(FunctionSignature *functions, size_t function_count,
        FunctionCall *calls, size_t call_count, char *active_function) {
    (void)active_function;
    for (size_t index = 0; index < function_count; index++) free(functions[index].name);
    for (size_t index = 0; index < call_count; index++) free(calls[index].name);
    free(functions);
    free(calls);
}

static int nested_function_visible(const FunctionSignature *functions, size_t function_count,
        const std::vector<size_t> &function_stack, const char *name) {
    for (size_t depth = function_stack.size(); depth > 0; depth--) {
        size_t parent = function_stack[depth - 1];
        for (size_t i = 0; i < function_count; i++)
            if (functions[i].parent == parent && !strcmp(functions[i].name, name)) return 1;
    }
    return 0;
}

int vk_compile_source(const char *source, size_t length, Buffer *out, char *message, size_t message_size) {
    out->size = 0;
    if (message_size) message[0] = '\0';
    if (!buffer_append(out, "VK01", 4)) { snprintf(message, message_size, "Out of memory."); return 0; }
    size_t line_start = 0, line_number = 1, scope_depth = 0, try_depth = 0;
    std::vector<size_t> try_scope_depths;
    std::vector<int> try_function_owners;
    int imported_ui = 0, saw_ui = 0, declared_role = 0, saw_instruction = 0;
    FunctionSignature *functions = NULL;
    size_t function_count = 0;
    FunctionCall *calls = NULL;
    size_t call_count = 0;
    char *active_function = NULL;
    std::vector<size_t> function_stack;
    for (size_t index = 0; index <= length; index++) {
        if (index < length && source[index] != '\n' && source[index] != '\r') continue;
        size_t line_length = index - line_start;
        char **tokens = NULL; size_t count = 0; const char *problem = NULL;
        if (!tokenize(source + line_start, line_length, &tokens, &count, &problem)) {
            snprintf(message, message_size, "Line %zu: %s", line_number, problem);
            free_compile_functions(functions, function_count, calls, call_count, active_function);
            return 0;
        }
        if (count) {
            char lowered[256]; size_t word_length = strlen(tokens[0]);
            Command command;
            if (word_length >= sizeof(lowered)) lowered[0] = '\0';
            else { for (size_t k = 0; k <= word_length; k++) lowered[k] = (char)tolower((unsigned char)tokens[0][k]); }
            if (!lookup(lowered, &command) || !arity_matches(count - 1, command.arity) ||
                count - 1 + (command.literal ? 1u : 0u) > UINT8_MAX) {
                snprintf(message, message_size, "Line %zu: Unknown command or wrong number of operands.", line_number);
                free_tokens(tokens, count);
                free_compile_functions(functions, function_count, calls, call_count, active_function);
                return 0;
            }
            if (command.opcode == OP_FUNCTION) {
                if (try_depth) {
                    snprintf(message, message_size, "Line %zu: A function cannot begin inside a try block.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                if (scope_depth || !valid_name(tokens[1])) {
                    snprintf(message, message_size, "Line %zu: A function needs a valid name and must begin outside a scope.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                for (size_t existing = 0; existing < function_count; existing++) {
                    size_t parent = function_stack.empty() ? SIZE_MAX : function_stack.back();
                    if (functions[existing].parent == parent && !strcmp(functions[existing].name, tokens[1])) {
                        snprintf(message, message_size, "Line %zu: Function %s is already defined.", line_number, tokens[1]);
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count, active_function);
                        return 0;
                    }
                }
                for (size_t parameter = 2; parameter < count; parameter++) {
                    if (!valid_name(tokens[parameter])) {
                        snprintf(message, message_size, "Line %zu: Invalid function parameter %s.", line_number, tokens[parameter]);
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count, active_function);
                        return 0;
                    }
                    for (size_t previous = 2; previous < parameter; previous++) {
                        if (!strcmp(tokens[previous], tokens[parameter])) {
                            snprintf(message, message_size, "Line %zu: Duplicate function parameter %s.", line_number, tokens[parameter]);
                            free_tokens(tokens, count);
                            free_compile_functions(functions, function_count, calls, call_count, active_function);
                            return 0;
                        }
                    }
                }
                FunctionSignature *grown = realloc(functions, (function_count + 1) * sizeof(*functions));
                if (!grown) {
                    snprintf(message, message_size, "Out of memory.");
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                functions = grown;
                functions[function_count].name = copy_text(tokens[1], strlen(tokens[1]));
                functions[function_count].arity = count - 2;
                functions[function_count].line = line_number;
                functions[function_count].parent = function_stack.empty() ? SIZE_MAX : function_stack.back();
                if (!functions[function_count].name) {
                    snprintf(message, message_size, "Out of memory.");
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count + 1, calls, call_count, active_function);
                    return 0;
                }
                function_stack.push_back(function_count);
                active_function = functions[function_count].name;
                function_count++;
            } else if (command.opcode == OP_ENDFUNCTION) {
                if (!active_function || scope_depth || try_depth) {
                    snprintf(message, message_size, "Line %zu: end_function has no matching function or an open scope or try.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                function_stack.pop_back();
                active_function = function_stack.empty() ? NULL : functions[function_stack.back()].name;
            } else if (command.opcode == OP_RETURN && function_stack.empty()) {
                snprintf(message, message_size, "Line %zu: return must be inside a function.", line_number);
                free_tokens(tokens, count);
                free_compile_functions(functions, function_count, calls, call_count, active_function);
                return 0;
            } else if (command.opcode == OP_CALL || command.opcode == OP_TASKSTART) {
                if (!function_stack.empty() && tokens[2][0] != '$' &&
                        nested_function_visible(functions, function_count, function_stack, tokens[2])) {
                    size_t length = strlen(tokens[2]);
                    char *dynamic_target = malloc(length + 2);
                    if (!dynamic_target) {
                        snprintf(message, message_size, "Out of memory.");
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count, active_function);
                        return 0;
                    }
                    dynamic_target[0] = '$';
                    memcpy(dynamic_target + 1, tokens[2], length + 1);
                    free(tokens[2]);
                    tokens[2] = dynamic_target;
                }
                if (!valid_name(tokens[1]) || !(valid_name(tokens[2]) ||
                        (tokens[2][0] == '$' && valid_name(tokens[2] + 1)))) {
                    snprintf(message, message_size, "Line %zu: call needs a result variable and function name.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                if (tokens[2][0] != '$') {
                    FunctionCall *grown = realloc(calls, (call_count + 1) * sizeof(*calls));
                    if (!grown) {
                        snprintf(message, message_size, "Out of memory.");
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count, active_function);
                        return 0;
                    }
                    calls = grown;
                    calls[call_count].name = copy_text(tokens[2], strlen(tokens[2]));
                    calls[call_count].arity = count - 3;
                    calls[call_count].line = line_number;
                    if (!calls[call_count].name) {
                        snprintf(message, message_size, "Out of memory.");
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count + 1, active_function);
                        return 0;
                    }
                    call_count++;
                }
            } else if (command.opcode == OP_CLOSURE) {
                if (!valid_name(tokens[1]) || !valid_name(tokens[2])) {
                    snprintf(message, message_size, "Line %zu: closure needs a result variable and function name.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                for (size_t capture = 3; capture < count; capture++) {
                    if (!valid_name(tokens[capture])) {
                        snprintf(message, message_size, "Line %zu: Invalid capture name.", line_number);
                        free_tokens(tokens, count);
                        free_compile_functions(functions, function_count, calls, call_count, active_function);
                        return 0;
                    }
                    for (size_t previous = 3; previous < capture; previous++) {
                        if (!strcmp(tokens[capture], tokens[previous])) {
                            snprintf(message, message_size, "Line %zu: Duplicate capture name.", line_number);
                            free_tokens(tokens, count);
                            free_compile_functions(functions, function_count, calls, call_count, active_function);
                            return 0;
                        }
                    }
                }
            }
            if (command.opcode == OP_TRY) {
                if (!valid_name(tokens[1]) || !valid_name(tokens[2])) {
                    snprintf(message, message_size, "Line %zu: try needs a catch label and valid error variable.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                try {
                    try_scope_depths.push_back(scope_depth);
                    try_function_owners.push_back(active_function != NULL);
                } catch (const std::bad_alloc &) {
                    snprintf(message, message_size, "Out of memory.");
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                try_depth++;
            } else if (command.opcode == OP_ENDTRY) {
                if (!try_depth || try_scope_depths[try_depth - 1] != scope_depth ||
                        try_function_owners[try_depth - 1] != (active_function != NULL)) {
                    snprintf(message, message_size, "Line %zu: end_try must match its try function and scope.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                try_depth--;
                try_scope_depths.pop_back();
                try_function_owners.pop_back();
            }
            if (command.opcode == OP_ENDSCOPE) {
                if (try_depth && try_scope_depths[try_depth - 1] >= scope_depth) {
                    snprintf(message, message_size, "Line %zu: end_scope cannot close a scope with an open try block.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                if (!scope_depth) {
                    snprintf(message, message_size, "Line %zu: end_scope has no matching scope.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                scope_depth--;
            }
            if (command.opcode == OP_SERVERSCRIPT || command.opcode == OP_LOCALSCRIPT) {
                if (declared_role || saw_instruction) {
                    snprintf(message, message_size, "Line %zu: Declare one script role as the first instruction.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
                declared_role = 1;
            } else saw_instruction = 1;
            if (command.opcode == OP_IMPORT) {
                if (count == 4 && !strcmp(tokens[1], "native")) {
                    size_t path_length = strlen(tokens[3]);
                    if (!valid_name(tokens[2]) || path_length < 2 || tokens[3][0] != '"' || tokens[3][path_length - 1] != '"')
                        snprintf(message, message_size, "Line %zu: expected import native alias \"library-path\".", line_number);
                    else command.opcode = OP_NATIVEIMPORT;
                } else if (count != 2 || strcmp(tokens[1], "ui"))
                    snprintf(message, message_size, "Line %zu: expected import ui or import native alias \"library-path\".", line_number);
                else if (imported_ui) snprintf(message, message_size, "Line %zu: UI is already imported.", line_number);
                else if (saw_ui) snprintf(message, message_size, "Line %zu: import ui must come before UI instructions.", line_number);
                else imported_ui = 1;
                if (message[0]) { free_tokens(tokens, count); free_compile_functions(functions, function_count, calls, call_count, active_function); return 0; }
            } else if ((command.opcode >= OP_WINDOW && command.opcode <= OP_UIINPUT) ||
                       (command.opcode >= OP_UICOLOR && command.opcode <= OP_UIAUTOTURN) ||
                       command.opcode == OP_UIID || command.opcode == OP_UIBIND || command.opcode == OP_UIONCLICK ||
                       (command.opcode >= OP_UISCENE3D && command.opcode <= OP_UISPIN3D) ||
                       (command.opcode >= OP_UISCENE2D && command.opcode <= OP_UIKEYMOVE2D) ||
                       (command.opcode >= OP_UIPHYSICS2D && command.opcode <= OP_UIMESH3D) || (command.opcode >= OP_UIKEYMOVE3D && command.opcode <= OP_UIANIMATE3D)) {
                saw_ui = 1;
                if (!imported_ui) {
                    snprintf(message, message_size, "Line %zu: Add import ui before using UI instructions.", line_number);
                    free_tokens(tokens, count);
                    free_compile_functions(functions, function_count, calls, call_count, active_function);
                    return 0;
                }
            }
            if (command.opcode == OP_NATIVECALL &&
                    (!valid_name(tokens[1]) || !valid_name(tokens[2]) || !valid_name(tokens[3]))) {
                snprintf(message, message_size, "Line %zu: native_call needs a result variable, import alias, and function name.", line_number);
                free_tokens(tokens, count);
                free_compile_functions(functions, function_count, calls, call_count, active_function);
                return 0;
            }
            size_t operand_start = command.opcode == OP_NATIVEIMPORT ? 2 : 1;
            unsigned char header[2] = {(unsigned char)command.opcode,
                (unsigned char)(count - operand_start + (command.literal ? 1 : 0))};
            int written = buffer_append(out, header, 2);
            for (size_t operand = operand_start; written && operand < count; operand++)
                written = append_operand(out, tokens[operand], strlen(tokens[operand]));
            if (written && command.literal) written = append_operand(out, command.literal, strlen(command.literal));
            if (!written) {
                snprintf(message, message_size, "Out of memory.");
                free_tokens(tokens, count);
                free_compile_functions(functions, function_count, calls, call_count, active_function);
                return 0;
            }
            if (command.opcode == OP_SCOPE) {
                scope_depth++;
            }
        }
        free_tokens(tokens, count);
        if (index < length && source[index] == '\r' && index + 1 < length && source[index + 1] == '\n') index++;
        line_start = index + 1;
        line_number++;
    }
    if (scope_depth) { snprintf(message, message_size, "scope is missing end_scope."); free_compile_functions(functions, function_count, calls, call_count, active_function); return 0; }
    if (try_depth) { snprintf(message, message_size, "try is missing end_try."); free_compile_functions(functions, function_count, calls, call_count, active_function); return 0; }
    if (!function_stack.empty()) {
        snprintf(message, message_size, "Function %s is missing end_function.", active_function);
        free_compile_functions(functions, function_count, calls, call_count, active_function);
        return 0;
    }
    for (size_t call = 0; call < call_count; call++) {
        size_t target = 0;
        while (target < function_count && (functions[target].parent != SIZE_MAX ||
                strcmp(functions[target].name, calls[call].name))) target++;
        if (target == function_count) {
            snprintf(message, message_size, "Line %zu: Unknown function %s.", calls[call].line, calls[call].name);
            free_compile_functions(functions, function_count, calls, call_count, active_function);
            return 0;
        }
        if (functions[target].arity != calls[call].arity) {
            snprintf(message, message_size, "Line %zu: Function %s expects %zu argument(s), got %zu.",
                    calls[call].line, calls[call].name, functions[target].arity, calls[call].arity);
            free_compile_functions(functions, function_count, calls, call_count, active_function);
            return 0;
        }
    }
    free_compile_functions(functions, function_count, calls, call_count, active_function);
    return 1;
}

void vk_free_instructions(VkInstruction *instructions, size_t count) {
    for (size_t index = 0; index < count; index++) {
        for (size_t operand = 0; operand < instructions[index].count; operand++)
            free(instructions[index].operands[operand]);
        free(instructions[index].operands);
    }
    free(instructions);
}

int vk_decode_bytecode(const unsigned char *data, size_t length, VkInstruction **result,
                       size_t *count_out, char *message, size_t message_size) {
    *result = NULL;
    *count_out = 0;
    if (message_size) message[0] = '\0';
    if (length < 4 || memcmp(data, "VK01", 4)) {
        snprintf(message, message_size, "Invalid Vektkove bytecode.");
        return 0;
    }
    VkInstruction *list = NULL;
    size_t count = 0, capacity = 0, position = 4;
    while (position < length) {
        if (length - position < 2) { snprintf(message, message_size, "Truncated instruction."); goto fail; }
        int opcode = data[position++];
        size_t operands = data[position++];
        if (count == capacity) {
            const size_t maximum = SIZE_MAX / sizeof(*list);
            if (capacity == maximum) goto fail;
            size_t next = capacity == 0 ? 64 : capacity > maximum / 2 ? maximum : capacity * 2;
            VkInstruction *grown = realloc(list, next * sizeof(*list));
            if (!grown) goto fail;
            list = grown;
            capacity = next;
        }
        list[count].opcode = opcode;
        list[count].count = operands;
        list[count].operands = calloc(operands ? operands : 1, sizeof(char *));
        if (!list[count].operands) goto fail;
        count++;
        for (size_t operand = 0; operand < operands; operand++) {
            if (length - position < 4) { snprintf(message, message_size, "Truncated operand."); goto fail; }
            size_t operand_length = ((size_t)data[position] << 24) | ((size_t)data[position + 1] << 16) |
                                    ((size_t)data[position + 2] << 8) | data[position + 3];
            position += 4;
            if (operand_length > length - position) { snprintf(message, message_size, "Truncated operand."); goto fail; }
            if (memchr(data + position, '\0', operand_length) || !vkc_valid_utf8(data + position, operand_length)) {
                snprintf(message, message_size, "Invalid operand encoding.");
                goto fail;
            }
            list[count - 1].operands[operand] = copy_text((const char *)data + position, operand_length);
            if (!list[count - 1].operands[operand]) goto fail;
            position += operand_length;
        }
        int expected = opcode == OP_NATIVEIMPORT ? 2 : INT_MIN;
        for (size_t index = 0; index < DEFINITION_COUNT; index++) {
            if (definitions[index].opcode == opcode) { expected = definitions[index].arity; break; }
        }
        if (expected == INT_MIN || !arity_matches(operands, expected)) {
            snprintf(message, message_size, "Invalid instruction.");
            goto fail;
        }
    }
    *result = list;
    *count_out = count;
    return 1;
fail:
    if (!message_size || !message[0]) snprintf(message, message_size, "Out of memory.");
    vk_free_instructions(list, count);
    return 0;
}
