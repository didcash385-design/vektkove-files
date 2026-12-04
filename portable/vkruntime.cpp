#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <future>
#include <atomic>
#include <chrono>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>
#include <sodium.h>
#include "vkcodec.h"
#include "vkcrypto.h"
#include "vkmodules.h"
#include "vknative.h"
#include "vkpackage.h"
#include "vklang.h"
#include "vkai.h"
#include "vkpy.h"
#include "vkpython.h"
#include "vkemulator.h"
#include "vkclock.h"
#include "vkfile.h"
#include "vkopcodes.h"
#include "vknumeric.h"
#include "vkcompiler.h"
#include "vkcore.h"
#include "vkruntime.h"
#include "../third_party/cjson/cJSON.h"
#define VK_VERSION "2.2.0"
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#define getcwd _getcwd
typedef SOCKET VkSocket;
#define VK_INVALID_SOCKET INVALID_SOCKET
#else
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
typedef int VkSocket;
#define VK_INVALID_SOCKET (-1)
#endif
#include "vkcompat.h"

#include "vkhelpers.h"

/* ---------- runtime ---------- */
typedef struct Closure Closure;
typedef struct ParallelTask ParallelTask;
typedef struct { int is_number; double number; char *text; int is_list; int is_map; Closure *closure; ParallelTask *task; } Value;
typedef struct CapturedCell { Value value; struct CapturedCell *next, *gray; int marked; } CapturedCell;
typedef struct { char *name; Value value; CapturedCell *cell; } Variable;
typedef VkInstruction Instruction;
typedef struct { Variable *items; size_t count; } Variables;
struct Closure { size_t start; Variables captures; Closure *next, *gray; int marked; };
typedef struct { Closure *closures; CapturedCell *cells; size_t closure_count, cell_count, next_collection; } ClosureArena;
typedef struct TaskArena { ParallelTask *tasks; size_t pending, count; } TaskArena;
struct ParallelTask {
    std::future<void> *future;
    ParallelTask *next, *gray;
    size_t start, argument_count;
    Value *arguments, result;
    Closure *callable;
    ClosureArena input_arena, result_arena;
    TaskArena input_tasks, result_tasks;
    Buffer output;
    int success, waited, marked, output_consumed, script_role, result_imported;
    int emulate_ui;
    char error[512];
};
typedef struct { const char *name; size_t start, end, arity, parent; } RuntimeFunction;
typedef struct {
    size_t return_index;
    char *result_name;
    Variables caller_variables;
    Variables *caller_scope_stack;
    size_t caller_scope_depth, caller_scope_capacity;
} FunctionFrame;
typedef struct {
    size_t target, frame_depth, scope_depth;
    char *error_name;
} TryHandler;

static void value_clear(Value *value) { free(value->text); memset(value, 0, sizeof(*value)); }
static Value *variable_value(Variable *variable) { return variable->cell ? &variable->cell->value : &variable->value; }
static const Value *variable_const_value(const Variable *variable) { return variable->cell ? &variable->cell->value : &variable->value; }
static char *format_number(double number) {
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.16g", number);
    return copy_text(buffer, strlen(buffer));
}
static int value_is_text(const Value *value) { return !value->is_number && !value->is_list && !value->is_map && !value->closure && !value->task; }
static char *value_text(const Value *value) { return value->closure ? copy_text("<closure>", 9) : value->task ? copy_text("<task>", 6) : value->is_number ? format_number(value->number) : copy_text(value->text ? value->text : "", value->text ? strlen(value->text) : 0); }

static int compare_json_keys(const void *left, const void *right) {
    const cJSON *a = *(const cJSON * const *)left;
    const cJSON *b = *(const cJSON * const *)right;
    return strcmp(a->string ? a->string : "", b->string ? b->string : "");
}

static cJSON *canonical_json_copy(const cJSON *value) {
    if (cJSON_IsArray(value)) {
        cJSON *array = cJSON_CreateArray();
        if (!array) return NULL;
        for (const cJSON *item = value->child; item; item = item->next) {
            cJSON *copy = canonical_json_copy(item);
            if (!copy || !cJSON_AddItemToArray(array, copy)) { cJSON_Delete(copy); cJSON_Delete(array); return NULL; }
        }
        return array;
    }
    if (!cJSON_IsObject(value)) return cJSON_Duplicate(value, 0);
    size_t count = 0;
    for (const cJSON *item = value->child; item; item = item->next) count++;
    const cJSON **items = count ? (const cJSON **)malloc(count * sizeof(*items)) : NULL;
    if (count && !items) return NULL;
    size_t index = 0;
    for (const cJSON *item = value->child; item; item = item->next) items[index++] = item;
    if (count > 1) qsort(items, count, sizeof(*items), compare_json_keys);
    cJSON *object = cJSON_CreateObject();
    if (!object) { free(items); return NULL; }
    for (index = 0; index < count; index++) {
        cJSON *copy = canonical_json_copy(items[index]);
        if (!copy || !cJSON_AddItemToObject(object, items[index]->string, copy)) {
            cJSON_Delete(copy); cJSON_Delete(object); free(items); return NULL;
        }
    }
    free(items);
    return object;
}

static char *canonical_json_text(const cJSON *value) {
    cJSON *canonical = canonical_json_copy(value);
    if (!canonical) return NULL;
    char *text = cJSON_PrintUnformatted(canonical);
    cJSON_Delete(canonical);
    return text;
}

static cJSON *value_to_json(const Value *value) {
    if (value->closure || value->task) return NULL;
    if (value->is_number) return isfinite(value->number) ? cJSON_CreateNumber(value->number) : NULL;
    if (value->is_list || value->is_map) {
        cJSON *parsed = value->text ? cJSON_Parse(value->text) : NULL;
        if (!parsed || (value->is_list && !cJSON_IsArray(parsed)) || (value->is_map && !cJSON_IsObject(parsed))) { cJSON_Delete(parsed); return NULL; }
        cJSON *copy = canonical_json_copy(parsed);
        cJSON_Delete(parsed);
        return copy;
    }
    return cJSON_CreateString(value->text ? value->text : "");
}

static int value_from_json(const cJSON *item, Value *value) {
    memset(value, 0, sizeof(*value));
    if (cJSON_IsNumber(item) && isfinite(item->valuedouble)) {
        value->is_number = 1; value->number = item->valuedouble; return 1;
    }
    if (cJSON_IsBool(item)) {
        value->is_number = 1; value->number = cJSON_IsTrue(item) ? 1 : 0; return 1;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        value->text = copy_text(item->valuestring, strlen(item->valuestring));
        return value->text != NULL;
    }
    if (cJSON_IsArray(item) || cJSON_IsObject(item)) {
        value->text = canonical_json_text(item);
        value->is_list = cJSON_IsArray(item);
        value->is_map = cJSON_IsObject(item);
        if (!value->text) { value_clear(value); return 0; }
        return 1;
    }
    return 0;
}

static cJSON *parse_collection(const Value *value, int expect_map) {
    if (expect_map ? !value->is_map : !value->is_list) return NULL;
    cJSON *collection = value->text ? cJSON_Parse(value->text) : NULL;
    if (!collection || (expect_map ? !cJSON_IsObject(collection) : !cJSON_IsArray(collection))) {
        cJSON_Delete(collection);
        return NULL;
    }
    return collection;
}

static int collection_size(const Value *value) {
    cJSON *collection = parse_collection(value, value->is_map);
    if (!collection) return -1;
    int count = value->is_map ? 0 : cJSON_GetArraySize(collection);
    if (value->is_map) for (const cJSON *item = collection->child; item; item = item->next) count++;
    cJSON_Delete(collection);
    return count;
}

static int value_from_collection(cJSON *collection, int is_map, Value *value) {
    memset(value, 0, sizeof(*value));
    value->text = canonical_json_text(collection);
    value->is_list = !is_map;
    value->is_map = is_map;
    if (!value->text) { value_clear(value); return 0; }
    return 1;
}


static int validate_json_value(const cJSON *item, size_t depth) {
    if (depth > 128) return 0;
    if (cJSON_IsNumber(item)) return isfinite(item->valuedouble);
    if (cJSON_IsBool(item)) return 1;
    if (cJSON_IsString(item)) return item->valuestring && valid_utf8((const unsigned char *)item->valuestring, strlen(item->valuestring));
    if (cJSON_IsArray(item)) {
        for (const cJSON *child = item->child; child; child = child->next) if (!validate_json_value(child, depth + 1)) return 0;
        return 1;
    }
    if (cJSON_IsObject(item)) {
        for (const cJSON *child = item->child; child; child = child->next) {
            if (!child->string || !valid_utf8((const unsigned char *)child->string, strlen(child->string))) return 0;
            for (const cJSON *other = item->child; other != child; other = other->next)
                if (other->string && !strcmp(other->string, child->string)) return 0;
            if (!validate_json_value(child, depth + 1)) return 0;
        }
        return 1;
    }
    return 0;
}

static int is_number_token(const char *token, double *number) {
    /* Mirrors NSScanner scanDouble: decimal only, optional sign, no hex/inf/nan. */
    const char *cursor = token;
    if (*cursor == '+' || *cursor == '-') cursor++;
    if (!isdigit((unsigned char)*cursor) && !(*cursor == '.' && isdigit((unsigned char)cursor[1]))) return 0;
    while (isdigit((unsigned char)*cursor)) cursor++;
    if (*cursor == '.') { cursor++; while (isdigit((unsigned char)*cursor)) cursor++; }
    if (*cursor == 'e' || *cursor == 'E') {
        const char *exponent = cursor + 1;
        if (*exponent == '+' || *exponent == '-') exponent++;
        if (isdigit((unsigned char)*exponent)) { while (isdigit((unsigned char)*exponent)) exponent++; cursor = exponent; }
    }
    if (*cursor != '\0') return 0;
    errno = 0;
    char *end = NULL;
    double parsed = strtod(token, &end);
    if (end == token || !isfinite(parsed)) return 0;
    *number = parsed;
    return 1;
}

/* Decode a JSON string literal; returns malloc'd UTF-8 or NULL. */
static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int read_hex4(const char *text, unsigned *result) {
    unsigned value = 0;
    for (int index = 0; index < 4; index++) { int digit = hex_digit(text[index]); if (digit < 0) return 0; value = value * 16 + (unsigned)digit; }
    *result = value; return 1;
}
static char *decode_string(const char *token) {
    size_t length = strlen(token);
    if (length < 2 || token[length - 1] != '"') return NULL;
    char *out = malloc(length * 2 + 1);
    if (!out) return NULL;
    size_t destination = 0;
    for (size_t index = 1; index < length - 1; index++) {
        unsigned char c = (unsigned char)token[index];
        if (c < 0x20) { free(out); return NULL; }
        if (c != '\\') { out[destination++] = (char)c; continue; }
        if (++index >= length - 1) { free(out); return NULL; }
        char e = token[index];
        if (e == 'n') out[destination++] = '\n'; else if (e == 't') out[destination++] = '\t'; else if (e == 'r') out[destination++] = '\r';
        else if (e == 'b') out[destination++] = '\b'; else if (e == 'f') out[destination++] = '\f';
        else if (e == '"' || e == '\\' || e == '/') out[destination++] = e;
        else if (e == 'u') {
            unsigned code;
            if (index + 4 >= length || !read_hex4(token + index + 1, &code)) { free(out); return NULL; }
            index += 4;
            if (code == 0) { free(out); return NULL; }
            if (code >= 0xD800 && code <= 0xDBFF) {
                unsigned low;
                if (index + 6 >= length || token[index + 1] != '\\' || token[index + 2] != 'u' || !read_hex4(token + index + 3, &low) || low < 0xDC00 || low > 0xDFFF) { free(out); return NULL; }
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                index += 6;
            } else if (code >= 0xDC00 && code <= 0xDFFF) { free(out); return NULL; }
            if (code < 0x80) out[destination++] = (char)code;
            else if (code < 0x800) { out[destination++] = (char)(0xC0 | (code >> 6)); out[destination++] = (char)(0x80 | (code & 0x3F)); }
            else if (code < 0x10000) { out[destination++] = (char)(0xE0 | (code >> 12)); out[destination++] = (char)(0x80 | ((code >> 6) & 0x3F)); out[destination++] = (char)(0x80 | (code & 0x3F)); }
            else { out[destination++] = (char)(0xF0 | (code >> 18)); out[destination++] = (char)(0x80 | ((code >> 12) & 0x3F)); out[destination++] = (char)(0x80 | ((code >> 6) & 0x3F)); out[destination++] = (char)(0x80 | (code & 0x3F)); }
        } else { free(out); return NULL; }
    }
    out[destination] = '\0';
    return out;
}

static Variable *find_variable(Variables *variables, const char *name) {
    for (size_t index = 0; index < variables->count; index++) if (!strcmp(variables->items[index].name, name)) return &variables->items[index];
    return NULL;
}

static int resolve(const char *token, Variables *variables, Value *value, char *message, size_t size) {
    memset(value, 0, sizeof(*value));
    if (token[0] == '$') {
        Variable *found = find_variable(variables, token + 1);
        if (!found) { snprintf(message, size, "Unknown variable %s.", token); return 0; }
        *value = *variable_value(found);
        if (value->text) { value->text = copy_text(value->text, strlen(value->text)); if (!value->text) return 0; }
        return 1;
    }
    if (token[0] == '"') {
        value->text = decode_string(token);
        if (!value->text) { snprintf(message, size, "Invalid quoted string."); return 0; }
        return 1;
    }
    double number;
    if (is_number_token(token, &number)) { value->is_number = 1; value->number = number; return 1; }
    value->text = copy_text(token, strlen(token));
    return value->text != NULL;
}

static int valid_name(const char *name) {
    if (!*name || isdigit((unsigned char)name[0])) return 0;
    for (const char *c = name; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_') return 0;
    return 1;
}

static char *format_template(const char *format, Variables *variables, char *message, size_t size) {
    Buffer result = {0};
    for (size_t index = 0; format[index];) {
        if (format[index] == '{') {
            if (format[index + 1] == '{') {
                if (!buffer_append(&result, "{", 1)) goto allocation_error;
                index += 2;
                continue;
            }
            const char *closing = strchr(format + index + 1, '}');
            if (!closing) { snprintf(message, size, "format template has an unmatched opening brace."); goto fail; }
            size_t name_length = (size_t)(closing - format - index - 1);
            char *name = copy_text(format + index + 1, name_length);
            if (!name) goto allocation_error;
            if (!valid_name(name)) {
                free(name);
                snprintf(message, size, "format placeholder must be a variable name.");
                goto fail;
            }
            Variable *variable = find_variable(variables, name);
            if (!variable) {
                snprintf(message, size, "Unknown variable $%s.", name);
                free(name);
                goto fail;
            }
            free(name);
            char *value = value_text(variable_value(variable));
            if (!value) goto allocation_error;
            int appended = buffer_append(&result, value, strlen(value));
            free(value);
            if (!appended) goto allocation_error;
            index = (size_t)(closing - format) + 1;
        } else if (format[index] == '}') {
            if (format[index + 1] == '}') {
                if (!buffer_append(&result, "}", 1)) goto allocation_error;
                index += 2;
            } else {
                snprintf(message, size, "format template has an unmatched closing brace.");
                goto fail;
            }
        } else {
            if (!buffer_append(&result, format + index, 1)) goto allocation_error;
            index++;
        }
    }
    if (!buffer_append(&result, "", 1)) goto allocation_error;
    return (char *)result.data;
allocation_error:
    snprintf(message, size, "Out of memory.");
fail:
    free(result.data);
    return NULL;
}

/* ---- Unicode helpers: UTF-16 length, simple upper/lower (ASCII + Latin-1/ß special-case) ---- */
static size_t utf16_length(const char *text) {
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        count += (*p >= 0xF0) ? 2 : 1;
    }
    return count;
}
static char *case_convert(const char *text, int upper) {
    size_t length = strlen(text);
    char *out = malloc(length * 2 + 1);
    if (!out) return NULL;
    size_t d = 0;
    for (size_t i = 0; i < length;) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x80) { out[d++] = (char)(upper ? toupper(c) : tolower(c)); i++; continue; }
        if (upper && c == 0xC3 && i + 1 < length && (unsigned char)text[i + 1] == 0x9F) { out[d++] = 'S'; out[d++] = 'S'; i += 2; continue; }
        if (c == 0xC3 && i + 1 < length) {
            unsigned char n = (unsigned char)text[i + 1];
            if (upper && n >= 0xA0 && n <= 0xBE && n != 0xB7) { out[d++] = (char)c; out[d++] = (char)(n - 0x20); i += 2; continue; }
            if (!upper && n >= 0x80 && n <= 0x9E && n != 0x97) { out[d++] = (char)c; out[d++] = (char)(n + 0x20); i += 2; continue; }
        }
        out[d++] = (char)c; i++;
    }
    out[d] = '\0';
    return out;
}

static int truthy(const Value *value) {
    if (value->closure || value->task) return 1;
    if (value->is_number) return value->number != 0;
    if (value->is_list || value->is_map) return value->text && strlen(value->text) > 2;
    return value->text && *value->text;
}

static int assign(Variables *variables, const char *name, Value *value) {
    Variable *target = find_variable(variables, name);
    if (!target) {
        Variable *grown = realloc(variables->items, (variables->count + 1) * sizeof(Variable));
        if (!grown) return 0;
        variables->items = grown;
        target = &variables->items[variables->count++];
        target->name = copy_text(name, strlen(name));
        memset(&target->value, 0, sizeof(Value));
        target->cell = NULL;
        if (!target->name) { variables->count--; return 0; }
    }
    Value *destination = variable_value(target);
    value_clear(destination);
    *destination = *value;
    memset(value, 0, sizeof(*value));
    return 1;
}

static int update_frame_variables(Variables *variables, double delta_time,
        const VkEmulatorCollision *collision, char *message, size_t size) {
    const char *names[] = {"delta_time", "collision", "collision_count",
            "collision_a", "collision_b", "collision_entered",
            "collision_exited"};
    const char *collision_a = collision->collision_a ?
            collision->collision_a : "";
    const char *collision_b = collision->collision_b ?
            collision->collision_b : "";
    Value values[] = {
        {1, delta_time, NULL, 0, 0},
        {1, (double)collision->collision, NULL, 0, 0},
        {1, (double)collision->collision_count, NULL, 0, 0},
        {0, 0, copy_text(collision_a, strlen(collision_a)), 0, 0},
        {0, 0, copy_text(collision_b, strlen(collision_b)), 0, 0},
        {1, (double)collision->collision_entered, NULL, 0, 0},
        {1, (double)collision->collision_exited, NULL, 0, 0}
    };
    int assigned = 1;
    for (size_t index = 0; index < sizeof(values) / sizeof(values[0]); index++) {
        if ((index == 3 || index == 4) && !values[index].text) assigned = 0;
        if (assigned && !assign(variables, names[index], &values[index]))
            assigned = 0;
        value_clear(&values[index]);
    }
    if (!assigned) snprintf(message, size, "Could not update frame variables.");
    return assigned;
}

static int recover_try_error(TryHandler *handlers, size_t *handler_count, size_t frame_depth,
        size_t scope_depth, Variables *variables, char *message, size_t message_size, size_t *index) {
    if (!*handler_count) return 0;
    TryHandler *handler = &handlers[*handler_count - 1];
    if (handler->frame_depth != frame_depth || handler->scope_depth != scope_depth) return 0;
    Value error_value = {0};
    const char *description = message[0] ? message : "Runtime error.";
    error_value.text = copy_text(description, strlen(description));
    if (!error_value.text || !assign(variables, handler->error_name, &error_value)) {
        value_clear(&error_value);
        snprintf(message, message_size, "Out of memory handling try error.");
        return 0;
    }
    *index = handler->target;
    free(handler->error_name);
    (*handler_count)--;
    message[0] = '\0';
    return 1;
}

static int invoke_native(Instruction *code, size_t count, Instruction *instruction,
        Variables *variables, char *message, size_t size) {
    const char *alias = instruction->operands[1];
    Instruction *import = NULL;
    for (size_t index = 0; index < count; index++) {
        if (code[index].opcode == OP_NATIVEIMPORT && code[index].count == 2 &&
                !strcmp(code[index].operands[0], alias)) {
            import = &code[index];
            break;
        }
    }
    if (!import) {
        snprintf(message, size, "Unknown native library alias %s.", alias);
        return 0;
    }
    char *library_path = decode_string(import->operands[1]);
    if (!library_path) {
        snprintf(message, size, "Invalid native library path for alias %s.", alias);
        return 0;
    }
    cJSON *arguments = cJSON_CreateArray();
    int good = arguments != NULL;
    for (size_t index = 3; index < instruction->count && good; index++) {
        Value value;
        if (!resolve(instruction->operands[index], variables, &value, message, size)) {
            good = 0;
            break;
        }
        cJSON *item = value_to_json(&value);
        value_clear(&value);
        if (!item || !cJSON_AddItemToArray(arguments, item)) {
            cJSON_Delete(item);
            good = 0;
        }
    }
    char *arguments_json = good ? cJSON_PrintUnformatted(arguments) : NULL;
    cJSON_Delete(arguments);
    if (!good || !arguments_json) {
        if (!message[0]) snprintf(message, size, "Could not encode native call arguments.");
        free(arguments_json);
        free(library_path);
        return 0;
    }
    const size_t result_capacity = 1024u * 1024u;
    char *result_json = calloc(result_capacity, 1);
    char native_error[4096] = {0};
    good = result_json && vk_native_call(library_path, instruction->operands[2],
            arguments_json, result_json, result_capacity, native_error, sizeof(native_error));
    if (!good) {
        snprintf(message, size, "%s", native_error[0] ? native_error : "Could not allocate native result buffer.");
        free(result_json);
        free(arguments_json);
        free(library_path);
        return 0;
    }
    cJSON *result_item = cJSON_ParseWithOpts(result_json, NULL, 1);
    Value result;
    good = result_item && validate_json_value(result_item, 0) && value_from_json(result_item, &result);
    cJSON_Delete(result_item);
    if (!good) {
        snprintf(message, size, "Native function %s returned invalid or unsupported JSON.", instruction->operands[2]);
    } else if (!assign(variables, instruction->operands[0], &result)) {
        value_clear(&result);
        snprintf(message, size, "Out of memory storing native function result.");
        good = 0;
    }
    free(result_json);
    free(arguments_json);
    free(library_path);
    return good;
}

static void variables_clear(Variables *variables) {
    for (size_t index = 0; index < variables->count; index++) {
        free(variables->items[index].name);
        value_clear(&variables->items[index].value);
    }
    free(variables->items);
    variables->items = NULL;
    variables->count = 0;
}

static int variables_copy(const Variables *source, Variables *target) {
    memset(target, 0, sizeof(*target));
    for (size_t index = 0; index < source->count; index++) {
        Value value = *variable_const_value(&source->items[index]);
        if (value.text) {
            value.text = copy_text(value.text, strlen(value.text));
            if (!value.text) { variables_clear(target); return 0; }
        }
        if (!assign(target, source->items[index].name, &value)) {
            value_clear(&value);
            variables_clear(target);
            return 0;
        }
        target->items[target->count - 1].cell = source->items[index].cell;
    }
    return 1;
}

static void restore_scope(Variables *variables, Variables *snapshot) {
    for (size_t index = 0; index < snapshot->count; index++) {
        Variable *saved = &snapshot->items[index];
        Variable *current = find_variable(variables, saved->name);
        CapturedCell *cell = saved->cell ? saved->cell : current ? current->cell : NULL;
        if (cell) {
            value_clear(&cell->value);
            cell->value = saved->value;
            memset(&saved->value, 0, sizeof(saved->value));
            saved->cell = cell;
        }
    }
    variables_clear(variables);
    *variables = *snapshot;
    memset(snapshot, 0, sizeof(*snapshot));
}

static void restore_scopes(Variables *variables, Variables *scope_stack, size_t *depth) {
    while (*depth) restore_scope(variables, &scope_stack[--*depth]);
}

static void closure_arena_clear(ClosureArena *arena) {
    while (arena->closures) {
        Closure *closure = arena->closures;
        arena->closures = closure->next;
        variables_clear(&closure->captures);
        free(closure);
    }
    while (arena->cells) {
        CapturedCell *cell = arena->cells;
        arena->cells = cell->next;
        value_clear(&cell->value);
        free(cell);
    }
}

static void finish_task(ParallelTask *task);

class ClosureCloner {
    ClosureArena *arena;
    TaskArena *task_arena;
    std::unordered_map<const Closure *, Closure *> closures;
    std::unordered_map<const CapturedCell *, CapturedCell *> cells;
    std::unordered_map<const ParallelTask *, ParallelTask *> tasks;
    std::vector<std::pair<const Closure *, Closure *>> pending_closures;
    std::vector<std::pair<const CapturedCell *, CapturedCell *>> pending_cells;

    Closure *copy_closure(const Closure *source) {
        if (!source) return NULL;
        auto found = closures.find(source);
        if (found != closures.end()) return found->second;
        Closure *copy = calloc(1, sizeof(*copy));
        if (!copy) throw std::bad_alloc();
        copy->start = source->start;
        copy->next = arena->closures;
        arena->closures = copy;
        arena->closure_count++;
        closures.emplace(source, copy);
        pending_closures.emplace_back(source, copy);
        return copy;
    }

    CapturedCell *copy_cell(const CapturedCell *source) {
        if (!source) return NULL;
        auto found = cells.find(source);
        if (found != cells.end()) return found->second;
        CapturedCell *copy = calloc(1, sizeof(*copy));
        if (!copy) throw std::bad_alloc();
        copy->next = arena->cells;
        arena->cells = copy;
        arena->cell_count++;
        cells.emplace(source, copy);
        pending_cells.emplace_back(source, copy);
        return copy;
    }

    ParallelTask *copy_task(ParallelTask *source) {
        if (!source) return NULL;
        auto found = tasks.find(source);
        if (found != tasks.end()) return found->second;
        finish_task(source);
        ParallelTask *copy = calloc(1, sizeof(*copy));
        if (!copy) throw std::bad_alloc();
        copy->waited = 1;
        copy->success = source->success;
        copy->output_consumed = 1;
        copy->result_imported = 1;
        memcpy(copy->error, source->error, sizeof(copy->error));
        copy->next = task_arena->tasks;
        task_arena->tasks = copy;
        task_arena->count++;
        tasks.emplace(source, copy);
        if (source->success && !copy_value(&source->result, &copy->result)) return NULL;
        return copy;
    }

public:
    ClosureCloner(ClosureArena *target, TaskArena *target_tasks) :
            arena(target), task_arena(target_tasks) {}

    bool copy_value(const Value *source, Value *target) {
        *target = *source;
        target->text = NULL;
        target->closure = NULL;
        target->task = NULL;
        if (source->text) {
            target->text = copy_text(source->text, strlen(source->text));
            if (!target->text) throw std::bad_alloc();
        }
        target->closure = copy_closure(source->closure);
        target->task = copy_task(source->task);
        if (source->task && !target->task) return false;
        return true;
    }

    bool finish() {
        size_t closure_index = 0, cell_index = 0;
        while (closure_index < pending_closures.size() || cell_index < pending_cells.size()) {
            while (closure_index < pending_closures.size()) {
                const auto pair = pending_closures[closure_index++];
                for (size_t i = 0; i < pair.first->captures.count; i++) {
                    const Variable *source = &pair.first->captures.items[i];
                    Value value = {0};
                    try {
                        if (!copy_value(&source->value, &value)) return false;
                    } catch (const std::bad_alloc &) {
                        value_clear(&value);
                        throw;
                    }
                    if (!assign(&pair.second->captures, source->name, &value)) {
                        value_clear(&value);
                        throw std::bad_alloc();
                    }
                    pair.second->captures.items[pair.second->captures.count - 1].cell = copy_cell(source->cell);
                }
            }
            while (cell_index < pending_cells.size()) {
                const auto pair = pending_cells[cell_index++];
                if (!copy_value(&pair.first->value, &pair.second->value)) return false;
            }
        }
        return true;
    }
};

static void merge_closure_arenas(ClosureArena *target, ClosureArena *source,
        TaskArena *target_tasks, TaskArena *source_tasks) {
    while (source->closures) {
        Closure *closure = source->closures;
        source->closures = closure->next;
        closure->next = target->closures;
        target->closures = closure;
    }
    while (source->cells) {
        CapturedCell *cell = source->cells;
        source->cells = cell->next;
        cell->next = target->cells;
        target->cells = cell;
    }
    target->closure_count += source->closure_count;
    target->cell_count += source->cell_count;
    source->closure_count = source->cell_count = 0;
    while (source_tasks->tasks) {
        ParallelTask *task = source_tasks->tasks;
        source_tasks->tasks = task->next;
        task->next = target_tasks->tasks;
        target_tasks->tasks = task;
    }
    target_tasks->count += source_tasks->count;
    target_tasks->pending += source_tasks->pending;
    source_tasks->count = source_tasks->pending = 0;
}

static void mark_closure(Closure *closure, Closure **gray) {
    if (closure && !closure->marked) {
        closure->marked = 1;
        closure->gray = *gray;
        *gray = closure;
    }
}

static void mark_cell(CapturedCell *cell, CapturedCell **gray) {
    if (cell && !cell->marked) {
        cell->marked = 1;
        cell->gray = *gray;
        *gray = cell;
    }
}

static void mark_task(ParallelTask *task, ParallelTask **gray) {
    if (task && !task->marked) {
        task->marked = 1;
        task->gray = *gray;
        *gray = task;
    }
}

static void mark_variables(const Variables *variables, Closure **closures, CapturedCell **cells, ParallelTask **tasks) {
    for (size_t i = 0; i < variables->count; i++) {
        mark_closure(variables->items[i].value.closure, closures);
        mark_task(variables->items[i].value.task, tasks);
        mark_cell(variables->items[i].cell, cells);
    }
}

static void free_task(ParallelTask *task);

static void collect_closures(ClosureArena *arena, TaskArena *tasks, const Variables *variables,
        const Variables *scopes, size_t depth, const FunctionFrame *frames, size_t frame_count) {
    Closure *closures = NULL;
    CapturedCell *cells = NULL;
    ParallelTask *gray_tasks = NULL;
    mark_variables(variables, &closures, &cells, &gray_tasks);
    for (size_t i = 0; i < depth; i++) mark_variables(&scopes[i], &closures, &cells, &gray_tasks);
    for (size_t i = 0; i < frame_count; i++) {
        mark_variables(&frames[i].caller_variables, &closures, &cells, &gray_tasks);
        for (size_t j = 0; j < frames[i].caller_scope_depth; j++)
            mark_variables(&frames[i].caller_scope_stack[j], &closures, &cells, &gray_tasks);
    }
    while (closures || cells || gray_tasks) {
        while (closures) {
            Closure *closure = closures;
            closures = closure->gray;
            mark_variables(&closure->captures, &closures, &cells, &gray_tasks);
        }
        while (cells) {
            CapturedCell *cell = cells;
            cells = cell->gray;
            mark_closure(cell->value.closure, &closures);
            mark_task(cell->value.task, &gray_tasks);
        }
        while (gray_tasks) {
            ParallelTask *task = gray_tasks;
            gray_tasks = task->gray;
            if (task->waited && task->result_imported) {
                mark_closure(task->result.closure, &closures);
                mark_task(task->result.task, &gray_tasks);
            }
        }
    }
    Closure **closure = &arena->closures;
    while (*closure) {
        if ((*closure)->marked) {
            (*closure)->marked = 0;
            closure = &(*closure)->next;
        } else {
            Closure *dead = *closure;
            *closure = dead->next;
            variables_clear(&dead->captures);
            free(dead);
            arena->closure_count--;
        }
    }
    CapturedCell **cell = &arena->cells;
    while (*cell) {
        if ((*cell)->marked) {
            (*cell)->marked = 0;
            cell = &(*cell)->next;
        } else {
            CapturedCell *dead = *cell;
            *cell = dead->next;
            value_clear(&dead->value);
            free(dead);
            arena->cell_count--;
        }
    }
    ParallelTask **task = &tasks->tasks;
    while (*task) {
        if ((*task)->marked || !(*task)->waited) {
            (*task)->marked = 0;
            task = &(*task)->next;
        } else {
            ParallelTask *dead = *task;
            *task = dead->next;
            free_task(dead);
            tasks->count--;
        }
    }
    size_t live = arena->closure_count + arena->cell_count + tasks->count;
    arena->next_collection = live > (SIZE_MAX - 256) / 2 ? SIZE_MAX : live * 2 + 256;
}

static int make_closure(ClosureArena *arena, Variables *variables, const Instruction *ins,
        size_t start, char *message, size_t size) {
    for (size_t i = 2; i < ins->count; i++) {
        if (!valid_name(ins->operands[i]) || !find_variable(variables, ins->operands[i])) {
            snprintf(message, size, "Unknown or invalid capture %s.", ins->operands[i]);
            return 0;
        }
        for (size_t j = 2; j < i; j++) if (!strcmp(ins->operands[i], ins->operands[j])) {
            snprintf(message, size, "Duplicate capture %s.", ins->operands[i]);
            return 0;
        }
    }
    Closure *closure = calloc(1, sizeof(*closure));
    if (!closure) { snprintf(message, size, "Out of memory."); return 0; }
    closure->start = start;
    closure->next = arena->closures;
    arena->closures = closure;
    arena->closure_count++;
    for (size_t i = 2; i < ins->count; i++) {
        Variable *source = find_variable(variables, ins->operands[i]);
        if (!source->cell) {
            CapturedCell *cell = calloc(1, sizeof(*cell));
            if (!cell) { snprintf(message, size, "Out of memory."); return 0; }
            cell->value = source->value;
            memset(&source->value, 0, sizeof(source->value));
            cell->next = arena->cells;
            arena->cells = cell;
            arena->cell_count++;
            source->cell = cell;
        }
        Value empty = {0};
        if (!assign(&closure->captures, ins->operands[i], &empty)) {
            snprintf(message, size, "Out of memory.");
            return 0;
        }
        closure->captures.items[closure->captures.count - 1].cell = source->cell;
    }
    Value value = {0};
    value.closure = closure;
    if (!assign(variables, ins->operands[0], &value)) {
        snprintf(message, size, "Out of memory.");
        return 0;
    }
    return 1;
}

static int make_nested_closure(ClosureArena *arena, Variables *variables, const char *name,
        size_t start, char *message, size_t size) {
    Closure *closure = calloc(1, sizeof(*closure));
    if (!closure) { snprintf(message, size, "Out of memory."); return 0; }
    closure->start = start;
    closure->next = arena->closures;
    arena->closures = closure;
    arena->closure_count++;
    for (size_t i = 0; i < variables->count; i++) {
        Variable *source = &variables->items[i];
        if (!source->cell) {
            CapturedCell *cell = calloc(1, sizeof(*cell));
            if (!cell) { snprintf(message, size, "Out of memory."); return 0; }
            cell->value = source->value;
            memset(&source->value, 0, sizeof(source->value));
            cell->next = arena->cells;
            arena->cells = cell;
            arena->cell_count++;
            source->cell = cell;
        }
        Value empty = {0};
        if (!assign(&closure->captures, source->name, &empty)) {
            snprintf(message, size, "Out of memory.");
            return 0;
        }
        closure->captures.items[closure->captures.count - 1].cell = source->cell;
    }
    Value value = {0};
    value.closure = closure;
    if (!assign(variables, name, &value)) {
        snprintf(message, size, "Out of memory.");
        return 0;
    }
    return 1;
}

static void clear_scope_stack(Variables *scope_stack, size_t depth) {
    for (size_t index = 0; index < depth; index++) variables_clear(&scope_stack[index]);
    free(scope_stack);
}

static int unwind_try_error(TryHandler *handlers, size_t *handler_count, FunctionFrame *frames,
        size_t *frame_count, Variables **scope_stack, size_t *scope_depth, size_t *scope_capacity,
        Variables *variables, char *message, size_t size, size_t *index) {
    if (!*handler_count) return 0;
    TryHandler *handler = &handlers[*handler_count - 1];
    while (*frame_count > handler->frame_depth) {
        restore_scopes(variables, *scope_stack, scope_depth);
        clear_scope_stack(*scope_stack, *scope_depth);
        variables_clear(variables);
        FunctionFrame frame = frames[--*frame_count];
        *variables = frame.caller_variables;
        *scope_stack = frame.caller_scope_stack;
        *scope_depth = frame.caller_scope_depth;
        *scope_capacity = frame.caller_scope_capacity;
        free(frame.result_name);
    }
    if (*frame_count == handler->frame_depth) {
        while (*scope_depth > handler->scope_depth) {
            restore_scope(variables, &(*scope_stack)[--*scope_depth]);
        }
    }
    return recover_try_error(handlers, handler_count, *frame_count, *scope_depth, variables, message, size, index);
}

static int save_game_state(const Variables *variables, const char *path, char *message, size_t size) {
    if (!path || !*path) { snprintf(message, size, "save needs a nonempty file path."); return 0; }
    cJSON *root = cJSON_CreateObject();
    cJSON *saved = cJSON_CreateObject();
    if (!root || !saved || !cJSON_AddStringToObject(root, "format", "VKGS") ||
        !cJSON_AddNumberToObject(root, "version", 1) || !cJSON_AddItemToObject(root, "variables", saved)) {
        cJSON_Delete(root);
        cJSON_Delete(saved);
        snprintf(message, size, "Could not encode game state.");
        return 0;
    }
    for (size_t index = 0; index < variables->count; index++) {
        const Variable *variable = &variables->items[index];
        cJSON *value = value_to_json(variable_const_value(variable));
        if (!value || !cJSON_AddItemToObject(saved, variable->name, value)) {
            cJSON_Delete(value);
            cJSON_Delete(root);
            snprintf(message, size, "Could not encode game state.");
            return 0;
        }
    }
    char *json = canonical_json_text(root);
    cJSON_Delete(root);
    if (!json) { snprintf(message, size, "Could not encode game state."); return 0; }
    size_t json_length = strlen(json);
    size_t path_length = strlen(path);
    char *temporary_path = malloc(path_length + 30);
    unsigned char random_suffix[8];
    char suffix[sizeof(random_suffix) * 2 + 1];
    randombytes_buf(random_suffix, sizeof(random_suffix));
    sodium_bin2hex(suffix, sizeof(suffix), random_suffix, sizeof(random_suffix));
    if (!temporary_path) { cJSON_free(json); snprintf(message, size, "Could not allocate game save path."); return 0; }
    snprintf(temporary_path, path_length + 30, "%s.tmp-%s", path, suffix);
    FILE *file = fopen(temporary_path, "wbx");
    if (!file) {
        snprintf(message, size, "Could not create temporary game save: %s.", strerror(errno));
        free(temporary_path); cJSON_free(json); return 0;
    }
    int written = fwrite(json, 1, json_length, file) == json_length && fflush(file) == 0;
    if (fclose(file) != 0) written = 0;
    int replaced = 0;
    if (written) {
#ifdef _WIN32
        replaced = MoveFileExA(temporary_path, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        replaced = rename(temporary_path, path) == 0;
#endif
    }
    if (!written || !replaced) {
        if (written) snprintf(message, size, "Could not replace game save: %s.", strerror(errno));
        else snprintf(message, size, "Could not write game save.");
        remove(temporary_path);
    }
    free(temporary_path);
    cJSON_free(json);
    return written && replaced;
}

static int load_game_state(Variables *variables, const char *path, char *message, size_t size) {
    if (!path || !*path) { snprintf(message, size, "load needs a nonempty file path."); return 0; }
    FILE *file = fopen(path, "rb");
    if (!file) { snprintf(message, size, "Could not read game save: %s.", strerror(errno)); return 0; }
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); snprintf(message, size, "Could not read game save."); return 0; }
    long file_length = ftell(file);
    if (file_length < 0) {
        fclose(file);
        snprintf(message, size, "Could not read game save.");
        return 0;
    }
    if (fseek(file, 0, SEEK_SET) != 0) { fclose(file); snprintf(message, size, "Could not read game save."); return 0; }
    char *contents = malloc((size_t)file_length + 1);
    if (!contents) { fclose(file); snprintf(message, size, "Could not allocate game save data."); return 0; }
    size_t bytes_read = fread(contents, 1, (size_t)file_length, file);
    int read_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!read_ok) { free(contents); snprintf(message, size, "Could not read game save."); return 0; }
    contents[file_length] = '\0';
    if (strstr(contents, "\\u0000")) {
        free(contents);
        snprintf(message, size, "Game saves cannot contain NUL characters.");
        return 0;
    }
    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(contents, (size_t)file_length + 1, &parse_end, 1);
    int trailing_content = 0;
    while (parse_end && *parse_end && isspace((unsigned char)*parse_end)) parse_end++;
    if (parse_end && *parse_end) trailing_content = 1;
    free(contents);
    const cJSON *format = root ? cJSON_GetObjectItemCaseSensitive(root, "format") : NULL;
    const cJSON *version = root ? cJSON_GetObjectItemCaseSensitive(root, "version") : NULL;
    const cJSON *saved = root ? cJSON_GetObjectItemCaseSensitive(root, "variables") : NULL;
    if (!root || trailing_content || !cJSON_IsObject(root) || !cJSON_IsString(format) || strcmp(format->valuestring, "VKGS") ||
        !cJSON_IsNumber(version) || version->valuedouble != 1 || !cJSON_IsObject(saved)) {
        cJSON_Delete(root);
        snprintf(message, size, "Invalid Vektkove game save.");
        return 0;
    }
    Variables restored = {0};
    int valid = 1;
    for (const cJSON *item = saved->child; item && valid; item = item->next) {
        Value value = {0};
        if (!valid_name(item->string) || find_variable(&restored, item->string)) valid = 0;
        else if (!validate_json_value(item, 0) || !value_from_json(item, &value)) valid = 0;
        if (valid && !value.is_number && !value.text) valid = 0;
        if (valid && !assign(&restored, item->string, &value)) valid = 0;
        value_clear(&value);
    }
    cJSON_Delete(root);
    if (!valid) {
        variables_clear(&restored);
        snprintf(message, size, "Invalid variable in Vektkove game save.");
        return 0;
    }
    variables_clear(variables);
    *variables = restored;
    return 1;
}

static int apply_tracker(int opcode, Variables *variables, const char *name, Value *value, char *message, size_t size) {
    if (!valid_name(name)) { snprintf(message, size, "Invalid game tracker name."); return 0; }
    Variable *current = find_variable(variables, name);
    if (opcode == OP_TRACK) return assign(variables, name, value);
    if (opcode == OP_TRACKRESET) {
        Value reset = {1, 0, NULL, 0, 0};
        return assign(variables, name, &reset);
    }
    if (opcode == OP_TRACKCOUNT || opcode == OP_TRACKADD) {
        double amount = opcode == OP_TRACKCOUNT ? 1 : value->is_number ? value->number : NAN;
        if ((current && !variable_value(current)->is_number) || !isfinite(amount)) {
            snprintf(message, size, "Numeric game trackers require numeric values.");
            return 0;
        }
        double result = (current ? variable_value(current)->number : 0) + amount;
        if (!isfinite(result)) { snprintf(message, size, "Game tracker value must remain finite."); return 0; }
        Value updated = {1, result, NULL, 0, 0};
        return assign(variables, name, &updated);
    }
    if (!value->is_number || (current && !variable_value(current)->is_number)) {
        snprintf(message, size, "Numeric game trackers require numeric values.");
        return 0;
    }
    double result = !current ? value->number : opcode == OP_TRACKMIN
        ? fmin(variable_value(current)->number, value->number) : fmax(variable_value(current)->number, value->number);
    if (!isfinite(result)) { snprintf(message, size, "Game tracker value must remain finite."); return 0; }
    Value updated = {1, result, NULL, 0, 0};
    return assign(variables, name, &updated);
}

static int collection_index(const Value *value, int limit, int allow_end, int *index, char *message, size_t size) {
    if (!value->is_number || value->number < 0 || !isfinite(value->number) || floor(value->number) != value->number) {
        snprintf(message, size, "List index must be a nonnegative integer.");
        return 0;
    }
    if (value->number > limit || (!allow_end && value->number == limit)) {
        snprintf(message, size, "List index is out of bounds.");
        return 0;
    }
    *index = (int)value->number;
    return 1;
}

static int assign_collection(Variables *variables, const char *name, cJSON *collection, int is_map) {
    Value stored = {0};
    if (!value_from_collection(collection, is_map, &stored)) return 0;
    int ok = assign(variables, name, &stored);
    value_clear(&stored);
    return ok;
}

static int run_collection_instruction(int opcode, const Instruction *ins, Variables *variables, char *message, size_t size) {
    if (opcode == OP_LIST || opcode == OP_MAP) {
        if (!valid_name(ins->operands[0])) { snprintf(message, size, "Invalid variable name."); return 0; }
        Value created = {0};
        created.text = copy_text(opcode == OP_LIST ? "[]" : "{}", 2);
        created.is_list = opcode == OP_LIST;
        created.is_map = opcode == OP_MAP;
        int ok = created.text && assign(variables, ins->operands[0], &created);
        value_clear(&created);
        return ok;
    }

    Value collection_value = {0}, index_value = {0}, key_value = {0}, item_value = {0}, stored = {0}, count_value = {0};
    cJSON *collection = NULL;
    int good = 0, map_operation = opcode == OP_MAPSET || opcode == OP_MAPGET || opcode == OP_MAPREMOVE || opcode == OP_MAPHAS;
    const char *name = ins->operands[0];
    int mutating = opcode == OP_LISTAPPEND || opcode == OP_LISTSET || opcode == OP_LISTREMOVE || opcode == OP_MAPSET || opcode == OP_MAPREMOVE;
    if (!valid_name(name)) { snprintf(message, size, "Invalid variable name."); goto cleanup; }
    if (mutating) {
        Variable *target = find_variable(variables, name);
        if (!target || (map_operation ? !variable_value(target)->is_map : !variable_value(target)->is_list)) {
            const char *command = opcode == OP_LISTAPPEND ? "list_append" : opcode == OP_LISTSET ? "list_set" :
                opcode == OP_LISTREMOVE ? "list_remove" : opcode == OP_MAPSET ? "map_set" : "map_remove";
            snprintf(message, size, "%s requires a %s.", command, map_operation ? "map" : "list");
            goto cleanup;
        }
        collection = parse_collection(variable_value(target), map_operation);
    } else {
        if (!resolve(ins->operands[1], variables, &collection_value, message, size)) goto cleanup;
        if (map_operation ? !collection_value.is_map : !collection_value.is_list) {
            snprintf(message, size, "%s requires a %s.", opcode == OP_LISTGET ? "list_get" : opcode == OP_LISTSLICE ? "list_slice" :
                     opcode == OP_MAPGET ? "map_get" : "map_has", map_operation ? "map" : "list");
            goto cleanup;
        }
        collection = parse_collection(&collection_value, map_operation);
    }
    if (!collection) {
        snprintf(message, size, "Could not read %s value.", map_operation ? "map" : "list");
        goto cleanup;
    }

    if (opcode == OP_LISTAPPEND) {
        if (!resolve(ins->operands[1], variables, &item_value, message, size)) goto cleanup;
        cJSON *json = value_to_json(&item_value);
        if (!json || !cJSON_AddItemToArray(collection, json)) { cJSON_Delete(json); goto cleanup; }
        if (!assign_collection(variables, name, collection, 0)) goto cleanup;
        good = 1;
    } else if (opcode == OP_LISTGET) {
        if (!resolve(ins->operands[2], variables, &index_value, message, size)) goto cleanup;
        int index = 0;
        if (!collection_index(&index_value, cJSON_GetArraySize(collection), 0, &index, message, size)) goto cleanup;
        const cJSON *item = cJSON_GetArrayItem(collection, index);
        if (!item || !valid_name(name) || !value_from_json(item, &stored) || !assign(variables, name, &stored)) goto cleanup;
        good = 1;
    } else if (opcode == OP_LISTSET) {
        if (!resolve(ins->operands[1], variables, &index_value, message, size) ||
            !resolve(ins->operands[2], variables, &item_value, message, size)) goto cleanup;
        int index = 0;
        if (!collection_index(&index_value, cJSON_GetArraySize(collection), 0, &index, message, size)) goto cleanup;
        cJSON *json = value_to_json(&item_value);
        if (!json || !cJSON_ReplaceItemInArray(collection, index, json)) { cJSON_Delete(json); goto cleanup; }
        if (!assign_collection(variables, name, collection, 0)) goto cleanup;
        good = 1;
    } else if (opcode == OP_LISTREMOVE) {
        if (!resolve(ins->operands[1], variables, &index_value, message, size)) goto cleanup;
        int index = 0;
        if (!collection_index(&index_value, cJSON_GetArraySize(collection), 0, &index, message, size)) goto cleanup;
        cJSON_DeleteItemFromArray(collection, index);
        if (!assign_collection(variables, name, collection, 0)) goto cleanup;
        good = 1;
    } else if (opcode == OP_LISTSLICE) {
        if (!valid_name(name) || !resolve(ins->operands[2], variables, &index_value, message, size) ||
            !resolve(ins->operands[3], variables, &count_value, message, size)) goto cleanup;
        int start = 0, count = 0, length = cJSON_GetArraySize(collection);
        if (!collection_index(&index_value, length, 1, &start, message, size) ||
            !collection_index(&count_value, length - start, 1, &count, message, size)) goto cleanup;
        cJSON *slice = cJSON_CreateArray();
        if (!slice) goto cleanup;
        for (int position = start; position < start + count; position++) {
            cJSON *copy = cJSON_Duplicate(cJSON_GetArrayItem(collection, position), 1);
            if (!copy || !cJSON_AddItemToArray(slice, copy)) { cJSON_Delete(copy); cJSON_Delete(slice); goto cleanup; }
        }
        if (!assign_collection(variables, name, slice, 0)) { cJSON_Delete(slice); goto cleanup; }
        cJSON_Delete(slice);
        good = 1;
    } else if (opcode == OP_MAPSET) {
        if (!resolve(ins->operands[1], variables, &key_value, message, size) || !value_is_text(&key_value) ||
            !key_value.text || !valid_utf8((const unsigned char *)key_value.text, strlen(key_value.text)) ||
            !resolve(ins->operands[2], variables, &item_value, message, size)) {
            if (!message[0]) snprintf(message, size, "Map keys must be text without NUL characters.");
            goto cleanup;
        }
        cJSON *json = value_to_json(&item_value);
        cJSON *existing = cJSON_GetObjectItemCaseSensitive(collection, key_value.text);
        int updated = json && (existing
            ? cJSON_ReplaceItemInObjectCaseSensitive(collection, key_value.text, json)
            : cJSON_AddItemToObject(collection, key_value.text, json));
        if (!updated) { cJSON_Delete(json); goto cleanup; }
        if (!assign_collection(variables, name, collection, 1)) goto cleanup;
        good = 1;
    } else if (opcode == OP_MAPGET || opcode == OP_MAPHAS) {
        if (!valid_name(name) || !resolve(ins->operands[2], variables, &key_value, message, size)) goto cleanup;
        if (!value_is_text(&key_value) || !key_value.text || !valid_utf8((const unsigned char *)key_value.text, strlen(key_value.text))) {
            snprintf(message, size, "Map keys must be text without NUL characters.");
            goto cleanup;
        }
        const cJSON *found = cJSON_GetObjectItemCaseSensitive(collection, key_value.text);
        if (opcode == OP_MAPHAS) {
            stored.is_number = 1; stored.number = found != NULL;
            if (!assign(variables, name, &stored)) goto cleanup;
            good = 1;
        } else if (!found) {
            snprintf(message, size, "Map key does not exist.");
        } else if (!value_from_json(found, &stored) || !assign(variables, name, &stored)) goto cleanup;
        else good = 1;
    } else if (opcode == OP_MAPREMOVE) {
        if (!resolve(ins->operands[1], variables, &key_value, message, size)) goto cleanup;
        if (!value_is_text(&key_value) || !key_value.text || !valid_utf8((const unsigned char *)key_value.text, strlen(key_value.text))) {
            snprintf(message, size, "Map keys must be text without NUL characters.");
            goto cleanup;
        }
        if (!cJSON_GetObjectItemCaseSensitive(collection, key_value.text)) { snprintf(message, size, "Map key does not exist."); goto cleanup; }
        cJSON_DeleteItemFromObjectCaseSensitive(collection, key_value.text);
        if (!assign_collection(variables, name, collection, 1)) goto cleanup;
        good = 1;
    }
cleanup:
    cJSON_Delete(collection);
    value_clear(&collection_value); value_clear(&index_value); value_clear(&key_value);
    value_clear(&item_value); value_clear(&stored); value_clear(&count_value);
    return good;
}

#define VK_GAME_MAX_MESSAGE 16384u
#ifdef _WIN32
static int vk_game_startup(int *active) {
    if (*active) return 1;
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 0;
    *active = 1;
    return 1;
}
#else
static int vk_game_startup(int *active) { (void)active; return 1; }
#endif

static void vk_game_socket_close(VkSocket socket) {
    if (socket == VK_INVALID_SOCKET) return;
#ifdef _WIN32
    shutdown(socket, SD_BOTH);
    closesocket(socket);
#else
    shutdown(socket, SHUT_RDWR);
    close(socket);
#endif
}

static int vk_game_send_all(VkSocket socket, const void *buffer, size_t length) {
    const unsigned char *bytes = (const unsigned char *)buffer;
    while (length) {
#ifdef _WIN32
        int sent = send(socket, (const char *)bytes, (int)length, 0);
#else
        ssize_t sent = send(socket, bytes, length, 0);
#endif
        if (sent <= 0) return 0;
        bytes += sent;
        length -= (size_t)sent;
    }
    return 1;
}

static int vk_game_recv_all(VkSocket socket, void *buffer, size_t length) {
    unsigned char *bytes = (unsigned char *)buffer;
    while (length) {
#ifdef _WIN32
        int received = recv(socket, (char *)bytes, (int)length, 0);
#else
        ssize_t received = recv(socket, bytes, length, 0);
#endif
        if (received <= 0) return 0;
        bytes += received;
        length -= (size_t)received;
    }
    return 1;
}

static void vk_game_configure_socket(VkSocket socket) {
#ifdef _WIN32
    DWORD timeout = 60000;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
#else
#ifdef SO_NOSIGPIPE
    int no_signal = 1;
    setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &no_signal, sizeof(no_signal));
#endif
    struct timeval timeout = {60, 0};
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
}

static VkSocket vk_game_open_tcp(const char *host, unsigned short port, int listen_for_peer, int *active) {
    if (!vk_game_startup(active)) return VK_INVALID_SOCKET;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = listen_for_peer ? AI_PASSIVE : 0;
    char port_text[8]; snprintf(port_text, sizeof(port_text), "%u", (unsigned)port);
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(host, port_text, &hints, &addresses) != 0) return VK_INVALID_SOCKET;
    VkSocket connected = VK_INVALID_SOCKET;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        VkSocket candidate = (VkSocket)socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (candidate == VK_INVALID_SOCKET) continue;
        vk_game_configure_socket(candidate);
        if (listen_for_peer) {
            int reuse = 1;
            setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
            if (bind(candidate, address->ai_addr, (int)address->ai_addrlen) == 0 && listen(candidate, 1) == 0) {
                VkSocket peer = (VkSocket)accept(candidate, NULL, NULL);
                vk_game_socket_close(candidate);
                if (peer != VK_INVALID_SOCKET) { vk_game_configure_socket(peer); connected = peer; }
                break;
            }
        } else if (connect(candidate, address->ai_addr, (int)address->ai_addrlen) == 0) {
            connected = candidate;
            break;
        }
        vk_game_socket_close(candidate);
    }
    freeaddrinfo(addresses);
    return connected;
}

static VkSocket vk_game_open_listener(const char *host, unsigned short port, int *active) {
    if (!vk_game_startup(active)) return VK_INVALID_SOCKET;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_text[8]; snprintf(port_text, sizeof(port_text), "%u", (unsigned)port);
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(host, port_text, &hints, &addresses) != 0) return VK_INVALID_SOCKET;
    VkSocket listener = VK_INVALID_SOCKET;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        VkSocket candidate = (VkSocket)socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (candidate == VK_INVALID_SOCKET) continue;
        vk_game_configure_socket(candidate);
        int reuse = 1;
        setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
        if (bind(candidate, address->ai_addr, (int)address->ai_addrlen) == 0 && listen(candidate, 16) == 0) { listener = candidate; break; }
        vk_game_socket_close(candidate);
    }
    freeaddrinfo(addresses);
    return listener;
}

static VkSocket vk_game_accept(VkSocket listener) {
    VkSocket client = (VkSocket)accept(listener, NULL, NULL);
    if (client != VK_INVALID_SOCKET) vk_game_configure_socket(client);
    return client;
}

static int vk_game_send_message(VkSocket socket, const char *text, size_t length) {
    if (length > VK_GAME_MAX_MESSAGE) return 0;
    uint32_t size = (uint32_t)length;
    unsigned char header[4] = {(unsigned char)(size >> 24), (unsigned char)(size >> 16), (unsigned char)(size >> 8), (unsigned char)size};
    return vk_game_send_all(socket, header, sizeof(header)) && vk_game_send_all(socket, text, length);
}

static char *vk_game_receive_message(VkSocket socket) {
    unsigned char header[4];
    if (!vk_game_recv_all(socket, header, sizeof(header))) return NULL;
    size_t length = ((size_t)header[0] << 24) | ((size_t)header[1] << 16) | ((size_t)header[2] << 8) | header[3];
    if (length > VK_GAME_MAX_MESSAGE) return NULL;
    char *text = malloc(length + 1);
    if (!text) return NULL;
    if (length && !vk_game_recv_all(socket, text, length)) { free(text); return NULL; }
    text[length] = '\0';
    if (memchr(text, '\0', length) || !valid_utf8((const unsigned char *)text, length)) { free(text); return NULL; }
    return text;
}

static int grow_ui_ids(char ***ids, int **types, int **callbacks, size_t *capacity, size_t count) {
    if (count < *capacity) return 1;
    if (*capacity > SIZE_MAX / 2 / sizeof(**ids)) return 0;
    size_t next = *capacity ? *capacity * 2 : 32;
    char **grown_ids = realloc(*ids, next * sizeof(**ids));
    if (!grown_ids) return 0;
    *ids = grown_ids;
    int *grown_types = realloc(*types, next * sizeof(**types));
    if (!grown_types) return 0;
    *types = grown_types;
    int *grown_callbacks = realloc(*callbacks, next * sizeof(**callbacks));
    if (!grown_callbacks) return 0;
    *callbacks = grown_callbacks;
    *capacity = next;
    return 1;
}

static int execute_runtime(const unsigned char *data, size_t length, Buffer *output,
        char *message, size_t size, size_t *ui_total, int emulate_ui, ParallelTask *worker);

static int worker_ui_instruction(int op) {
    return (op >= OP_WINDOW && op <= OP_UIINPUT) ||
        (op >= OP_UICOLOR && op <= OP_UIAUTOTURN) || op == OP_UIID ||
        op == OP_UIBIND || op == OP_UIONCLICK ||
        (op >= OP_UISCENE3D && op <= OP_UISPIN3D) ||
        (op >= OP_UISCENE2D && op <= OP_UIKEYMOVE2D) ||
        (op >= OP_UIPHYSICS2D && op <= OP_UIMESH3D) ||
        (op >= OP_UIKEYMOVE3D && op <= OP_UIANIMATE3D);
}

static int worker_instruction_allowed(int op, int emulate_ui) {
    return (op >= OP_TEXT && op <= OP_UNLESS) ||
        (op >= OP_MIN && op <= OP_REPLACE) || op == OP_FORMAT || op == OP_SCOPE || op == OP_ENDSCOPE ||
        op == OP_FUNCTION || op == OP_ENDFUNCTION || op == OP_CALL || op == OP_RETURN ||
        op == OP_TRY || op == OP_ENDTRY || op == OP_THROW || op == OP_LEAVE ||
        op == OP_TIMENOW || op == OP_DATENOW || op == OP_FILEREAD || op == OP_FILEWRITE ||
        op == OP_FILEAPPEND || op == OP_CLOSURE || op == OP_TASKSTART || op == OP_TASKWAIT ||
        (op >= OP_TERMINALRUN && op <= OP_CITE) ||
        (op >= OP_ENCODE && op <= OP_AIASK) ||
        (op >= OP_TRACK && op <= OP_LOAD) || (op >= OP_LIST && op <= OP_FORMAT) ||
        op == OP_NATIVEIMPORT || op == OP_NATIVECALL ||
        op == OP_UINOTE || op == OP_UISOUND ||
        (op >= OP_NETLISTEN && op <= OP_NETBROADCAST) || op == OP_NETPEERCOUNT ||
        (emulate_ui && worker_ui_instruction(op));
}

static void finish_task(ParallelTask *task) {
    if (task->waited) return;
    try {
        task->future->get();
    } catch (const std::exception &exception) {
        task->success = 0;
        snprintf(task->error, sizeof(task->error), "Task failed: %s", exception.what());
    }
    task->waited = 1;
}

static void clear_task_arena(TaskArena *arena);

static void free_task(ParallelTask *task) {
    delete task->future;
    for (size_t i = 0; i < task->argument_count; i++) value_clear(&task->arguments[i]);
    free(task->arguments);
    value_clear(&task->result);
    closure_arena_clear(&task->input_arena);
    closure_arena_clear(&task->result_arena);
    clear_task_arena(&task->input_tasks);
    clear_task_arena(&task->result_tasks);
    free(task->output.data);
    free(task);
}

static void clear_task_arena(TaskArena *arena) {
    while (arena->tasks) {
        ParallelTask *task = arena->tasks;
        arena->tasks = task->next;
        free_task(task);
    }
    arena->pending = arena->count = 0;
}

static int start_task(TaskArena *arena, Variables *variables, const Instruction *ins, size_t start,
        Closure *callable, const unsigned char *data, size_t length, int script_role,
        int emulate_ui, char *message, size_t size) {
    ParallelTask *task = calloc(1, sizeof(*task));
    if (!task) { snprintf(message, size, "Out of memory."); return 0; }
    task->start = start;
    task->script_role = script_role;
    task->emulate_ui = emulate_ui;
    task->argument_count = ins->count - 2;
    task->arguments = calloc(task->argument_count ? task->argument_count : 1, sizeof(*task->arguments));
    if (!task->arguments) { free(task); snprintf(message, size, "Out of memory."); return 0; }
    Value resolved = {0};
    try {
        ClosureCloner cloner(&task->input_arena, &task->input_tasks);
        Value target = {0}, cloned_target = {0};
        target.closure = callable;
        if (!cloner.copy_value(&target, &cloned_target)) {
            snprintf(message, size, "Could not copy task target.");
            free_task(task);
            return 0;
        }
        task->callable = cloned_target.closure;
        for (size_t i = 0; i < task->argument_count; i++) {
            if (!resolve(ins->operands[i + 2], variables, &resolved, message, size)) {
                if (!message[0]) snprintf(message, size, "Out of memory resolving task arguments.");
                value_clear(&resolved);
                free_task(task);
                return 0;
            }
            int copied = cloner.copy_value(&resolved, &task->arguments[i]);
            value_clear(&resolved);
            if (!copied) {
                snprintf(message, size, "Could not copy task argument graph.");
                free_task(task);
                return 0;
            }
        }
        if (!cloner.finish()) {
            snprintf(message, size, "Could not copy task argument graph.");
            free_task(task);
            return 0;
        }
    } catch (const std::bad_alloc &) {
        value_clear(&resolved);
        snprintf(message, size, "Out of memory copying task arguments.");
        free_task(task);
        return 0;
    }
    try {
        task->future = new std::future<void>(std::async(std::launch::async, [task, data, length]() {
            Buffer output = {0};
            size_t ui_total = 0;
            task->success = execute_runtime(data, length, &output, task->error, sizeof(task->error),
                                            &ui_total, task->emulate_ui, task);
            task->output = output;
        }));
    } catch (const std::system_error &exception) {
        snprintf(message, size, "Could not start task: %s", exception.what());
        free_task(task);
        return 0;
    } catch (const std::bad_alloc &) {
        snprintf(message, size, "Out of memory.");
        free_task(task);
        return 0;
    }
    task->next = arena->tasks;
    arena->tasks = task;
    arena->pending++;
    arena->count++;
    Value value = {0};
    value.task = task;
    if (!assign(variables, ins->operands[0], &value)) {
        snprintf(message, size, "Out of memory.");
        return 0;
    }
    return 1;
}

static int execute_runtime(const unsigned char *data, size_t length, Buffer *output, char *message, size_t size, size_t *ui_total, int emulate_ui, ParallelTask *worker) {
    if (!message || !size) {
        fprintf(stderr, "Invalid runtime error buffer.\n");
        return 0;
    }
    if (!output || !ui_total || (!data && length) ||
            output->size > output->capacity || (output->capacity && !output->data)) {
        snprintf(message, size, "Invalid runtime arguments.");
        return 0;
    }
    *ui_total = 0;
    Instruction *code = NULL; size_t count = 0, ui_count = 0; int last_ui_op = 0; char pending_ui_color[8] = {0};
    char **ui_ids = NULL; int *ui_id_types = NULL, *ui_id_callbacks = NULL; size_t ui_id_count = 0, ui_id_capacity = 0; int imported_ui = 0;
    int has_scene3d = 0, has_camera3d = 0, has_scene2d = 0, has_frame2d = 0, has_frame3d = 0, has_gravity2d = 0, has_gravity3d = 0;
    size_t frame_callback_start = SIZE_MAX, frame_callback_end = SIZE_MAX;
    size_t active_halt_index = SIZE_MAX, frame_callback_steps = 0;
    int frame_callback_dimension = 0, frame_callback_running = 0;
    float scene2d_x = 0, scene2d_y = 0;
    double current_frame_delta_time = 0;
    int script_role = worker ? worker->script_role : 0;
    int socket_started = 0;
    VkSocket network_socket = VK_INVALID_SOCKET;
    VkSocket network_clients[16]; size_t network_client_count = 0;
    for (size_t client = 0; client < 16; client++) network_clients[client] = VK_INVALID_SOCKET;
    message[0] = '\0';
    if (!vk_decode_bytecode(data, length, &code, &count, message, size)) return 0;
    RuntimeFunction *functions = calloc(count ? count : 1, sizeof(*functions));
    size_t function_count = 0, active_function = SIZE_MAX;
    std::vector<size_t> function_stack;
    if (!functions) { vk_free_instructions(code, count); snprintf(message, size, "Out of memory."); return 0; }
    for (size_t i = 0; i < count; i++) {
        int op = code[i].opcode;
        if (op == OP_FUNCTION) {
            size_t parent = function_stack.empty() ? SIZE_MAX : function_stack.back();
            if (!code[i].count || !valid_name(code[i].operands[0])) {
                snprintf(message, size, "Invalid function definition.");
                free(functions); vk_free_instructions(code, count); return 0;
            }
            for (size_t parameter = 1; parameter < code[i].count; parameter++) {
                if (!valid_name(code[i].operands[parameter])) {
                    snprintf(message, size, "Invalid function parameter.");
                    free(functions); vk_free_instructions(code, count); return 0;
                }
                for (size_t previous = 1; previous < parameter; previous++) {
                    if (!strcmp(code[i].operands[previous], code[i].operands[parameter])) {
                        snprintf(message, size, "Duplicate function parameter.");
                        free(functions); vk_free_instructions(code, count); return 0;
                    }
                }
            }
            for (size_t existing = 0; existing < function_count; existing++) {
                if (functions[existing].parent == parent &&
                        !strcmp(functions[existing].name, code[i].operands[0])) {
                    snprintf(message, size, "Duplicate function definition.");
                    free(functions); vk_free_instructions(code, count); return 0;
                }
            }
            active_function = function_count;
            functions[function_count] = (RuntimeFunction){
                code[i].operands[0], i, SIZE_MAX, code[i].count - 1, parent};
            function_stack.push_back(function_count++);
        } else if (op == OP_ENDFUNCTION) {
            if (function_stack.empty()) {
                snprintf(message, size, "end_function has no matching function.");
                free(functions); vk_free_instructions(code, count); return 0;
            }
            functions[function_stack.back()].end = i;
            function_stack.pop_back();
            active_function = function_stack.empty() ? SIZE_MAX : function_stack.back();
        } else if (op == OP_RETURN && function_stack.empty()) {
            snprintf(message, size, "return must be inside a function.");
            free(functions); vk_free_instructions(code, count); return 0;
        }
    }
    if (!function_stack.empty()) {
        snprintf(message, size, "Function %s is missing end_function.", functions[active_function].name);
        free(functions); vk_free_instructions(code, count); return 0;
    }
    for (size_t i = 0; i < count; i++) if (code[i].opcode == OP_CALL || code[i].opcode == OP_CLOSURE || code[i].opcode == OP_TASKSTART) {
        const char *name = code[i].operands[1];
        if (!valid_name(code[i].operands[0]) ||
                !(valid_name(name) || (code[i].opcode != OP_CLOSURE && name[0] == '$' && valid_name(name + 1)))) {
            snprintf(message, size, "Invalid function or closure instruction.");
            free(functions); vk_free_instructions(code, count); return 0;
        }
        if (code[i].opcode != OP_CLOSURE && name[0] == '$') continue;
        size_t target = 0;
        while (target < function_count && strcmp(functions[target].name, name)) target++;
        if (target == function_count) {
            snprintf(message, size, "Unknown function %s.", name);
            free(functions); vk_free_instructions(code, count); return 0;
        }
        if (code[i].opcode != OP_CLOSURE && functions[target].arity != code[i].count - 2) {
            snprintf(message, size, "Function %s expects %zu argument(s), got %zu.",
                    name, functions[target].arity, code[i].count - 2);
            free(functions); vk_free_instructions(code, count); return 0;
        }
    }
    for (size_t i = 0; i < count; i++) {
        Instruction *instruction = &code[i];
        if (instruction->opcode == OP_NATIVEIMPORT) {
            if (instruction->count != 2 || !valid_name(instruction->operands[0])) {
                snprintf(message, size, "Invalid native import instruction.");
                free(functions); vk_free_instructions(code, count); return 0;
            }
            char *path = decode_string(instruction->operands[1]);
            if (!path) {
                snprintf(message, size, "Invalid native library path for alias %s.", instruction->operands[0]);
                free(functions); vk_free_instructions(code, count); return 0;
            }
            free(path);
            for (size_t previous = 0; previous < i; previous++) {
                if (code[previous].opcode == OP_NATIVEIMPORT &&
                        !strcmp(code[previous].operands[0], instruction->operands[0])) {
                    snprintf(message, size, "Duplicate native library alias %s.", instruction->operands[0]);
                    free(functions); vk_free_instructions(code, count); return 0;
                }
            }
        } else if (instruction->opcode == OP_NATIVECALL) {
            if (instruction->count < 3 || !valid_name(instruction->operands[0]) ||
                    !valid_name(instruction->operands[1]) || !valid_name(instruction->operands[2])) {
                snprintf(message, size, "Invalid native_call instruction.");
                free(functions); vk_free_instructions(code, count); return 0;
            }
            size_t native_import = 0;
            while (native_import < count &&
                    (code[native_import].opcode != OP_NATIVEIMPORT ||
                     strcmp(code[native_import].operands[0], instruction->operands[1]))) native_import++;
            if (native_import == count) {
                snprintf(message, size, "Unknown native library alias %s.", instruction->operands[1]);
                free(functions); vk_free_instructions(code, count); return 0;
            }
        }
    }
    VkCoreProgram *core = vk_core_prepare(code, count, message, size);
    if (!core) { free(functions); vk_free_instructions(code, count); return 0; }
    Variables variables = {NULL, 0};
    ClosureArena closure_arena = {0};
    if (worker) {
        closure_arena = worker->input_arena;
        memset(&worker->input_arena, 0, sizeof(worker->input_arena));
    }
    closure_arena.next_collection = 256;
    TaskArena task_arena = {0};
    if (worker) {
        task_arena = worker->input_tasks;
        memset(&worker->input_tasks, 0, sizeof(worker->input_tasks));
    }
    VkEmulator emulator;
    vk_emulator_init(&emulator);
    Variables *scope_stack = NULL; size_t scope_depth = 0, scope_capacity = 0;
    FunctionFrame *frames = NULL; size_t frame_count = 0, frame_capacity = 0;
    TryHandler *try_handlers = NULL; size_t try_handler_count = 0, try_handler_capacity = 0;
    VKAIContext ai_context;
    vk_ai_init(&ai_context);
    int ok = 0;
    size_t first_instruction = 0;
    if (worker) {
        first_instruction = worker->start + 1;
        for (size_t i = 0; i < count; i++) {
            if (code[i].opcode == OP_IMPORT && code[i].count == 1 &&
                    !strcmp(code[i].operands[0], "ui")) imported_ui = 1;
        }
        if (worker->callable) for (size_t capture = 0; capture < worker->callable->captures.count; capture++) {
            Variable *source = &worker->callable->captures.items[capture];
            int shadowed = 0;
            for (size_t parameter = 1; parameter < code[worker->start].count; parameter++)
                if (!strcmp(source->name, code[worker->start].operands[parameter])) shadowed = 1;
            if (shadowed) continue;
            Value empty = {0};
            if (!assign(&variables, source->name, &empty)) { snprintf(message, size, "Out of memory."); goto done; }
            variables.items[variables.count - 1].cell = source->cell;
        }
        for (size_t i = 0; i < worker->argument_count; i++) {
            Value value = worker->arguments[i];
            if (value.text) {
                value.text = copy_text(value.text, strlen(value.text));
                if (!value.text) { snprintf(message, size, "Out of memory."); goto done; }
            }
            if (!assign(&variables, code[worker->start].operands[i + 1], &value)) {
                value_clear(&value);
                snprintf(message, size, "Out of memory.");
                goto done;
            }
        }
    }
    for (size_t index = first_instruction; index < count; index++) {
        if (closure_arena.closure_count + closure_arena.cell_count + task_arena.count >= closure_arena.next_collection)
            collect_closures(&closure_arena, &task_arena, &variables, scope_stack, scope_depth, frames, frame_count);
        Instruction *ins = &code[index];
        int op = ins->opcode;
        if (worker && !worker_instruction_allowed(op, worker->emulate_ui)) {
            snprintf(message, size, "Instruction is not allowed in an isolated task.");
            goto done;
        }
        if (frame_callback_running && ++frame_callback_steps > 100000) {
            snprintf(message, size, "Frame callback exceeded the 100000-instruction limit.");
            goto done;
        }
        if (op == OP_FUNCTION) {
            size_t end = vk_core_target(core, index);
            if (end == SIZE_MAX) { snprintf(message, size, "Invalid function definition."); goto done; }
            if (vk_core_function_owner(core, index) != SIZE_MAX &&
                    !make_nested_closure(&closure_arena, &variables,
                            code[index].operands[0], index, message, size)) {
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            index = end;
            continue;
        }
        if (op == OP_CLOSURE) {
            size_t function_start = vk_core_target(core, index);
            if (function_start == SIZE_MAX) { snprintf(message, size, "Unknown function %s.", ins->operands[1]); goto done; }
            if (!make_closure(&closure_arena, &variables, ins, function_start, message, size)) {
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            continue;
        }
        if (op == OP_TASKSTART) {
            size_t function_start = vk_core_target(core, index);
            Closure *callable = NULL;
            if (ins->operands[1][0] == '$') {
                Variable *target = find_variable(&variables, ins->operands[1] + 1);
                if (target && !variable_value(target)->closure) {
                    snprintf(message, size, "Task target %s is not a closure.", ins->operands[1]);
                    if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                         &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                    goto done;
                }
                if (target) {
                    callable = variable_value(target)->closure;
                    function_start = callable->start;
                }
            }
            if (function_start == SIZE_MAX) { snprintf(message, size, "Unknown function %s.", ins->operands[1]); goto done; }
            if (code[function_start].count - 1 != ins->count - 2) {
                snprintf(message, size, "Function %s expects %zu argument(s), got %zu.",
                         code[function_start].operands[0], code[function_start].count - 1, ins->count - 2);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            if (!start_task(&task_arena, &variables, ins, function_start, callable,
                    data, length, script_role, emulate_ui, message, size)) {
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            continue;
        }
        if (op == OP_TASKWAIT) {
            Value handle = {0};
            int good = valid_name(ins->operands[0]) &&
                resolve(ins->operands[1], &variables, &handle, message, size) && handle.task;
            if (!good) {
                if (!message[0]) snprintf(message, size, "task_wait requires a result variable and task value.");
                value_clear(&handle);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            ParallelTask *task = handle.task;
            value_clear(&handle);
            if (!task->waited) { finish_task(task); task_arena.pending--; }
            if (!worker && emulate_ui) vk_emulator_flush_audio();
            if (!task->output_consumed) {
                if (!buffer_append(output, task->output.data, task->output.size)) {
                    snprintf(message, size, "Out of memory collecting task output.");
                    goto done;
                }
                task->output_consumed = 1;
            }
            if (!task->success) {
                snprintf(message, size, "%s", task->error);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            if (!task->result_imported && (task->result.closure || task->result.task)) {
                ClosureArena imported_arena = {0};
                TaskArena imported_tasks = {0};
                Value imported = {0};
                int copied = 0;
                try {
                    ClosureCloner cloner(&imported_arena, &imported_tasks);
                    copied = cloner.copy_value(&task->result, &imported) && cloner.finish();
                } catch (const std::bad_alloc &) {
                    snprintf(message, size, "Out of memory copying task result.");
                }
                if (!copied) {
                    if (!message[0]) snprintf(message, size, "Could not copy task result graph.");
                    value_clear(&imported);
                    closure_arena_clear(&imported_arena);
                    clear_task_arena(&imported_tasks);
                    if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                         &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                    goto done;
                }
                value_clear(&task->result);
                task->result = imported;
                closure_arena_clear(&task->result_arena);
                clear_task_arena(&task->result_tasks);
                merge_closure_arenas(&closure_arena, &imported_arena,
                        &task_arena, &imported_tasks);
            }
            task->result_imported = 1;
            Value result = task->result;
            if (result.text) {
                result.text = copy_text(result.text, strlen(result.text));
                if (!result.text) { snprintf(message, size, "Out of memory."); goto done; }
            }
            if (!assign(&variables, ins->operands[0], &result)) {
                value_clear(&result);
                snprintf(message, size, "Out of memory.");
                goto done;
            }
            continue;
        }
        if (op == OP_CALL) {
            if (frame_count >= 1024) { snprintf(message, size, "Maximum function call depth exceeded."); goto done; }
            if (!valid_name(ins->operands[0])) { snprintf(message, size, "Invalid function result variable."); goto done; }
            Closure *closure = NULL;
            size_t function_start = vk_core_target(core, index);
            if (ins->operands[1][0] == '$') {
                Variable *callable = find_variable(&variables, ins->operands[1] + 1);
                if (callable && !variable_value(callable)->closure) {
                    snprintf(message, size, "Call target %s is not a closure.", ins->operands[1]);
                    if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                         &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                    goto done;
                }
                if (callable) {
                    closure = variable_value(callable)->closure;
                    function_start = closure->start;
                }
            }
            if (function_start == SIZE_MAX) { snprintf(message, size, "Unknown function %s.", ins->operands[1]); goto done; }
            size_t argument_count = ins->count - 2;
            if (argument_count != code[function_start].count - 1) {
                snprintf(message, size, "Function %s expects %zu argument(s), got %zu.",
                         code[function_start].operands[0], code[function_start].count - 1, argument_count);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            Value *arguments = calloc(argument_count ? argument_count : 1, sizeof(*arguments));
            if (!arguments) { snprintf(message, size, "Out of memory."); goto done; }
            int good = 1;
            for (size_t argument = 0; argument < argument_count; argument++) {
                if (!resolve(ins->operands[argument + 2], &variables, &arguments[argument], message, size)) {
                    good = 0;
                    break;
                }
            }
            if (!good) {
                for (size_t argument = 0; argument < argument_count; argument++) value_clear(&arguments[argument]);
                free(arguments);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            if (frame_count == frame_capacity) {
                size_t capacity = frame_capacity ? frame_capacity * 2 : 8;
                FunctionFrame *grown = realloc(frames, capacity * sizeof(*frames));
                if (!grown) {
                    for (size_t argument = 0; argument < argument_count; argument++) value_clear(&arguments[argument]);
                    free(arguments);
                    snprintf(message, size, "Out of memory.");
                    goto done;
                }
                frames = grown;
                frame_capacity = capacity;
            }
            char *result_name = copy_text(ins->operands[0], strlen(ins->operands[0]));
            if (!result_name) {
                for (size_t argument = 0; argument < argument_count; argument++) value_clear(&arguments[argument]);
                free(arguments);
                snprintf(message, size, "Out of memory.");
                goto done;
            }
            FunctionFrame frame = {0};
            frame.return_index = index;
            frame.result_name = result_name;
            frame.caller_variables = variables;
            frame.caller_scope_stack = scope_stack;
            frame.caller_scope_depth = scope_depth;
            frame.caller_scope_capacity = scope_capacity;
            frames[frame_count++] = frame;
            memset(&variables, 0, sizeof(variables));
            scope_stack = NULL; scope_depth = 0; scope_capacity = 0;
            if (closure) for (size_t capture = 0; capture < closure->captures.count; capture++) {
                Variable *source = &closure->captures.items[capture];
                int shadowed = 0;
                for (size_t parameter = 1; parameter < code[function_start].count; parameter++)
                    if (!strcmp(source->name, code[function_start].operands[parameter])) shadowed = 1;
                if (shadowed) continue;
                Value empty = {0};
                if (!assign(&variables, source->name, &empty)) { good = 0; break; }
                variables.items[variables.count - 1].cell = source->cell;
            }
            if (closure) {
                Value self = {0};
                self.closure = closure;
                if (!assign(&variables, code[function_start].operands[0], &self)) {
                    good = 0;
                }
            }
            for (size_t argument = 0; argument < argument_count; argument++) {
                if (!good) break;
                Value value = arguments[argument];
                memset(&arguments[argument], 0, sizeof(arguments[argument]));
                if (!assign(&variables, code[function_start].operands[argument + 1], &value)) {
                    value_clear(&value);
                    good = 0;
                    break;
                }
            }
            for (size_t argument = 0; argument < argument_count; argument++) value_clear(&arguments[argument]);
            free(arguments);
            if (!good) { snprintf(message, size, "Out of memory."); goto done; }
            index = function_start;
            continue;
        }
        if (op == OP_RETURN || op == OP_ENDFUNCTION) {
            if (!frame_count && !worker) { snprintf(message, size, "Function return has no active call."); goto done; }
            Value returned = {0};
            if (op == OP_RETURN && !resolve(ins->operands[0], &variables, &returned, message, size)) {
                value_clear(&returned);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            if (op == OP_ENDFUNCTION) {
                returned.text = copy_text("", 0);
                if (!returned.text) { snprintf(message, size, "Out of memory."); goto done; }
            }
            if (!frame_count && worker) {
                restore_scopes(&variables, scope_stack, &scope_depth);
                int copied = 0;
                try {
                    ClosureCloner cloner(&worker->result_arena, &worker->result_tasks);
                    copied = cloner.copy_value(&returned, &worker->result) && cloner.finish();
                } catch (const std::bad_alloc &) {
                    snprintf(message, size, "Out of memory copying task result.");
                }
                value_clear(&returned);
                if (!copied) {
                    if (!message[0]) snprintf(message, size, "Could not copy task result graph.");
                    goto done;
                }
                ok = 1;
                goto done;
            }
            while (try_handler_count && try_handlers[try_handler_count - 1].frame_depth == frame_count)
                free(try_handlers[--try_handler_count].error_name);
            restore_scopes(&variables, scope_stack, &scope_depth);
            clear_scope_stack(scope_stack, scope_depth);
            scope_stack = NULL; scope_depth = 0; scope_capacity = 0;
            variables_clear(&variables);
            FunctionFrame frame = frames[--frame_count];
            variables = frame.caller_variables;
            scope_stack = frame.caller_scope_stack;
            scope_depth = frame.caller_scope_depth;
            scope_capacity = frame.caller_scope_capacity;
            size_t return_index = frame.return_index;
            int assigned = assign(&variables, frame.result_name, &returned);
            free(frame.result_name);
            if (!assigned) { value_clear(&returned); snprintf(message, size, "Out of memory."); goto done; }
            index = return_index;
            continue;
        }
        if (op == OP_SCOPE) {
            if (scope_depth == scope_capacity) {
                size_t capacity = scope_capacity ? scope_capacity * 2 : 4;
                Variables *grown = realloc(scope_stack, capacity * sizeof(*scope_stack));
                if (!grown) { snprintf(message, size, "Out of memory."); goto done; }
                scope_stack = grown; scope_capacity = capacity;
            }
            Variables snapshot = {NULL, 0};
            if (!variables_copy(&variables, &snapshot)) { snprintf(message, size, "Out of memory."); goto done; }
            scope_stack[scope_depth++] = snapshot;
            continue;
        }
        if (op == OP_ENDSCOPE) {
            if (!scope_depth) { snprintf(message, size, "end_scope has no matching scope."); goto done; }
            restore_scope(&variables, &scope_stack[--scope_depth]);
            continue;
        }
        if (op == OP_TRY) {
            if (!valid_name(ins->operands[0]) || !valid_name(ins->operands[1])) {
                snprintf(message, size, "try needs a catch label and valid error variable.");
                goto done;
            }
            if (try_handler_count == try_handler_capacity) {
                size_t capacity = try_handler_capacity ? try_handler_capacity * 2 : 4;
                TryHandler *grown = realloc(try_handlers, capacity * sizeof(*try_handlers));
                if (!grown) { snprintf(message, size, "Out of memory."); goto done; }
                try_handlers = grown;
                try_handler_capacity = capacity;
            }
            size_t target = vk_core_target(core, index);
            char *error_name = copy_text(ins->operands[1], strlen(ins->operands[1]));
            if (target == SIZE_MAX || !error_name) {
                free(error_name);
                if (target == SIZE_MAX) snprintf(message, size, "Unknown try catch label %s.", ins->operands[0]);
                else snprintf(message, size, "Out of memory.");
                goto done;
            }
            try_handlers[try_handler_count++] = (TryHandler){target, frame_count, scope_depth, error_name};
            continue;
        }
        if (op == OP_ENDTRY) {
            if (!try_handler_count || try_handlers[try_handler_count - 1].frame_depth != frame_count ||
                    try_handlers[try_handler_count - 1].scope_depth != scope_depth) {
                snprintf(message, size, "end_try has no matching try in this scope.");
                goto done;
            }
            free(try_handlers[--try_handler_count].error_name);
            continue;
        }
        if (op == OP_THROW) {
            Value thrown = {0};
            if (!resolve(ins->operands[0], &variables, &thrown, message, size)) {
                value_clear(&thrown);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            char *description = value_text(&thrown);
            value_clear(&thrown);
            if (!description) { snprintf(message, size, "Out of memory."); goto done; }
            snprintf(message, size, "%s", description[0] ? description : "Runtime error.");
            free(description);
            if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                 &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
            goto done;
        }
        if (op == OP_TIMENOW || op == OP_DATENOW) {
            if (!valid_name(ins->operands[0])) { snprintf(message, size, "Invalid variable name."); goto done; }
            double epoch = 0;
            char utc[32];
            if (!vk_clock_now(&epoch, utc, sizeof(utc))) { snprintf(message, size, "Could not read system clock."); goto done; }
            Value current = {0};
            if (op == OP_TIMENOW) {
                current.is_number = 1;
                current.number = epoch;
            } else {
                current.text = copy_text(utc, strlen(utc));
                if (!current.text) { snprintf(message, size, "Out of memory."); goto done; }
            }
            if (!assign(&variables, ins->operands[0], &current)) { value_clear(&current); goto done; }
            continue;
        }
        if (op == OP_FILEREAD || op == OP_FILEWRITE || op == OP_FILEAPPEND) {
            int reading = op == OP_FILEREAD;
            if (reading && !valid_name(ins->operands[0])) { snprintf(message, size, "Invalid variable name."); goto done; }
            Value path = {0}, text = {0};
            int good = resolve(ins->operands[reading ? 1 : 0], &variables, &path, message, size);
            if (good && !reading) good = resolve(ins->operands[1], &variables, &text, message, size);
            if (good && (!value_is_text(&path) || (!reading && !value_is_text(&text)))) {
                snprintf(message, size, "File path and contents must be text.");
                good = 0;
            }
            char *contents = NULL;
            if (good && reading) { contents = vk_file_read_text(path.text, message, size); good = contents != NULL; }
            else if (good) good = vk_file_write_text(path.text, text.text, op == OP_FILEAPPEND, message, size);
            value_clear(&path);
            value_clear(&text);
            if (good && reading) {
                Value result = {0};
                result.text = contents;
                good = assign(&variables, ins->operands[0], &result);
                if (!good) { value_clear(&result); snprintf(message, size, "Out of memory."); }
            }
            if (!good && !unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                    &scope_depth, &scope_capacity, &variables, message, size, &index)) goto done;
            continue;
        }
        if (op == OP_IMPORT) {
            if (ins->count != 1 || strcmp(ins->operands[0], "ui") || imported_ui || ui_count) { snprintf(message, size, "Place one 'import ui' before all UI instructions."); goto done; }
            imported_ui = 1;
            continue;
        }
        if (op == OP_NATIVEIMPORT) {
            char *path = decode_string(ins->operands[1]);
            char native_error[4096] = {0};
            int loaded = path && vk_native_load(path, native_error, sizeof(native_error));
            free(path);
            if (!loaded) {
                snprintf(message, size, "%s", native_error[0] ? native_error : "Could not load native library.");
                goto done;
            }
            continue;
        }
        if (op == OP_NATIVECALL) {
            if (!invoke_native(code, count, ins, &variables, message, size)) goto done;
            continue;
        }
        int is_ui = (op >= OP_WINDOW && op <= OP_UIINPUT) || (op >= OP_UICOLOR && op <= OP_UIAUTOTURN) || op == OP_UIID || op == OP_UIBIND || op == OP_UIONCLICK || (op >= OP_UISCENE3D && op <= OP_UISPIN3D) || (op >= OP_UISCENE2D && op <= OP_UIKEYMOVE2D) || (op >= OP_UIPHYSICS2D && op <= OP_UIMESH3D) || (op >= OP_UIKEYMOVE3D && op <= OP_UIANIMATE3D);
        if (is_ui && !imported_ui) { snprintf(message, size, "Add 'import ui' before using UI instructions."); goto done; }
        if (is_ui && emulate_ui && !vk_emulator_available()) {
            snprintf(message, size, "This build does not include the SDL3 UI emulator.");
            goto done;
        }
        if (op == OP_SERVERSCRIPT || op == OP_LOCALSCRIPT) {
            if (script_role || index != 0) { snprintf(message, size, "Declare one script role as the first instruction."); goto done; }
            script_role = op;
            continue;
        }
        if (script_role == OP_SERVERSCRIPT && is_ui) { snprintf(message, size, "Server scripts cannot create UI."); goto done; }
        if ((op >= OP_NETLISTEN && op <= OP_NETBROADCAST) || op == OP_NETPEERCOUNT) {
            if (!script_role) { snprintf(message, size, "Declare server_script or local_script before networking."); goto done; }
            if (op == OP_NETPEERCOUNT) {
                if (!valid_name(ins->operands[0])) { snprintf(message, size, "Invalid variable name for net_peer_count."); goto done; }
                Value count_value = {1, (double)(network_client_count + (network_socket != VK_INVALID_SOCKET ? 1 : 0)), NULL, 0, 0};
                if (!assign(&variables, ins->operands[0], &count_value)) goto done;
                continue;
            }
            if (op == OP_NETLISTEN && script_role != OP_SERVERSCRIPT) { snprintf(message, size, "net_listen requires server_script."); goto done; }
            if (op == OP_NETCONNECT && script_role != OP_LOCALSCRIPT) { snprintf(message, size, "net_connect requires local_script."); goto done; }
            if (op == OP_NETLISTENMULTI && script_role != OP_SERVERSCRIPT) { snprintf(message, size, "net_listen_multi requires server_script."); goto done; }
            if ((op == OP_NETSENDTO || op == OP_NETRECEIVEFROM || op == OP_NETBROADCAST) && script_role != OP_SERVERSCRIPT) { snprintf(message, size, "Multi-client networking requires server_script."); goto done; }
            if (op == OP_NETLISTENMULTI) {
                Value host = {0}, port = {0}, client_count = {0};
                int good = resolve(ins->operands[0], &variables, &host, message, size) && resolve(ins->operands[1], &variables, &port, message, size) && resolve(ins->operands[2], &variables, &client_count, message, size);
                if (!good || !value_is_text(&host) || !host.text || !host.text[0] || strlen(host.text) > 255 || !port.is_number || port.number < 1 || port.number > 65535 || floor(port.number) != port.number || !client_count.is_number || client_count.number < 2 || client_count.number > 16 || floor(client_count.number) != client_count.number) {
                    value_clear(&host); value_clear(&port); value_clear(&client_count);
                    snprintf(message, size, "net_listen_multi needs an address, port 1 to 65535, and client count 2 to 16."); goto done;
                }
                VkSocket listener = vk_game_open_listener(host.text, (unsigned short)port.number, &socket_started);
                if (listener == VK_INVALID_SOCKET) { snprintf(message, size, "Could not listen on %s:%.0f.", host.text, port.number); value_clear(&host); value_clear(&port); value_clear(&client_count); goto done; }
                VkSocket accepted[16]; size_t accepted_count = (size_t)client_count.number;
                for (size_t client = 0; client < accepted_count; client++) {
                    accepted[client] = vk_game_accept(listener);
                    if (accepted[client] == VK_INVALID_SOCKET) {
                        for (size_t previous = 0; previous < client; previous++) vk_game_socket_close(accepted[previous]);
                        vk_game_socket_close(listener); value_clear(&host); value_clear(&port); value_clear(&client_count);
                        snprintf(message, size, "Could not accept every requested TCP client."); goto done;
                    }
                }
                vk_game_socket_close(listener);
                vk_game_socket_close(network_socket); network_socket = VK_INVALID_SOCKET;
                for (size_t client = 0; client < network_client_count; client++) vk_game_socket_close(network_clients[client]);
                network_client_count = accepted_count;
                for (size_t client = 0; client < accepted_count; client++) network_clients[client] = accepted[client];
                value_clear(&host); value_clear(&port); value_clear(&client_count);
                continue;
            }
            if (op == OP_NETLISTEN || op == OP_NETCONNECT) {
                Value host = {0}, port = {0};
                int good = resolve(ins->operands[0], &variables, &host, message, size) && resolve(ins->operands[1], &variables, &port, message, size);
                if (!good || !value_is_text(&host) || !host.text || !host.text[0] || strlen(host.text) > 255 || port.is_number == 0 || port.number < 1 || port.number > 65535 || floor(port.number) != port.number) {
                    value_clear(&host); value_clear(&port);
                    snprintf(message, size, "Network address must be nonempty text and port must be an integer from 1 to 65535.");
                    goto done;
                }
                VkSocket opened = vk_game_open_tcp(host.text, (unsigned short)port.number, op == OP_NETLISTEN, &socket_started);
                if (opened == VK_INVALID_SOCKET) {
                    snprintf(message, size, "Could not %s %s:%.0f.", op == OP_NETLISTEN ? "accept a peer on" : "connect to", host.text, port.number);
                    value_clear(&host); value_clear(&port); goto done;
                }
                vk_game_socket_close(network_socket);
                for (size_t client = 0; client < network_client_count; client++) vk_game_socket_close(network_clients[client]);
                network_client_count = 0;
                network_socket = opened;
                value_clear(&host); value_clear(&port);
                continue;
            }
            if (op == OP_NETSEND) {
                if (network_socket == VK_INVALID_SOCKET) { snprintf(message, size, "net_send requires an open connection."); goto done; }
                Value value = {0};
                if (!resolve(ins->operands[0], &variables, &value, message, size)) goto done;
                char *text = value_text(&value);
                value_clear(&value);
                int sent = text && vk_game_send_message(network_socket, text, strlen(text));
                free(text);
                if (!sent) { snprintf(message, size, "Could not send message; messages are limited to 16 KiB."); goto done; }
                continue;
            }
            if (op == OP_NETRECEIVE) {
                if (network_socket == VK_INVALID_SOCKET) { snprintf(message, size, "net_receive requires an open connection."); goto done; }
                if (!valid_name(ins->operands[0])) { snprintf(message, size, "Invalid variable name for net_receive."); goto done; }
                char *text = vk_game_receive_message(network_socket);
                if (!text) { snprintf(message, size, "Could not receive a valid UTF-8 message within 16 KiB."); goto done; }
                Value received = {0, 0, text, 0, 0};
                if (!assign(&variables, ins->operands[0], &received)) { value_clear(&received); goto done; }
                continue;
            }
            if (op == OP_NETSENDTO) {
                Value client = {0}, value = {0};
                int good = resolve(ins->operands[0], &variables, &client, message, size) && resolve(ins->operands[1], &variables, &value, message, size);
                if (!good || !client.is_number || floor(client.number) != client.number || client.number < 1 || client.number > (double)network_client_count) {
                    value_clear(&client); value_clear(&value); snprintf(message, size, "net_send_to client id must identify an accepted client."); goto done;
                }
                size_t client_index = (size_t)client.number - 1;
                char *text = value_text(&value); value_clear(&value); value_clear(&client);
                if (!text || !vk_game_send_message(network_clients[client_index], text, strlen(text))) { free(text); snprintf(message, size, "Could not send message; messages are limited to 16 KiB."); goto done; }
                free(text);
                continue;
            }
            if (op == OP_NETRECEIVEFROM) {
                if (!network_client_count || !valid_name(ins->operands[0]) || !valid_name(ins->operands[1])) { snprintf(message, size, "net_receive_from needs an open multi-client server and two valid variable names."); goto done; }
                fd_set readable; FD_ZERO(&readable);
#ifndef _WIN32
                VkSocket maximum = 0;
#endif
                for (size_t client = 0; client < network_client_count; client++) {
                    FD_SET(network_clients[client], &readable);
#ifndef _WIN32
                    if (network_clients[client] > maximum) maximum = network_clients[client];
#endif
                }
                struct timeval timeout = {60, 0};
#ifdef _WIN32
                int ready = select(0, &readable, NULL, NULL, &timeout);
#else
                int ready = select(maximum + 1, &readable, NULL, NULL, &timeout);
#endif
                if (ready <= 0) { snprintf(message, size, "Timed out waiting for a client message."); goto done; }
                size_t client = 0;
                while (client < network_client_count && !FD_ISSET(network_clients[client], &readable)) client++;
                if (client == network_client_count) { snprintf(message, size, "Could not identify the client message source."); goto done; }
                char *text = vk_game_receive_message(network_clients[client]);
                if (!text) { snprintf(message, size, "Could not receive a valid UTF-8 message within 16 KiB."); goto done; }
                Value sender = {1, (double)client + 1, NULL, 0, 0}, received = {0, 0, text, 0, 0};
                if (!assign(&variables, ins->operands[0], &sender) || !assign(&variables, ins->operands[1], &received)) { value_clear(&received); goto done; }
                continue;
            }
            if (op == OP_NETBROADCAST) {
                if (!network_client_count) { snprintf(message, size, "net_broadcast requires accepted clients."); goto done; }
                Value broadcast_value = {0};
                if (!resolve(ins->operands[0], &variables, &broadcast_value, message, size)) goto done;
                char *text = value_text(&broadcast_value); value_clear(&broadcast_value);
                int sent = text != NULL;
                for (size_t client = 0; sent && client < network_client_count; client++) sent = vk_game_send_message(network_clients[client], text, strlen(text));
                free(text);
                if (!sent) { snprintf(message, size, "Could not broadcast message; messages are limited to 16 KiB."); goto done; }
                continue;
            }
            vk_game_socket_close(network_socket);
            network_socket = VK_INVALID_SOCKET;
            for (size_t client = 0; client < network_client_count; client++) vk_game_socket_close(network_clients[client]);
            network_client_count = 0;
            continue;
        }
        if (op == OP_HALT) {
            restore_scopes(&variables, scope_stack, &scope_depth);
            if (emulate_ui && ui_count) {
                active_halt_index = index;
                for (size_t widget = 0; widget < emulator.widget_count; widget++) {
                    VkEmulatorWidget *element = &emulator.widgets[widget];
                    Variable *bound = element->binding ? find_variable(&variables, element->binding) : NULL;
                    if (bound) {
                        char *text = value_text(variable_value(bound));
                        int updated = text && vk_emulator_set_value(&emulator, element->id, text);
                        free(text);
                        if (!updated) goto done;
                    }
                }
                VkEmulatorEvent event = {0};
                if (!vk_emulator_wait(&emulator, &event, message, size)) goto done;
                for (size_t widget = 0; widget < emulator.widget_count; widget++) {
                    VkEmulatorWidget *element = &emulator.widgets[widget];
                    if (!element->binding || element->kind != VK_EMULATOR_INPUT) continue;
                    Value input = {0, 0, copy_text(element->value ? element->value : "",
                                                 strlen(element->value ? element->value : "")), 0, 0};
                    if (!input.text || !assign(&variables, element->binding, &input)) {
                        value_clear(&input);
                        snprintf(message, size, "Could not update the bound input variable.");
                        goto done;
                    }
                }
                if (event.frame_tick) {
                    if (has_scene2d) {
                        VkEmulatorCollision collision = {0};
                        current_frame_delta_time = event.delta_time;
                        if (!vk_emulator_step_2d(&emulator, event.delta_time,
                                &collision)) {
                            snprintf(message, size, "Could not update the 2D game scene.");
                            goto done;
                        }
                        if (frame_callback_dimension == 2 &&
                                !update_frame_variables(&variables,
                                event.delta_time, &collision, message, size))
                            goto done;
                    }
                    if (has_scene3d) {
                        VkEmulatorCollision collision = {0};
                        current_frame_delta_time = event.delta_time;
                        if (!vk_emulator_step_3d(&emulator, event.delta_time,
                                &collision)) {
                            snprintf(message, size, "Could not update the 3D game scene.");
                            goto done;
                        }
                        if (frame_callback_dimension == 3 &&
                                !update_frame_variables(&variables,
                                event.delta_time, &collision, message, size))
                            goto done;
                    }
                    if (frame_callback_start != SIZE_MAX) {
                        frame_callback_running = 1;
                        frame_callback_steps = 0;
                        index = frame_callback_start - 1;
                        continue;
                    }
                    index = active_halt_index - 1;
                    continue;
                }
                if (event.key[0]) {
                    if (event.shortcut_message &&
                            !vk_emulator_show_message(&emulator, event.shortcut_message, message, size)) goto done;
                    index = active_halt_index - 1;
                    continue;
                }
                if (!event.closed && event.button_index_plus_one) {
                    VkEmulatorWidget *button = &emulator.widgets[event.button_index_plus_one - 1];
                    if (!button->callback) {
                        char *button_message = vk_emulator_button_message(&emulator, event.button_index_plus_one - 1);
                        if (!button_message) { snprintf(message, size, "Could not format the button message."); goto done; }
                        int shown = vk_emulator_show_message(&emulator, button_message, message, size);
                        free(button_message);
                        if (!shown) goto done;
                        index = active_halt_index - 1;
                        continue;
                    }
                    Value button_id = {0, 0, copy_text(button->id, strlen(button->id)), 0, 0};
                    Value button_text = {0, 0, copy_text(button->text, strlen(button->text)), 0, 0};
                    if (!button_id.text || !button_text.text ||
                            !assign(&variables, "event_button_id", &button_id) ||
                            !assign(&variables, "event_button_text", &button_text)) {
                        value_clear(&button_id);
                        value_clear(&button_text);
                        goto done;
                    }
                    size_t destination = (size_t)-1;
                    for (size_t target = 0; target < count; target++)
                        if (code[target].opcode == OP_LABEL &&
                                !strcmp(code[target].operands[0], button->callback)) {
                            destination = target;
                            break;
                        }
                    if (destination == (size_t)-1) {
                        snprintf(message, size, "Unknown callback label %s.", button->callback);
                        goto done;
                    }
                    index = destination;
                    continue;
                }
                if (!event.closed) {
                    index = active_halt_index - 1;
                    continue;
                }
            }
            break;
        }
        if (op == OP_LABEL) continue;
        Value value = {0}, replacement = {0};
        if (op == OP_JUMP || op == OP_LEAVE || op == OP_IF || op == OP_UNLESS) {
            int truth = 1;
            if (op != OP_JUMP && op != OP_LEAVE) { if (!resolve(ins->operands[0], &variables, &value, message, size)) goto done; truth = truthy(&value) != 0; value_clear(&value); }
            const char *target = ins->operands[op == OP_JUMP || op == OP_LEAVE ? 0 : 1];
            size_t destination = 0, exited = 0;
            int take = vk_core_branch(core, index, truth, &destination, &exited);
            if (take < 0) { snprintf(message, size, "Unknown label %s.", target); goto done; }
            if (take) {
                if (op == OP_LEAVE) {
                    while (exited--) {
                        if (!try_handler_count || try_handlers[try_handler_count - 1].frame_depth != frame_count ||
                                try_handlers[try_handler_count - 1].scope_depth != scope_depth) {
                            snprintf(message, size, "leave has no matching try handler.");
                            goto done;
                        }
                        free(try_handlers[--try_handler_count].error_name);
                    }
                }
                index = destination;
            }
            continue;
        }
        if (op == OP_UIID || op == OP_UIBIND || op == OP_UIONCLICK) {
            if (ui_count == 0) { snprintf(message, size, "Create a window before using UI ids or bindings."); goto done; }
            if (op == OP_UIID) {
                if (!((last_ui_op >= OP_UILABEL && last_ui_op <= OP_UIINPUT) || (last_ui_op >= OP_UIBOX3D && last_ui_op <= OP_UIPLANE3D) || last_ui_op == OP_UIMESH3D)) { snprintf(message, size, "ui_id needs a unique nonempty id after a control or 3D object."); goto done; }
                Value identifier = {0};
                if (!resolve(ins->operands[0], &variables, &identifier, message, size)) goto done;
                if (!value_is_text(&identifier) || !identifier.text || !identifier.text[0]) { value_clear(&identifier); snprintf(message, size, "ui_id needs a unique nonempty id after a control or 3D object."); goto done; }
                for (size_t id = 0; id < ui_id_count; id++) if (!strcmp(ui_ids[id], identifier.text)) { value_clear(&identifier); snprintf(message, size, "ui_id needs a unique nonempty id after a control or 3D object."); goto done; }
                if (!grow_ui_ids(&ui_ids, &ui_id_types, &ui_id_callbacks, &ui_id_capacity, ui_id_count)) { value_clear(&identifier); goto done; }
                ui_ids[ui_id_count] = identifier.text;
                ui_id_types[ui_id_count] = last_ui_op;
                ui_id_callbacks[ui_id_count] = 0;
                int is_3d_object =
                        (last_ui_op >= OP_UIBOX3D &&
                        last_ui_op <= OP_UIPLANE3D) ||
                        last_ui_op == OP_UIMESH3D;
                int assigned = !emulate_ui ||
                        (is_3d_object ?
                        vk_emulator_set_last_3d_id(&emulator, identifier.text) :
                        vk_emulator_set_last_id(&emulator, identifier.text));
                if (!assigned) {
                    ui_ids[ui_id_count] = NULL;
                    value_clear(&identifier);
                    snprintf(message, size, "Could not assign the UI element id.");
                    goto done;
                }
                ui_id_count++;
                identifier.text = NULL;
                last_ui_op = OP_UIID;
            } else if (op == OP_UIBIND) {
                Value identifier = {0};
                if (!resolve(ins->operands[0], &variables, &identifier, message, size)) goto done;
                size_t id = 0;
                while (id < ui_id_count && (!value_is_text(&identifier) || strcmp(ui_ids[id], identifier.text ? identifier.text : ""))) id++;
                value_clear(&identifier);
                if (id == ui_id_count || (ui_id_types[id] != OP_UILABEL && ui_id_types[id] != OP_UIINPUT) || !find_variable(&variables, ins->operands[1])) { snprintf(message, size, "ui_bind needs an existing label or input id and defined variable name."); goto done; }
                if (emulate_ui && !vk_emulator_bind(&emulator, ui_ids[id], ins->operands[1])) {
                    snprintf(message, size, "Could not bind the UI element to variable %s.", ins->operands[1]);
                    goto done;
                }
                last_ui_op = OP_UIBIND;
            } else {
                Value identifier = {0};
                if (!resolve(ins->operands[0], &variables, &identifier, message, size)) goto done;
                size_t id = 0;
                while (id < ui_id_count && (!value_is_text(&identifier) || strcmp(ui_ids[id], identifier.text ? identifier.text : ""))) id++;
                value_clear(&identifier);
                int label_found = 0;
                for (size_t j = 0; j < count; j++) if (code[j].opcode == OP_LABEL && !strcmp(code[j].operands[0], ins->operands[1])) { label_found = 1; break; }
                if (id == ui_id_count) { snprintf(message, size, "ui_onclick needs an existing button id."); goto done; }
                if (ui_id_types[id] != OP_UIBUTTON) { snprintf(message, size, "ui_onclick requires a button id."); goto done; }
                if (!label_found) { snprintf(message, size, "Unknown callback label %s.", ins->operands[1]); goto done; }
                if (ui_id_callbacks[id]) { snprintf(message, size, "Button %s already has a callback.", ui_ids[id]); goto done; }
                if (emulate_ui && !vk_emulator_set_callback(&emulator, ui_ids[id], ins->operands[1])) {
                    snprintf(message, size, "Could not attach the UI callback.");
                    goto done;
                }
                ui_id_callbacks[id] = 1;
                last_ui_op = OP_UIONCLICK;
            }
            continue;
        }
        if (op >= OP_UISCENE3D && op <= OP_UISPIN3D) {
            if (ui_count == 0) { snprintf(message, size, "Create a window before adding a 3D scene."); goto done; }
            if (op == OP_UISCENE3D) {
                if (has_scene3d) { snprintf(message, size, "A window can only have one 3D viewport."); goto done; }
                Value parts[4] = {{0}};
                int good = 1;
                for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
                for (size_t k = 0; k < 4 && good; k++) if (!parts[k].is_number || parts[k].number < 0 || parts[k].number > 10000) { snprintf(message, size, "3D viewport positions and sizes must be numbers from 0 to 10000."); good = 0; }
                if (good && (parts[2].number < 1 || parts[3].number < 1)) { snprintf(message, size, "3D viewport dimensions must be positive."); good = 0; }
                if (!good) {
                    for (size_t k = 0; k < 4; k++) value_clear(&parts[k]);
                    goto done;
                }
                int emulator_added = !emulate_ui || vk_emulator_add_widget(&emulator,
                        VK_EMULATOR_SCENE3D, "3D scene", (float)parts[0].number,
                        (float)parts[1].number, (float)parts[2].number,
                        (float)parts[3].number, NULL);
                for (size_t k = 0; k < 4; k++) value_clear(&parts[k]);
                if (!emulator_added) {
                    snprintf(message, size, "Could not create the 3D preview area.");
                    goto done;
                }
                has_scene3d = 1;
            } else {
                if (!has_scene3d) { snprintf(message, size, "Add ui_scene3d before 3D scene instructions."); goto done; }
                if (op == OP_UISPIN3D) {
                    Value identifier = {0}, duration = {0};
                    int good = resolve(ins->operands[0], &variables, &identifier, message, size) && resolve(ins->operands[1], &variables, &duration, message, size);
                    size_t id = 0;
                    while (good && id < ui_id_count && (!value_is_text(&identifier) || strcmp(ui_ids[id], identifier.text ? identifier.text : ""))) id++;
                    if (!good || id == ui_id_count || !((ui_id_types[id] >= OP_UIBOX3D && ui_id_types[id] <= OP_UIPLANE3D) || ui_id_types[id] == OP_UIMESH3D) || !duration.is_number || duration.number < 0.1 || duration.number > 3600) {
                        snprintf(message, size, "ui_spin3d needs a 3D object id and duration from 0.1 to 3600 seconds.");
                        value_clear(&identifier); value_clear(&duration); goto done;
                    }
                    if (emulate_ui && !vk_emulator_set_3d_spin(&emulator,
                            identifier.text, (float)duration.number)) {
                        snprintf(message, size, "Could not set 3D spin for %s.",
                                identifier.text);
                        value_clear(&identifier); value_clear(&duration);
                        goto done;
                    }
                    value_clear(&identifier); value_clear(&duration);
                } else {
                    Value parts[7] = {{0}};
                    int good = 1;
                    for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
                    size_t numeric_count = (op == OP_UICAMERA3D || op == OP_UILIGHT3D) ? ins->count : ins->count - 1;
                    for (size_t k = 0; k < numeric_count && good; k++) if (!parts[k].is_number || parts[k].number < -10000 || parts[k].number > 10000) { snprintf(message, size, "3D coordinates and dimensions must be numbers from -10000 to 10000."); good = 0; }
                    if (good && op == OP_UICAMERA3D && has_camera3d) { snprintf(message, size, "A 3D scene can only have one camera."); good = 0; }
                    if (good && op == OP_UICAMERA3D && parts[0].number == 0 && parts[1].number == 0 && parts[2].number == 0) { snprintf(message, size, "3D camera cannot be placed at the origin."); good = 0; }
                    if (good && op == OP_UILIGHT3D && parts[3].number < 0) { snprintf(message, size, "3D light intensity must be nonnegative."); good = 0; }
                    if (good && op == OP_UIBOX3D && (parts[3].number <= 0 || parts[4].number <= 0 || parts[5].number <= 0)) { snprintf(message, size, "3D box dimensions must be positive."); good = 0; }
                    if (good && op == OP_UISPHERE3D && parts[3].number <= 0) { snprintf(message, size, "3D sphere radius must be positive."); good = 0; }
                    if (good && op == OP_UICYLINDER3D && (parts[3].number <= 0 || parts[4].number <= 0)) { snprintf(message, size, "3D cylinder dimensions must be positive."); good = 0; }
                    if (good && op == OP_UICONE3D && (parts[3].number < 0 || parts[4].number <= 0 || parts[5].number <= 0 || (parts[3].number == 0 && parts[4].number == 0))) { snprintf(message, size, "3D cone dimensions are invalid."); good = 0; }
                    if (good && op == OP_UITORUS3D && (parts[3].number <= 0 || parts[4].number <= 0)) { snprintf(message, size, "3D torus radii must be positive."); good = 0; }
                    if (good && op == OP_UIPLANE3D && (parts[3].number <= 0 || parts[4].number <= 0)) { snprintf(message, size, "3D plane dimensions must be positive."); good = 0; }
                    if (good && op >= OP_UIBOX3D && op <= OP_UIPLANE3D) {
                        const char *color = parts[ins->count - 1].text;
                        int valid = value_is_text(&parts[ins->count - 1]) && color && strlen(color) == 7 && color[0] == '#';
                        for (size_t digit = 1; valid && digit < 7; digit++) if (!isxdigit((unsigned char)color[digit])) valid = 0;
                        if (!valid) { snprintf(message, size, "3D primitive color must use #RRGGBB."); good = 0; }
                    }
                    if (good && emulate_ui && op >= OP_UIBOX3D &&
                            op <= OP_UIPLANE3D) {
                        VkEmulator3DPrimitive primitive =
                                op == OP_UIBOX3D ? VK_EMULATOR_3D_BOX :
                                op == OP_UISPHERE3D ? VK_EMULATOR_3D_SPHERE :
                                op == OP_UICYLINDER3D ? VK_EMULATOR_3D_CYLINDER :
                                op == OP_UICONE3D ? VK_EMULATOR_3D_CONE :
                                op == OP_UITORUS3D ? VK_EMULATOR_3D_TORUS :
                                VK_EMULATOR_3D_PLANE;
                        float a = 0, b = 0, c = 0;
                        if (op == OP_UIBOX3D) {
                            a = (float)parts[3].number;
                            b = (float)parts[4].number;
                            c = (float)parts[5].number;
                        } else if (op == OP_UISPHERE3D) {
                            a = (float)parts[3].number;
                        } else if (op == OP_UICYLINDER3D) {
                            a = (float)parts[3].number;
                            b = (float)parts[4].number;
                        } else if (op == OP_UICONE3D) {
                            a = (float)parts[3].number;
                            b = (float)parts[4].number;
                            c = (float)parts[5].number;
                        } else if (op == OP_UITORUS3D) {
                            a = (float)parts[3].number;
                            b = (float)parts[4].number;
                        } else {
                            a = (float)parts[3].number;
                            b = (float)parts[4].number;
                        }
                        if (!vk_emulator_add_3d_primitive(&emulator, NULL,
                                primitive, (float)parts[0].number,
                                (float)parts[1].number,
                                (float)parts[2].number, a, b, c,
                                parts[ins->count - 1].text)) {
                            snprintf(message, size,
                                    "Could not create the 3D primitive.");
                            good = 0;
                        }
                    }
                    if (good && emulate_ui && op == OP_UICAMERA3D &&
                            !vk_emulator_set_3d_camera(&emulator,
                            (float)parts[0].number, (float)parts[1].number,
                            (float)parts[2].number)) {
                        snprintf(message, size, "Could not set 3D camera.");
                        good = 0;
                    }
                    if (good && emulate_ui && op == OP_UILIGHT3D &&
                            !vk_emulator_add_3d_light(&emulator,
                            (float)parts[0].number, (float)parts[1].number,
                            (float)parts[2].number,
                            (float)parts[3].number)) {
                        snprintf(message, size, "Could not add 3D light.");
                        good = 0;
                    }
                    for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
                    if (!good) goto done;
                    if (op == OP_UICAMERA3D) has_camera3d = 1;
                }
            }
            ui_count++;
            last_ui_op = op;
            continue;
        }
        if (op >= OP_UISCENE2D && op <= OP_UIKEYMOVE2D) {
            if (ui_count == 0) { snprintf(message, size, "Create a window before adding a 2D game scene."); goto done; }
            if (op == OP_UISCENE2D) {
                if (has_scene2d) { snprintf(message, size, "A window can only have one 2D game scene."); goto done; }
                Value parts[4] = {{0}};
                int good = 1;
                for (size_t k = 0; k < 4 && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
                for (size_t k = 0; k < 4 && good; k++) if (!parts[k].is_number || parts[k].number < 0 || parts[k].number > 10000) { snprintf(message, size, "2D viewport positions and sizes must be numbers from 0 to 10000."); good = 0; }
                if (good && (parts[2].number < 1 || parts[3].number < 1)) { snprintf(message, size, "2D viewport dimensions must be positive."); good = 0; }
                if (!good) {
                    for (size_t k = 0; k < 4; k++) value_clear(&parts[k]);
                    goto done;
                }
                scene2d_x = (float)parts[0].number;
                scene2d_y = (float)parts[1].number;
                int emulator_added = !emulate_ui || vk_emulator_add_widget(&emulator,
                        VK_EMULATOR_SCENE2D, "", scene2d_x,
                        (float)parts[1].number, (float)parts[2].number,
                        (float)parts[3].number, "#E4EAF0");
                for (size_t k = 0; k < 4; k++) value_clear(&parts[k]);
                if (!emulator_added) {
                    snprintf(message, size, "Could not create the 2D scene.");
                    goto done;
                }
                has_scene2d = 1;
            } else {
                if (!has_scene2d) { snprintf(message, size, "Add ui_scene2d before 2D game objects."); goto done; }
                Value parts[6] = {{0}};
                int good = 1;
                for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
                if (op == OP_UIRECT2D || op == OP_UICIRCLE2D) {
                    Value *identifier = &parts[0];
                    if (good && (!value_is_text(identifier) || !identifier->text || !identifier->text[0])) { snprintf(message, size, "2D object ids must be unique nonempty text."); good = 0; }
                    for (size_t k = 0; good && k < ui_id_count; k++) if (!strcmp(ui_ids[k], identifier->text)) { snprintf(message, size, "2D object ids must be unique nonempty text."); good = 0; }
                    size_t numeric_count = op == OP_UIRECT2D ? 4 : 3;
                    for (size_t k = 1; k <= numeric_count && good; k++) if (!parts[k].is_number || parts[k].number < 0 || parts[k].number > 10000) { snprintf(message, size, "2D object coordinates and sizes must be numbers from 0 to 10000."); good = 0; }
                    if (good && (parts[3].number < 1 || (op == OP_UIRECT2D && parts[4].number < 1))) { snprintf(message, size, "2D object dimensions must be positive."); good = 0; }
                    const char *color = parts[ins->count - 1].text;
                    int valid_color = good && value_is_text(&parts[ins->count - 1]) && color && strlen(color) == 7 && color[0] == '#';
                    for (size_t digit = 1; valid_color && digit < 7; digit++) if (!isxdigit((unsigned char)color[digit])) valid_color = 0;
                    if (good && !valid_color) { snprintf(message, size, "2D object color must use #RRGGBB."); good = 0; }
                    if (good && !grow_ui_ids(&ui_ids, &ui_id_types, &ui_id_callbacks, &ui_id_capacity, ui_id_count)) good = 0;
                    if (good) {
                        ui_ids[ui_id_count] = identifier->text;
                        ui_id_types[ui_id_count] = op;
                        ui_id_callbacks[ui_id_count++] = 0;
                        if (emulate_ui && !vk_emulator_add_widget(&emulator,
                                op == OP_UIRECT2D ? VK_EMULATOR_RECT : VK_EMULATOR_CIRCLE,
                                "", scene2d_x + (float)parts[1].number,
                                scene2d_y + (float)parts[2].number,
                                (float)parts[3].number,
                                op == OP_UIRECT2D ? (float)parts[4].number : (float)parts[3].number,
                                parts[ins->count - 1].text)) {
                            snprintf(message, size, "Could not add the 2D object to the emulator.");
                            good = 0;
                        }
                        if (good && emulate_ui &&
                                !vk_emulator_set_last_id(&emulator, identifier->text)) {
                            snprintf(message, size, "Could not assign the 2D object id.");
                            good = 0;
                        }
                        if (!good) {
                            free(ui_ids[--ui_id_count]);
                            for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
                            goto done;
                        }
                        identifier->text = NULL;
                    }
                } else {
                    Value *identifier = &parts[0];
                    size_t id = 0;
                    while (good && id < ui_id_count && (!value_is_text(identifier) || strcmp(ui_ids[id], identifier->text ? identifier->text : ""))) id++;
                    if (!good || id == ui_id_count || (ui_id_types[id] != OP_UIRECT2D && ui_id_types[id] != OP_UICIRCLE2D)) { snprintf(message, size, "2D motion instructions need an existing object id."); good = 0; }
                    if (good && op == OP_UIKEYMOVE2D && (!value_is_text(&parts[1]) || !parts[1].text || !parts[1].text[0] || strlen(parts[1].text) > 16)) { snprintf(message, size, "2D movement keys must be text of 1 to 16 characters."); good = 0; }
                    size_t start = op == OP_UIVELOCITY2D ? 1 : 2;
                    for (size_t k = start; k < ins->count && good; k++) if (!parts[k].is_number || parts[k].number < -10000 || parts[k].number > 10000) { snprintf(message, size, "2D movement values must be numbers from -10000 to 10000."); good = 0; }
                    if (good && op == OP_UIKEYMOVE2D) for (char *key = parts[1].text; *key; key++) *key = (char)tolower((unsigned char)*key);
                    if (good && emulate_ui && op == OP_UIVELOCITY2D &&
                            !vk_emulator_set_2d_velocity(&emulator,
                            identifier->text, (float)parts[1].number,
                            (float)parts[2].number)) {
                        snprintf(message, size, "Could not set 2D velocity for %s.",
                                identifier->text);
                        good = 0;
                    } else if (good && emulate_ui && op == OP_UIKEYMOVE2D &&
                            !vk_emulator_add_2d_keymove(&emulator,
                            identifier->text, parts[1].text,
                            (float)parts[2].number, (float)parts[3].number)) {
                        snprintf(message, size, "Could not add 2D key movement for %s.",
                                identifier->text);
                        good = 0;
                    }
                }
                for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
                if (!good) goto done;
            }
            ui_count++;
            last_ui_op = op;
            continue;
        }
        if (op == OP_UIFRAME2D || op == OP_UIFRAME3D) {
            int frame3d = op == OP_UIFRAME3D;
            if ((frame3d ? !has_scene3d || has_frame3d : !has_scene2d || has_frame2d)) {
                snprintf(message, size, frame3d ? "ui_frame3d needs a 3D scene and may be used once." : "ui_frame2d needs a 2D scene and may be used once."); goto done;
            }
            size_t end = index + 1;
            int end_opcode = frame3d ? OP_UIENDFRAME3D : OP_UIENDFRAME2D;
            while (end < count && code[end].opcode != end_opcode) end++;
            if (end == count) { snprintf(message, size, frame3d ? "ui_frame3d is missing ui_end_frame3d." : "ui_frame2d is missing ui_end_frame2d."); goto done; }
            for (size_t callback = index + 1; callback < end; callback++) {
                int callback_op = code[callback].opcode;
                int allowed = callback_op == OP_TEXT || callback_op == OP_SET || callback_op == OP_ADD || callback_op == OP_SUB ||
                    callback_op == OP_MUL || callback_op == OP_DIV || callback_op == OP_MOD || callback_op == OP_POW ||
                    callback_op == OP_MIN || callback_op == OP_MAX || callback_op == OP_CLAMP || callback_op == OP_EQ || callback_op == OP_NE ||
                    callback_op == OP_LT || callback_op == OP_LE || callback_op == OP_GT || callback_op == OP_GE ||
                    callback_op == OP_NOT || callback_op == OP_AND || callback_op == OP_OR || callback_op == OP_NEG ||
                    callback_op == OP_ABS || callback_op == OP_ROUND || callback_op == OP_FLOOR || callback_op == OP_CEIL ||
                    callback_op == OP_SQRT || callback_op == OP_SIN || callback_op == OP_COS || callback_op == OP_TAN ||
                    callback_op == OP_ASIN || callback_op == OP_ACOS || callback_op == OP_ATAN || callback_op == OP_LOG ||
                    callback_op == OP_LOG10 || callback_op == OP_EXP || callback_op == OP_SIGN || callback_op == OP_TRUNC ||
                    (callback_op >= OP_TRACK && callback_op <= OP_TRACKRESET) ||
                    callback_op == OP_LABEL || callback_op == OP_JUMP || callback_op == OP_IF || callback_op == OP_UNLESS ||
                    callback_op == OP_UIMOVE2D || callback_op == OP_UIFORCE2D || callback_op == OP_UISETVELOCITY2D ||
                    callback_op == OP_UIMOVE3D || callback_op == OP_UIFORCE3D || callback_op == OP_UISETVELOCITY3D || callback_op == OP_UIREMOVE3D;
                if (!allowed) { snprintf(message, size, frame3d ? "Frame callbacks allow variable, branch, and 3D action instructions only." : "Frame callbacks allow variable, branch, and 2D action instructions only."); goto done; }
                if (callback_op == OP_JUMP || callback_op == OP_IF ||
                        callback_op == OP_UNLESS) {
                    const char *target = code[callback].operands[
                            callback_op == OP_JUMP ? 0 : 1];
                    size_t label = index + 1;
                    while (label < end && (code[label].opcode != OP_LABEL ||
                            strcmp(code[label].operands[0], target)))
                        label++;
                    if (label == end) {
                        snprintf(message, size,
                                "Frame callback jumps must target labels in the callback.");
                        goto done;
                    }
                }
                if (callback_op == OP_UIMOVE2D || callback_op == OP_UIFORCE2D || callback_op == OP_UISETVELOCITY2D ||
                    callback_op == OP_UIMOVE3D || callback_op == OP_UIFORCE3D || callback_op == OP_UISETVELOCITY3D || callback_op == OP_UIREMOVE3D) {
                    int action3d = callback_op == OP_UIMOVE3D || callback_op == OP_UIFORCE3D || callback_op == OP_UISETVELOCITY3D || callback_op == OP_UIREMOVE3D;
                    if (action3d != frame3d) { snprintf(message, size, "Frame callback actions must match the scene dimension."); goto done; }
                    Value parts[4] = {{0}};
                    int good = 1;
                    size_t operand_count = callback_op == OP_UIREMOVE3D ? 1 : action3d ? 4 : 3;
                    for (size_t operand = 0; operand < operand_count && good; operand++) if (code[callback].operands[operand][0] != '$') good = resolve(code[callback].operands[operand], &variables, &parts[operand], message, size);
                    size_t object_id = 0;
                    while (good && object_id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[object_id], parts[0].text ? parts[0].text : ""))) object_id++;
                    int valid_type = code[callback].operands[0][0] == '$' || (object_id < ui_id_count && (action3d ? ((ui_id_types[object_id] >= OP_UIBOX3D && ui_id_types[object_id] <= OP_UIPLANE3D) || ui_id_types[object_id] == OP_UIMESH3D) : (ui_id_types[object_id] == OP_UIRECT2D || ui_id_types[object_id] == OP_UICIRCLE2D)));
                    if (!good || !valid_type) {
                        snprintf(message, size, action3d ? "3D callback action needs an existing 3D object id and numeric values." : "Frame callback action needs an existing 2D object id and numeric values.");
                        good = 0;
                    }
                    for (size_t operand = 1; operand < operand_count && good; operand++) if (code[callback].operands[operand][0] != '$' && !parts[operand].is_number) {
                        snprintf(message, size, action3d ? "3D callback action needs an existing 3D object id and numeric values." : "Frame callback action needs an existing 2D object id and numeric values.");
                        good = 0;
                    }
                    for (size_t operand = 0; operand < operand_count; operand++) value_clear(&parts[operand]);
                    if (!good) goto done;
                }
            }
            if (frame3d) has_frame3d = 1;
            else has_frame2d = 1;
            if (emulate_ui && frame_callback_start != SIZE_MAX) {
                snprintf(message, size, "The portable emulator supports one frame callback per window.");
                goto done;
            }
            if (emulate_ui) {
                frame_callback_start = index + 1;
                frame_callback_end = end;
                frame_callback_dimension = frame3d ? 3 : 2;
                vk_emulator_enable_frames(&emulator);
            }
            index = end;
            continue;
        }
        if (op == OP_UIENDFRAME2D || op == OP_UIENDFRAME3D) {
            if (frame_callback_running && index == frame_callback_end &&
                    op == (frame_callback_dimension == 3 ?
                            OP_UIENDFRAME3D : OP_UIENDFRAME2D)) {
                frame_callback_running = 0;
                frame_callback_steps = 0;
                index = active_halt_index - 1;
                continue;
            }
            snprintf(message, size, op == OP_UIENDFRAME2D ?
                    "ui_end_frame2d must close ui_frame2d." :
                    "ui_end_frame3d must close ui_frame3d.");
            goto done;
        }
        if (op >= OP_UIPHYSICS2D && op <= OP_UISETVELOCITY2D) {
            if (!has_scene2d) { snprintf(message, size, "Add ui_scene2d before 2D physics instructions."); goto done; }
            Value parts[3] = {{0}};
            int good = 1;
            for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
            if (op == OP_UIGRAVITY2D) {
                if (has_gravity2d || !good || !parts[0].is_number || !parts[1].is_number || fabs(parts[0].number) > 10000 || fabs(parts[1].number) > 10000) { snprintf(message, size, "ui_gravity2d needs one scene and numeric gravity values from -10000 to 10000."); good = 0; }
                has_gravity2d = good;
                if (good && emulate_ui && !vk_emulator_set_2d_gravity(&emulator,
                        (float)parts[0].number, (float)parts[1].number)) {
                    snprintf(message, size, "Could not set 2D scene gravity.");
                    good = 0;
                }
            } else if (op == OP_UIPHYSICS2D) {
                size_t id = 0;
                while (good && id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[id], parts[0].text ? parts[0].text : ""))) id++;
                if (!good || id == ui_id_count || (ui_id_types[id] != OP_UIRECT2D && ui_id_types[id] != OP_UICIRCLE2D) || !parts[1].is_number || parts[1].number < 0 || parts[1].number > 10000 || !parts[2].is_number || parts[2].number < 0 || parts[2].number > 1) {
                    snprintf(message, size, "ui_physics2d needs an object id, mass from 0 to 10000, and restitution from 0 to 1."); good = 0;
                }
                if (good && emulate_ui && !vk_emulator_set_2d_physics(&emulator,
                        parts[0].text, (float)parts[1].number,
                        (float)parts[2].number)) {
                    snprintf(message, size, "Could not set 2D physics for %s.",
                            parts[0].text);
                    good = 0;
                }
            } else if (frame_callback_running &&
                    (op == OP_UIMOVE2D || op == OP_UIFORCE2D ||
                    op == OP_UISETVELOCITY2D)) {
                if (!good || !value_is_text(&parts[0]) ||
                        !parts[0].text || !parts[0].text[0] ||
                        !parts[1].is_number || !parts[2].is_number) {
                    snprintf(message, size, "2D callback actions need an object id and numeric values.");
                    good = 0;
                } else if (emulate_ui) {
                    int applied = op == OP_UIMOVE2D ?
                            vk_emulator_move_2d(&emulator, parts[0].text,
                                    (float)parts[1].number,
                                    (float)parts[2].number) :
                            op == OP_UIFORCE2D ?
                            vk_emulator_apply_2d_force(&emulator, parts[0].text,
                                    (float)parts[1].number,
                                    (float)parts[2].number,
                                    current_frame_delta_time) :
                            vk_emulator_set_2d_velocity(&emulator, parts[0].text,
                                    (float)parts[1].number,
                                    (float)parts[2].number);
                    if (!applied) {
                        snprintf(message, size,
                                "Could not apply 2D callback action to %s.",
                                parts[0].text);
                        good = 0;
                    }
                }
            } else { snprintf(message, size, "2D callback actions must be inside ui_frame2d."); good = 0; }
            for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
            if (!good) goto done;
            if (!frame_callback_running) {
                ui_count++;
                last_ui_op = op;
            }
            continue;
        }
        if (op == OP_UIMESH3D) {
            if (!has_scene3d) { snprintf(message, size, "Add ui_scene3d before 3D physics instructions."); goto done; }
            Value parts[6] = {{0}};
            int good = 1;
            for (size_t part = 0; part < 6 && good; part++) good = resolve(ins->operands[part], &variables, &parts[part], message, size);
            const char *color = parts[5].text;
            int valid_color = good && value_is_text(&parts[5]) && color && strlen(color) == 7 && color[0] == '#';
            for (size_t digit = 1; valid_color && digit < 7; digit++) if (!isxdigit((unsigned char)color[digit])) valid_color = 0;
            if (good && (!value_is_text(&parts[0]) || !parts[0].text || !parts[0].text[0] || !valid_color)) { snprintf(message, size, "ui_mesh3d needs a model path and #RRGGBB color."); good = 0; }
            for (size_t part = 1; part <= 4 && good; part++) if (!parts[part].is_number || fabs(parts[part].number) > 10000 || (part == 4 && parts[part].number <= 0)) { snprintf(message, size, "ui_mesh3d needs numeric coordinates and a positive scale up to 10000."); good = 0; }
            if (good && emulate_ui) {
                char mesh_error[512] = {0};
                if (!vk_emulator_add_3d_mesh(&emulator, parts[0].text,
                        (float)parts[1].number, (float)parts[2].number,
                        (float)parts[3].number, (float)parts[4].number,
                        parts[5].text, mesh_error, sizeof(mesh_error))) {
                    snprintf(message, size, "%s", mesh_error[0] ?
                            mesh_error : "Could not import 3D model.");
                    good = 0;
                }
            }
            for (size_t part = 0; part < 6; part++) value_clear(&parts[part]);
            if (!good) goto done;
            ui_count++;
            last_ui_op = op;
            continue;
        }
        if ((op >= OP_UIPHYSICS3D && op <= OP_UIVELOCITY3D) || (op >= OP_UIKEYMOVE3D && op <= OP_UIANIMATE3D)) {
            if (!has_scene3d) { snprintf(message, size, "Add ui_scene3d before 3D physics instructions."); goto done; }
            Value parts[5] = {{0}};
            int good = 1;
            for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
            if (frame_callback_running &&
                    (op == OP_UIMOVE3D || op == OP_UIFORCE3D ||
                    op == OP_UISETVELOCITY3D)) {
                if (!good || !value_is_text(&parts[0]) || !parts[0].text ||
                        !parts[0].text[0] || !parts[1].is_number ||
                        !parts[2].is_number || !parts[3].is_number) {
                    snprintf(message, size,
                            "3D callback actions need an object id and numeric values.");
                    good = 0;
                } else if (emulate_ui) {
                    int applied = op == OP_UIMOVE3D ?
                            vk_emulator_move_3d(&emulator, parts[0].text,
                                    (float)parts[1].number,
                                    (float)parts[2].number,
                                    (float)parts[3].number) :
                            op == OP_UIFORCE3D ?
                            vk_emulator_apply_3d_force(&emulator,
                                    parts[0].text, (float)parts[1].number,
                                    (float)parts[2].number,
                                    (float)parts[3].number,
                                    current_frame_delta_time) :
                            vk_emulator_set_3d_velocity(&emulator,
                                    parts[0].text, (float)parts[1].number,
                                    (float)parts[2].number,
                                    (float)parts[3].number);
                    if (!applied) {
                        snprintf(message, size,
                                "Could not apply 3D callback action to %s.",
                                parts[0].text);
                        good = 0;
                    }
                }
            } else if (op == OP_UIGRAVITY3D) {
                if (has_gravity3d || !good || !parts[0].is_number || !parts[1].is_number || !parts[2].is_number || fabs(parts[0].number) > 10000 || fabs(parts[1].number) > 10000 || fabs(parts[2].number) > 10000) {
                    snprintf(message, size, "ui_gravity3d needs one scene and numeric gravity values from -10000 to 10000."); good = 0;
                }
                has_gravity3d = good;
                if (good && emulate_ui && !vk_emulator_set_3d_gravity(&emulator,
                        (float)parts[0].number, (float)parts[1].number,
                        (float)parts[2].number)) {
                    snprintf(message, size, "Could not set 3D scene gravity.");
                    good = 0;
                }
            } else if (op == OP_UIVOXEL3D || op == OP_UIVOXELCONTROLS3D) {
                size_t numeric_count = op == OP_UIVOXEL3D ? 3 : 1;
                int valid = good;
                for (size_t component = 0; component < numeric_count && valid; component++) {
                    valid = parts[component].is_number && fabs(parts[component].number) <= 10000;
                    if (op == OP_UIVOXEL3D && valid) valid = floor(parts[component].number) == parts[component].number;
                }
                if (op == OP_UIVOXELCONTROLS3D && valid) valid = parts[0].number >= 0 && parts[0].number <= 10;
                const char *color = parts[ins->count - 1].text;
                valid = valid && value_is_text(&parts[ins->count - 1]) && color && strlen(color) == 7 && color[0] == '#';
                for (size_t digit = 1; valid && digit < 7; digit++) if (!isxdigit((unsigned char)color[digit])) valid = 0;
                if (!valid) { snprintf(message, size, op == OP_UIVOXEL3D ? "ui_voxel3d needs integer coordinates and a #RRGGBB color." : "ui_voxel_controls3d needs a step from 0 to 10 and a #RRGGBB color."); good = 0; }
                if (good && emulate_ui) {
                    int applied = op == OP_UIVOXEL3D ?
                            vk_emulator_add_3d_voxel(&emulator,
                                    (float)parts[0].number,
                                    (float)parts[1].number,
                                    (float)parts[2].number,
                                    parts[3].text) :
                            vk_emulator_set_3d_voxel_controls(&emulator,
                                    (float)parts[0].number, parts[1].text);
                    if (!applied) {
                        snprintf(message, size, op == OP_UIVOXEL3D ?
                                "Could not add 3D voxel." :
                                "Could not set 3D voxel controls.");
                        good = 0;
                    }
                }
            } else if (op == OP_UIREMOVE3D) {
                size_t id = 0;
                while (good && id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[id], parts[0].text ? parts[0].text : ""))) id++;
                if (!good || id == ui_id_count || !((ui_id_types[id] >= OP_UIBOX3D && ui_id_types[id] <= OP_UIPLANE3D) || ui_id_types[id] == OP_UIMESH3D)) { snprintf(message, size, "ui_remove3d needs an existing 3D object id."); good = 0; }
                else if (emulate_ui && !vk_emulator_remove_3d(&emulator,
                        parts[0].text)) {
                    snprintf(message, size, "Could not remove 3D object %s.",
                            parts[0].text);
                    good = 0;
                }
            } else if (op == OP_UIFOLLOW3D) {
                size_t first = 0, target = 0;
                while (good && first < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[first], parts[0].text ? parts[0].text : ""))) first++;
                while (good && target < ui_id_count && (!value_is_text(&parts[1]) || strcmp(ui_ids[target], parts[1].text ? parts[1].text : ""))) target++;
                int valid_first = first < ui_id_count && ((ui_id_types[first] >= OP_UIBOX3D && ui_id_types[first] <= OP_UIPLANE3D) || ui_id_types[first] == OP_UIMESH3D);
                int valid_target = target < ui_id_count && ((ui_id_types[target] >= OP_UIBOX3D && ui_id_types[target] <= OP_UIPLANE3D) || ui_id_types[target] == OP_UIMESH3D);
                if (!good || !valid_first || !valid_target || first == target || !parts[2].is_number || parts[2].number < 0 || parts[2].number > 10000) { snprintf(message, size, "ui_follow3d needs two different 3D object ids and speed from 0 to 10000."); good = 0; }
                else if (emulate_ui && !vk_emulator_set_3d_follow(&emulator,
                        parts[0].text, parts[1].text,
                        (float)parts[2].number)) {
                    snprintf(message, size, "Could not set 3D follow behavior.");
                    good = 0;
                }
            } else if (op == OP_UIANIMATE3D) {
                size_t id = 0;
                while (good && id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[id], parts[0].text ? parts[0].text : ""))) id++;
                int valid = good && id < ui_id_count && ((ui_id_types[id] >= OP_UIBOX3D && ui_id_types[id] <= OP_UIPLANE3D) || ui_id_types[id] == OP_UIMESH3D);
                for (size_t component = 1; component <= 3 && valid; component++) valid = parts[component].is_number && fabs(parts[component].number) <= 10000;
                valid = valid && parts[4].is_number && parts[4].number >= 0.1 && parts[4].number <= 3600;
                if (!valid) { snprintf(message, size, "ui_animate3d needs a 3D object id, three offsets, and duration from 0.1 to 3600 seconds."); good = 0; }
                else if (emulate_ui && !vk_emulator_set_3d_animation(&emulator,
                        parts[0].text, (float)parts[1].number,
                        (float)parts[2].number, (float)parts[3].number,
                        (float)parts[4].number)) {
                    snprintf(message, size, "Could not animate 3D object %s.",
                            parts[0].text);
                    good = 0;
                }
            } else if (op == OP_UIKEYMOVE3D) {
                size_t id = 0;
                while (good && id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[id], parts[0].text ? parts[0].text : ""))) id++;
                int valid = good && id < ui_id_count && ((ui_id_types[id] >= OP_UIBOX3D && ui_id_types[id] <= OP_UIPLANE3D) || ui_id_types[id] == OP_UIMESH3D) && value_is_text(&parts[1]) && parts[1].text && parts[1].text[0] && strlen(parts[1].text) <= 16;
                for (size_t component = 2; component < 5 && valid; component++) valid = parts[component].is_number && fabs(parts[component].number) <= 10000;
                if (!valid) { snprintf(message, size, "ui_keymove3d needs a 3D object id, key, and three numeric movement values."); good = 0; }
                else if (emulate_ui) {
                    for (char *key = parts[1].text; *key; key++)
                        *key = (char)tolower((unsigned char)*key);
                    if (!vk_emulator_add_3d_keymove(&emulator, parts[0].text,
                            parts[1].text, (float)parts[2].number,
                            (float)parts[3].number,
                            (float)parts[4].number)) {
                        snprintf(message, size,
                                "Could not add 3D key movement for %s.",
                                parts[0].text);
                        good = 0;
                    }
                }
            } else if (op == OP_UIPHYSICS3D || op == OP_UIVELOCITY3D) {
                size_t id = 0;
                while (good && id < ui_id_count && (!value_is_text(&parts[0]) || strcmp(ui_ids[id], parts[0].text ? parts[0].text : ""))) id++;
                int valid_object = good && id < ui_id_count && ((ui_id_types[id] >= OP_UIBOX3D && ui_id_types[id] <= OP_UIPLANE3D) || ui_id_types[id] == OP_UIMESH3D);
                if (op == OP_UIVELOCITY3D) {
                    if (!valid_object || !parts[1].is_number || !parts[2].is_number || !parts[3].is_number || fabs(parts[1].number) > 10000 || fabs(parts[2].number) > 10000 || fabs(parts[3].number) > 10000) { snprintf(message, size, "ui_velocity3d needs a 3D object id and three numeric velocity components."); good = 0; }
                    else if (emulate_ui && !vk_emulator_set_3d_velocity(
                            &emulator, parts[0].text,
                            (float)parts[1].number,
                            (float)parts[2].number,
                            (float)parts[3].number)) {
                        snprintf(message, size,
                                "Could not set 3D velocity for %s.",
                                parts[0].text);
                        good = 0;
                    }
                } else if (!valid_object || !parts[1].is_number || parts[1].number < 0 || parts[1].number > 10000 || !parts[2].is_number || parts[2].number < 0 || parts[2].number > 1) {
                    snprintf(message, size, "ui_physics3d needs an object id, mass from 0 to 10000, and restitution from 0 to 1."); good = 0;
                } else if (emulate_ui && !vk_emulator_set_3d_physics(&emulator,
                        parts[0].text, (float)parts[1].number,
                        (float)parts[2].number)) {
                    snprintf(message, size,
                            "Could not set 3D physics for %s.", parts[0].text);
                    good = 0;
                }
            } else { snprintf(message, size, "3D callback actions must be inside ui_frame3d."); good = 0; }
            for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
            if (!good) goto done;
            if (!frame_callback_running) {
                ui_count++;
                last_ui_op = op;
            }
            continue;
        }
        if (op == OP_UICOLOR) {
            if (ui_count == 0) { snprintf(message, size, "Create a window before setting a UI color."); goto done; }
            if (!resolve(ins->operands[0], &variables, &value, message, size)) goto done;
            int valid = value_is_text(&value) && value.text && strlen(value.text) == 7 && value.text[0] == '#';
            for (size_t digit = 1; valid && digit < 7; digit++) if (!isxdigit((unsigned char)value.text[digit])) valid = 0;
            if (valid) memcpy(pending_ui_color, value.text, 8);
            value_clear(&value);
            if (!valid) { snprintf(message, size, "ui_color expects a #RRGGBB color."); goto done; }
            continue;
        }
        if (op >= OP_UISHORTCUT && op <= OP_UIAUTOTURN) {
            if (ui_count == 0 && !(worker && (op == OP_UINOTE || op == OP_UISOUND))) {
                snprintf(message, size, "Create a window before adding an action.");
                goto done;
            }
            Value parts[4];
            memset(parts, 0, sizeof(parts));
            int good = 1;
            for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
            if (good && (op == OP_UISHORTCUT || op == OP_UIKEYNOTE)) {
                size_t n = !value_is_text(&parts[0]) || !parts[0].text ? 0 : strlen(parts[0].text);
                if (n < 1 || n > 40) { snprintf(message, size, "The shortcut key must be text of 1 to 40 characters."); good = 0; }
            }
            if (good && op == OP_UISHORTCUT && !value_is_text(&parts[1])) { snprintf(message, size, "The shortcut message must be text."); good = 0; }
            if (good && op == OP_UISOUND && (!value_is_text(&parts[0]) || !parts[0].text || !parts[0].text[0])) { snprintf(message, size, "The sound path must be nonempty text."); good = 0; }
            if (good && op == OP_UIKEYBOARD) {
                int named = value_is_text(&parts[0]) && parts[0].text && (!strcasecmp(parts[0].text, "piano") || !strcasecmp(parts[0].text, "guitar"));
                if (!named || !parts[1].is_number || parts[1].number < 0 || parts[1].number > 111 || floor(parts[1].number) != parts[1].number) { snprintf(message, size, "Use piano or guitar and a base MIDI note from 0 to 111."); good = 0; }
            }
            if (good && op == OP_UIAUTOTURN) {
                if (last_ui_op < OP_UILABEL || last_ui_op > OP_UIINPUT) { snprintf(message, size, "auto_turn must follow a UI control."); good = 0; }
                else if (!parts[0].is_number || parts[0].number < 0.1 || parts[0].number > 3600) { snprintf(message, size, "auto_turn duration must be from 0.1 to 3600 seconds."); good = 0; }
            }
            if (good && (op == OP_UINOTE || op == OP_UIKEYNOTE)) {
                size_t s = op == OP_UIKEYNOTE ? 1 : 0;
                int named = value_is_text(&parts[s]) && parts[s].text && (!strcasecmp(parts[s].text, "piano") || !strcasecmp(parts[s].text, "guitar"));
                if (!named || !parts[s + 1].is_number || parts[s + 1].number < 0 || parts[s + 1].number > 127 || floor(parts[s + 1].number) != parts[s + 1].number ||
                        !parts[s + 2].is_number || parts[s + 2].number < 0.05 || parts[s + 2].number > 10) { snprintf(message, size, "Use piano or guitar, MIDI note 0 to 127, and duration 0.05 to 10 seconds."); good = 0; }
            }
            if (good && (emulate_ui || worker) && op == OP_UISOUND &&
                    !vk_emulator_queue_sound(parts[0].text)) {
                snprintf(message, size, "Could not queue sound playback.");
                good = 0;
            }
            if (good && emulate_ui && op == OP_UIAUTOTURN)
                good = vk_emulator_set_last_auto_turn(&emulator, (float)parts[0].number);
            if (good && (emulate_ui || worker) && op == OP_UINOTE &&
                    !vk_emulator_queue_tone(440.0f * powf(2.0f, ((float)parts[1].number - 69.0f) / 12.0f),
                            (float)parts[2].number)) {
                snprintf(message, size, "Could not queue note playback.");
                good = 0;
            }
            if (good && emulate_ui && op == OP_UISHORTCUT)
                good = vk_emulator_set_key_shortcut(&emulator, parts[0].text, parts[1].text);
            if (good && emulate_ui && op == OP_UIKEYNOTE)
                good = vk_emulator_set_key_note(&emulator, parts[0].text, (int)parts[2].number, (float)parts[3].number);
            if (good && emulate_ui && op == OP_UIKEYBOARD) {
                const char *keys = "awsedftgyhujkolp;";
                for (size_t key = 0; keys[key] && good; key++) {
                    char name[] = {keys[key], '\0'};
                    good = vk_emulator_set_key_note(&emulator, name, (int)parts[1].number + (int)key, 0.4f);
                }
            }
            if (!good && !message[0]) snprintf(message, size, "Could not register the UI action.");
            for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
            if (!good) goto done;
            ui_count++; last_ui_op = op;
            continue;
        }
        if (op >= OP_WINDOW && op <= OP_UIINPUT) {
            /* The portable interpreter validates UI geometry before recording it. */
            if ((op == OP_WINDOW && ui_count != 0) || (op != OP_WINDOW && ui_count == 0)) { snprintf(message, size, "A UI must start with exactly one window instruction."); goto done; }
            size_t numeric_end = op == OP_UIBUTTON ? ins->count - 1 : ins->count;
            Value parts[6];
            memset(parts, 0, sizeof(parts));
            int good = 1;
            for (size_t k = 0; k < ins->count && good; k++) good = resolve(ins->operands[k], &variables, &parts[k], message, size);
            for (size_t k = 1; k < numeric_end && good; k++) {
                if (!parts[k].is_number || parts[k].number < 0 || parts[k].number > 10000) { snprintf(message, size, "UI positions and sizes must be numbers from 0 to 10000."); good = 0; }
            }
            size_t size_start = op == OP_WINDOW ? 1 : 3;
            if (good && (parts[size_start].number < 1 || parts[size_start + 1].number < 1)) { snprintf(message, size, "UI widths and heights must be positive."); good = 0; }
            if (good && emulate_ui) {
                if (op == OP_WINDOW) {
                    good = value_is_text(&parts[0]) && parts[0].text &&
                        vk_emulator_set_window(&emulator, parts[0].text,
                                (int)parts[1].number, (int)parts[2].number);
                } else {
                    VkEmulatorKind kind = op == OP_UILABEL ? VK_EMULATOR_LABEL :
                        op == OP_UIBUTTON ? VK_EMULATOR_BUTTON : VK_EMULATOR_INPUT;
                    good = value_is_text(&parts[0]) && parts[0].text &&
                        vk_emulator_add_widget(&emulator, kind, parts[0].text,
                                (float)parts[1].number, (float)parts[2].number,
                                (float)parts[3].number, (float)parts[4].number,
                                pending_ui_color[0] ? pending_ui_color : NULL);
                    if (good && op == OP_UIBUTTON) {
                        char *button_message = value_text(&parts[5]);
                        good = button_message && vk_emulator_set_last_button_message(&emulator, button_message);
                        free(button_message);
                    }
                    pending_ui_color[0] = 0;
                }
                if (!good && !message[0]) snprintf(message, size, "Could not create a UI element.");
            }
            for (size_t k = 0; k < ins->count; k++) value_clear(&parts[k]);
            if (!good) goto done;
            ui_count++; last_ui_op = op;
            continue;
        }
        if (op == OP_OUT) {
            if (!resolve(ins->operands[0], &variables, &value, message, size)) {
                value_clear(&value);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            char *line = value_text(&value); value_clear(&value);
            if (!line) goto done;
            int appended = buffer_append(output, line, strlen(line)) && buffer_append(output, "\n", 1);
            free(line);
            if (!appended) goto done;
            continue;
        }
        if (op == OP_TERMINALKEYWORDS || op == OP_TERMINALECHO || op == OP_TERMINALRUN) {
            char *line = NULL;
            if (op == OP_TERMINALKEYWORDS) {
                const char *listing = "terminal_run help|date|pwd; terminal_echo value; terminal_keywords";
                line = copy_text(listing, strlen(listing));
            }
            else if (op == OP_TERMINALECHO) {
                if (!resolve(ins->operands[0], &variables, &value, message, size)) goto done;
                line = value_text(&value);
                value_clear(&value);
            } else {
                if (!resolve(ins->operands[0], &variables, &value, message, size)) goto done;
                if (!value_is_text(&value) || !value.text) { value_clear(&value); snprintf(message, size, "terminal_run requires a text keyword. Use help, date, or pwd."); goto done; }
                if (!strcasecmp(value.text, "help")) {
                    const char *help = "Available terminal_run keywords: date, help, pwd. Use terminal_echo to print text.";
                    line = copy_text(help, strlen(help));
                }
                else if (!strcasecmp(value.text, "date")) {
                    time_t now = time(NULL);
                    struct tm utc;
#ifdef _WIN32
                    if (gmtime_s(&utc, &now) != 0) { value_clear(&value); snprintf(message, size, "Could not read the current date."); goto done; }
#else
                    if (!gmtime_r(&now, &utc)) { value_clear(&value); snprintf(message, size, "Could not read the current date."); goto done; }
#endif
                    char date[16];
                    if (!strftime(date, sizeof(date), "%Y-%m-%d", &utc)) { value_clear(&value); snprintf(message, size, "Could not format the current date."); goto done; }
                    line = copy_text(date, strlen(date));
                } else if (!strcasecmp(value.text, "pwd")) {
                    char path[4096];
                    if (!getcwd(path, sizeof(path))) { value_clear(&value); snprintf(message, size, "Could not read working directory."); goto done; }
                    line = copy_text(path, strlen(path));
                } else { value_clear(&value); snprintf(message, size, "Unsupported terminal keyword. Use help, date, or pwd."); goto done; }
                value_clear(&value);
            }
            int appended = line && buffer_append(output, line, strlen(line)) && buffer_append(output, "\n", 1);
            free(line);
            if (!appended) goto done;
            continue;
        }
        if (op == OP_CITE) {
            Value fields[4] = {{0}};
            int good = 1;
            for (size_t field = 0; field < 4 && good; field++) good = resolve(ins->operands[field], &variables, &fields[field], message, size);
            if (good && (!value_is_text(&fields[0]) || !fields[0].text || !fields[0].text[0] ||
                         !value_is_text(&fields[1]) || !fields[1].text || !fields[1].text[0] ||
                         (!fields[2].is_number && (!value_is_text(&fields[2]) || !fields[2].text || !fields[2].text[0])) ||
                         !value_is_text(&fields[3]) || !fields[3].text || !fields[3].text[0])) {
                snprintf(message, size, "cite expects nonempty author, title, year, and URL fields.");
                good = 0;
            }
            char *author = good ? value_text(&fields[0]) : NULL;
            char *title = good ? value_text(&fields[1]) : NULL;
            char *year = good ? value_text(&fields[2]) : NULL;
            char *url = good ? value_text(&fields[3]) : NULL;
            if (good && (!author || !title || !year || !url)) good = 0;
            char *line = NULL;
            if (good) {
                size_t length = strlen(author) + strlen(year) + strlen(title) + strlen(url) + 10;
                line = malloc(length);
                if (line) snprintf(line, length, "%s. (%s). %s. %s", author, year, title, url);
            }
            free(author); free(title); free(year); free(url);
            for (size_t field = 0; field < 4; field++) value_clear(&fields[field]);
            if (!good) goto done;
            int appended = line && buffer_append(output, line, strlen(line)) && buffer_append(output, "\n", 1);
            free(line);
            if (!appended) goto done;
            continue;
        }
        if (op == OP_CODECLIST) {
            const char *listing = vkc_format_list();
            if (!buffer_append(output, listing, strlen(listing)) || !buffer_append(output, "\n", 1)) goto done;
            continue;
        }
        if (op == OP_AICLEAR) { vk_ai_clear(&ai_context); continue; }
        if (op == OP_AICONFIGURE || op == OP_TRAIN) {
            Value first = {0}, second = {0};
            int good = resolve(ins->operands[0], &variables, &first, message, size) &&
                       resolve(ins->operands[1], &variables, &second, message, size);
            if (good && (!value_is_text(&first) || !value_is_text(&second) || !first.text || !second.text)) {
                snprintf(message, size, "AI command operands must be text.");
                good = 0;
            }
            if (good && op == OP_TRAIN && !strcmp(first.text, "synthetic")) {
                VKAIContext generated; vk_ai_init(&generated);
                for (unsigned index = 0; index < 3 && good; index++) {
                    char source[256]; Buffer training = {0};
                    good = vk_ai_synthetic_source(second.text, index, source, sizeof(source), message, size);
                    if (good) good = vk_compile_source(source, strlen(source), &training, message, size);
                    char *tree = good ? vk_ai_code_tree(training.data, training.size, source, message, size) : NULL;
                    if (good) good = tree && vk_ai_add_text(&generated, "synthetic", tree, message, size);
                    free(tree); free(training.data);
                }
                if (good) good = vk_ai_add_text(&ai_context, "synthetic", generated.knowledge, message, size);
                vk_ai_destroy(&generated);
            } else if (good && op == OP_TRAIN && (!strcmp(first.text, "code") || (!strcmp(first.text, "file") && strlen(second.text) >= 3 && !strcmp(second.text + strlen(second.text) - 3, ".vk")))) {
                char *file_source = !strcmp(first.text, "file") ? vk_ai_read_file(second.text, message, size) : NULL;
                if (!strcmp(first.text, "file") && !file_source) good = 0;
                const char *source = file_source ? file_source : second.text;
                Buffer training = {0};
                if (good && !vk_compile_source(source, strlen(source), &training, message, size)) { snprintf(message, size, "Training code failed syntax checking."); good = 0; }
                char *tree = good ? vk_ai_code_tree(training.data, training.size, source, message, size) : NULL;
                if (good) good = tree && vk_ai_add_text(&ai_context, "code", tree, message, size);
                free(tree); free(training.data); free(file_source);
            } else if (good) good = op == OP_AICONFIGURE
                ? vk_ai_configure(&ai_context, first.text, second.text, message, size)
                : vk_ai_train(&ai_context, first.text, second.text, message, size);
            value_clear(&first); value_clear(&second);
            if (!good) goto done;
            continue;
        }
        if (op == OP_SAVE || op == OP_LOAD) {
            Value path = {0};
            int good = resolve(ins->operands[0], &variables, &path, message, size);
            if (good && !value_is_text(&path)) {
                snprintf(message, size, "Game save paths must be text.");
                good = 0;
            }
            if (good) good = op == OP_SAVE
                ? save_game_state(&variables, path.text, message, size)
                : load_game_state(&variables, path.text, message, size);
            value_clear(&path);
            if (!good && !unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                    &scope_depth, &scope_capacity, &variables, message, size, &index)) goto done;
            continue;
        }
        if (op >= OP_TRACK && op <= OP_TRACKRESET) {
            Value tracked = {0};
            int good = ins->count > 1 ? resolve(ins->operands[1], &variables, &tracked, message, size) : 1;
            if (good) good = apply_tracker(op, &variables, ins->operands[0], &tracked, message, size);
            value_clear(&tracked);
            if (!good) goto done;
            continue;
        }
        if ((op >= OP_LIST && op <= OP_LISTSLICE) || (op >= OP_MAP && op <= OP_MAPHAS)) {
            if (!run_collection_instruction(op, ins, &variables, message, size) &&
                    !unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                            &scope_depth, &scope_capacity, &variables, message, size, &index)) goto done;
            continue;
        }
        const char *name = ins->operands[0];
        if (!valid_name(name)) { snprintf(message, size, "Invalid variable name."); goto done; }
        Variable *original = find_variable(&variables, name);
        if (ins->count > 1 && !resolve(ins->operands[1], &variables, &value, message, size)) {
            value_clear(&value);
            if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                 &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
            goto done;
        }
        if (op == OP_TEXT) { char *t = value_text(&value); value_clear(&value); if (!t) goto done; Value stored = {0, 0, t, 0, 0}; if (!assign(&variables, name, &stored)) goto done; continue; }
        if (op == OP_SET) { if (!assign(&variables, name, &value)) { value_clear(&value); goto done; } continue; }
        if (op == OP_FORMAT) {
            if (!value_is_text(&value)) {
                value_clear(&value);
                snprintf(message, size, "format template must be text.");
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            char *formatted = format_template(value.text ? value.text : "", &variables, message, size);
            value_clear(&value);
            if (!formatted) {
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            Value stored = {0, 0, formatted, 0, 0};
            if (!assign(&variables, name, &stored)) { value_clear(&stored); goto done; }
            continue;
        }
        if (op == OP_AIASK) {
            if (!value_is_text(&value) || !value.text) { value_clear(&value); snprintf(message, size, "ai_ask requires a text question."); goto done; }
            char *answer = vk_ai_ask(&ai_context, value.text, message, size);
            value_clear(&value);
            if (!answer) goto done;
            Value stored = {0, 0, answer, 0, 0};
            if (!assign(&variables, name, &stored)) { value_clear(&stored); goto done; }
            continue;
        }
        if (!original) {
            snprintf(message, size, "Unknown variable $%s.", name);
            value_clear(&value);
            if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                 &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
            goto done;
        }
        if (op == OP_CLAMP) {
            Value maximum = {0};
            int good = resolve(ins->operands[2], &variables, &maximum, message, size);
            if (good && (!variable_value(original)->is_number || !value.is_number || !maximum.is_number)) {
                snprintf(message, size, "Numeric operation requires numbers.");
                good = 0;
            } else if (good && value.number > maximum.number) {
                snprintf(message, size, "clamp requires minimum not greater than maximum.");
                good = 0;
            }
            if (!good) {
                value_clear(&value); value_clear(&maximum);
                if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
                goto done;
            }
            Value bounded = {1, fmax(value.number, fmin(variable_value(original)->number, maximum.number)), NULL, 0, 0};
            value_clear(&value); value_clear(&maximum);
            if (!assign(&variables, name, &bounded)) goto done;
            continue;
        }
        Value result = {0};
        int handled = 1;
        Value *original_value = variable_value(original);
        char *original_text = value_text(original_value), *operand_text = ins->count > 1 ? value_text(&value) : NULL;
        if (!original_text || (ins->count > 1 && !operand_text)) { free(original_text); free(operand_text); value_clear(&value); goto done; }
        if (op == OP_ISNUM) { result.is_number = 1; result.number = original_value->is_number; }
        else if (op == OP_ISTEXT) { result.is_number = 1; result.number = value_is_text(original_value); }
        else if (op == OP_ISLIST) { result.is_number = 1; result.number = original_value->is_list; }
        else if (op == OP_ISMAP) { result.is_number = 1; result.number = original_value->is_map; }
        else if (op == OP_EMPTY) {
            result.is_number = 1;
            if (original_value->is_list || original_value->is_map) {
                int count = collection_size(original_value);
                if (count < 0) {
                    snprintf(message, size, "Could not read collection value.");
                    free(original_text); free(operand_text); value_clear(&value); goto done;
                }
                result.number = count == 0;
            } else result.number = original_text[0] == '\0';
        }
        else if (op == OP_CONCAT) {
            Buffer joined = {0};
            int good = buffer_append(&joined, original_text, strlen(original_text));
            for (size_t operand = 1; operand < ins->count && good; operand++) {
                Value piece = {0};
                const char *piece_text = operand_text;
                char *owned_text = NULL;
                if (operand > 1) {
                    if (!resolve(ins->operands[operand], &variables, &piece, message, size)) {
                        good = 0;
                    } else {
                        owned_text = value_text(&piece);
                        piece_text = owned_text;
                        if (!piece_text) good = 0;
                    }
                }
                if (good) good = buffer_append(&joined, piece_text, strlen(piece_text));
                free(owned_text);
                value_clear(&piece);
            }
            if (good) good = buffer_append(&joined, "", 1);
            if (good) result.text = (char *)joined.data;
            else free(joined.data);
        }
        else if (op == OP_UPPER || op == OP_LOWER) result.text = case_convert(original_text, op == OP_UPPER);
        else if (op == OP_LENGTH) {
            result.is_number = 1;
            if (original_value->is_list || original_value->is_map) {
                int count = collection_size(original_value);
                if (count < 0) {
                    snprintf(message, size, "Could not read collection value.");
                    free(original_text); free(operand_text); value_clear(&value); goto done;
                }
                result.number = (double)count;
            } else result.number = (double)utf16_length(original_text);
        }
        else if (op == OP_TRIM) {
            const char *s = original_text; const char *e = s + strlen(s);
            while (s < e && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\v' || *s == '\f')) s++;
            while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r' || e[-1] == '\v' || e[-1] == '\f')) e--;
            result.text = copy_text(s, (size_t)(e - s));
        }
        else if (op == OP_CONTAINS) {
            result.is_number = 1;
            if (original_value->is_list) {
                cJSON *array = parse_collection(original_value, 0);
                cJSON *needle = value_to_json(&value);
                if (!array || !needle) {
                    cJSON_Delete(array); cJSON_Delete(needle);
                    snprintf(message, size, "Could not inspect list value.");
                    free(original_text); free(operand_text); value_clear(&value); goto done;
                }
                result.number = 0;
                for (const cJSON *item = array ? array->child : NULL; item; item = item->next)
                    if (needle && cJSON_Compare(item, needle, 1)) { result.number = 1; break; }
                cJSON_Delete(array); cJSON_Delete(needle);
            } else if (original_value->is_map) {
                cJSON *map = parse_collection(original_value, 1);
                if (!map) {
                    snprintf(message, size, "Could not inspect map value.");
                    free(original_text); free(operand_text); value_clear(&value); goto done;
                }
                result.number = value_is_text(&value) && value.text && map && cJSON_GetObjectItemCaseSensitive(map, value.text) != NULL;
                cJSON_Delete(map);
            } else result.number = operand_text[0] && strstr(original_text, operand_text) != NULL;
        }
        else if (op == OP_ENCODE || op == OP_DECODE) {
            vkc_buf transformed = {0};
            if (!vkc_transform(op == OP_ENCODE, operand_text, (const uint8_t *)original_text, strlen(original_text), 1, &transformed, message, size)) { free(original_text); free(operand_text); value_clear(&value); goto done; }
            result.text = malloc(transformed.n + 1);
            if (result.text) { memcpy(result.text, transformed.p, transformed.n); result.text[transformed.n] = '\0'; }
            free(transformed.p);
        }
        else if (op == OP_STARTS) { size_t n = strlen(operand_text); result.is_number = 1; result.number = n && !strncmp(original_text, operand_text, n); }
        else if (op == OP_ENDS) { size_t n = strlen(operand_text), m = strlen(original_text); result.is_number = 1; result.number = n && n <= m && !strcmp(original_text + m - n, operand_text); }
        else if (op == OP_REPLACE) {
            if (!resolve(ins->operands[2], &variables, &replacement, message, size)) { free(original_text); free(operand_text); value_clear(&value); goto done; }
            char *with = value_text(&replacement); value_clear(&replacement);
            if (!operand_text[0]) { snprintf(message, size, "replace requires a non-empty search string."); free(with); free(original_text); free(operand_text); value_clear(&value); goto done; }
            size_t find = strlen(operand_text), with_length = strlen(with), matches = 0;
            for (const char *p = original_text; (p = strstr(p, operand_text)); p += find) matches++;
            result.text = malloc(strlen(original_text) + matches * (with_length > find ? with_length - find : 0) + 1);
            if (result.text) {
                char *out = result.text; const char *p = original_text, *hit;
                while ((hit = strstr(p, operand_text))) { memcpy(out, p, (size_t)(hit - p)); out += hit - p; memcpy(out, with, with_length); out += with_length; p = hit + find; }
                strcpy(out, p);
            }
            free(with);
        }
        else if (op == OP_EQ || op == OP_NE) {
            int same = original_value->closure || value.closure ? original_value->closure && original_value->closure == value.closure :
                original_value->task || value.task ? original_value->task && original_value->task == value.task :
                original_value->is_number == value.is_number && original_value->is_list == value.is_list &&
                original_value->is_map == value.is_map &&
                (value.is_number ? original_value->number == value.number : !strcmp(original_text, operand_text));
            result.is_number = 1; result.number = (op == OP_EQ) == same;
        }
        else handled = 0;
        free(original_text); free(operand_text);
        if (handled) {
            value_clear(&value);
            if (!result.is_number && !result.text) goto done;
            if (!assign(&variables, name, &result)) { value_clear(&result); goto done; }
            continue;
        }
        if (!original_value->is_number || (ins->count > 1 && !value.is_number)) {
            snprintf(message, size, "Numeric operation requires numbers.");
            value_clear(&value);
            if (unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                 &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
            goto done;
        }
        double left = original_value->number, right = value.number, answer = 0;
        value_clear(&value);
        VkNumericStatus numeric_status = vk_numeric_eval(op, left, right, &answer);
        if (numeric_status != VK_NUMERIC_OK) {
            const char *description = numeric_status == VK_NUMERIC_DIVISION_BY_ZERO ? "Division by zero." :
                numeric_status == VK_NUMERIC_NONFINITE ? "The result is not a finite number." : "Invalid instruction.";
            snprintf(message, size, "%s", description);
            if (numeric_status != VK_NUMERIC_INVALID_OPCODE &&
                    unwind_try_error(try_handlers, &try_handler_count, frames, &frame_count, &scope_stack,
                                     &scope_depth, &scope_capacity, &variables, message, size, &index)) continue;
            goto done;
        }
        Value stored = {1, answer, NULL, 0, 0};
        if (!assign(&variables, name, &stored)) goto done;
    }
    ok = 1;
done:
    *ui_total = ui_count;
    vk_emulator_destroy(&emulator);
    vk_ai_destroy(&ai_context);
    vk_game_socket_close(network_socket);
    for (size_t client = 0; client < network_client_count; client++) vk_game_socket_close(network_clients[client]);
#ifdef _WIN32
    if (socket_started) WSACleanup();
#endif
    if (!ok && !message[0]) snprintf(message, size, "Out of memory.");
    for (size_t id = 0; id < ui_id_count; id++) free(ui_ids[id]);
    free(ui_ids);
    free(ui_id_types);
    free(ui_id_callbacks);
    variables_clear(&variables);
    clear_scope_stack(scope_stack, scope_depth);
    for (size_t frame = 0; frame < frame_count; frame++) {
        variables_clear(&frames[frame].caller_variables);
        clear_scope_stack(frames[frame].caller_scope_stack, frames[frame].caller_scope_depth);
        free(frames[frame].result_name);
    }
    free(frames);
    for (size_t handler = 0; handler < try_handler_count; handler++) free(try_handlers[handler].error_name);
    free(try_handlers);
    ParallelTask *ordered_tasks = NULL;
    while (task_arena.tasks) {
        ParallelTask *task = task_arena.tasks;
        task_arena.tasks = task->next;
        task->next = ordered_tasks;
        ordered_tasks = task;
    }
    while (ordered_tasks) {
        ParallelTask *task = ordered_tasks;
        ordered_tasks = task->next;
        int was_waited = task->waited;
        finish_task(task);
        if (!worker && emulate_ui) vk_emulator_flush_audio();
        if (!task->output_consumed && !buffer_append(output, task->output.data, task->output.size) && ok) {
            snprintf(message, size, "Out of memory collecting task output.");
            ok = 0;
        }
        if (!was_waited && !task->success && ok) {
            snprintf(message, size, "Unawaited task failed: %s", task->error);
            ok = 0;
        }
        free_task(task);
    }
    closure_arena_clear(&closure_arena);
    free(functions);
    vk_core_destroy(core);
    vk_free_instructions(code, count);
    return ok;
}

int vk_runtime_execute(const unsigned char *data, size_t length, Buffer *output,
        char *message, size_t size, size_t *ui_total, int emulate_ui) {
    if (!emulate_ui || !vk_emulator_available() || !message || !size ||
            !output || !ui_total || (!data && length) ||
            output->size > output->capacity ||
            (output->capacity && !output->data))
        return execute_runtime(data, length, output, message, size, ui_total,
                emulate_ui, NULL);

    static std::mutex ui_runtime_mutex;
    std::lock_guard<std::mutex> runtime_lock(ui_runtime_mutex);
    vk_emulator_host_start();

    std::atomic<int> completed(0);
    int success = 0;
    message[0] = '\0';
    std::thread runtime;
    try {
        runtime = std::thread([&]() {
            try {
                success = execute_runtime(data, length, output, message, size,
                        ui_total, 1, NULL);
            } catch (const std::exception &exception) {
                snprintf(message, size, "Runtime failed: %s", exception.what());
                success = 0;
            } catch (...) {
                snprintf(message, size, "Runtime failed with an unknown exception.");
                success = 0;
            }
            completed.store(1, std::memory_order_release);
        });
    } catch (const std::system_error &exception) {
        vk_emulator_host_stop();
        snprintf(message, size, "Could not start the UI runtime thread: %s",
                exception.what());
        return 0;
    } catch (const std::bad_alloc &) {
        vk_emulator_host_stop();
        snprintf(message, size, "Could not allocate the UI runtime thread.");
        return 0;
    }

    while (!completed.load(std::memory_order_acquire)) {
        vk_emulator_host_pump(16);
        vk_emulator_flush_audio();
    }
    runtime.join();
    vk_emulator_host_pump(0);
    vk_emulator_flush_audio();
    vk_emulator_host_stop();
    return success;
}
