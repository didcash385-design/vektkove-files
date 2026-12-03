#ifndef _WIN32
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#endif
#include "vkmodules.h"
#include "vkblocks.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"

#ifdef _WIN32
#include <direct.h>
#define VK_PATH_MAX 32768
#define vk_realpath(path, resolved) _fullpath(resolved, path, VK_PATH_MAX)
#define strdup _strdup
#else
#include <limits.h>
#include <unistd.h>
#define vk_realpath(path, resolved) realpath(path, resolved)
#define VK_PATH_MAX PATH_MAX
#endif

#define VK_MODULE_MAX_FILES 4096
#define VK_MODULE_MAX_DEPTH 128
#define VK_MODULE_MAX_BYTES (64u * 1024u * 1024u)

typedef struct {
    VkModuleSource *result;
    char **visited;
    size_t visited_count;
    char **stack;
    size_t depth;
    char *error;
    size_t error_size;
} Expansion;

static int append_line(VkModuleSource *result, const char *text, size_t length,
        const char *path, size_t line) {
    if (result->length > VK_MODULE_MAX_BYTES - length - 1) return 0;
    char *source = realloc(result->source, result->length + length + 2);
    char **paths = realloc(result->paths, (result->line_count + 1) * sizeof(*paths));
    size_t *lines = realloc(result->lines, (result->line_count + 1) * sizeof(*lines));
    if (!source || !paths || !lines) {
        if (source) result->source = source;
        if (paths) result->paths = paths;
        if (lines) result->lines = lines;
        return 0;
    }
    result->source = source;
    result->paths = paths;
    result->lines = lines;
    memcpy(result->source + result->length, text, length);
    result->source[result->length + length] = '\n';
    result->source[result->length + length + 1] = '\0';
    result->length += length + 1;
    result->paths[result->line_count] = strdup(path);
    if (!result->paths[result->line_count]) return 0;
    result->lines[result->line_count++] = line;
    return 1;
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r';
}

static int imported_path(const char *line, size_t length, char **path, int *invalid) {
    size_t position = 0;
    *path = NULL;
    *invalid = 0;
    while (position < length && is_space(line[position])) position++;
    if (length - position < 6 || memcmp(line + position, "import", 6) ||
        (position + 6 < length && !is_space(line[position + 6]) && line[position + 6] != '"')) return 0;
    position += 6;
    while (position < length && is_space(line[position])) position++;
    if (position >= length || line[position] != '"') return 0;
    position++;
    size_t capacity = length - position + 1, used = 0;
    char *value = malloc(capacity);
    if (!value) { *invalid = 1; return 1; }
    int closed = 0;
    while (position < length) {
        char c = line[position++];
        if (c == '"') { closed = 1; break; }
        if (c == '\\' && position < length && (line[position] == '\\' || line[position] == '"'))
            c = line[position++];
        value[used++] = c;
    }
    while (position < length && is_space(line[position])) position++;
    if (!closed || (position < length && line[position] != '#') || !used) {
        free(value);
        *invalid = 1;
        return 1;
    }
    value[used] = '\0';
    *path = value;
    return 1;
}

static int native_import(const char *line, size_t length, char **alias, char **library, int *invalid) {
    size_t position = 0;
    *alias = NULL;
    *library = NULL;
    *invalid = 0;
    while (position < length && is_space(line[position])) position++;
    if (length - position < 6 || memcmp(line + position, "import", 6) ||
        (position + 6 < length && !is_space(line[position + 6]))) return 0;
    position += 6;
    while (position < length && is_space(line[position])) position++;
    if (length - position < 6 || memcmp(line + position, "native", 6) ||
        (position + 6 < length && !is_space(line[position + 6]))) return 0;
    position += 6;
    while (position < length && is_space(line[position])) position++;
    size_t alias_start = position;
    while (position < length && ((line[position] >= 'a' && line[position] <= 'z') ||
            (line[position] >= 'A' && line[position] <= 'Z') ||
            (line[position] >= '0' && line[position] <= '9') || line[position] == '_')) position++;
    if (position == alias_start || (line[alias_start] >= '0' && line[alias_start] <= '9')) {
        *invalid = 1;
        return 1;
    }
    *alias = malloc(position - alias_start + 1);
    if (!*alias) { *invalid = 1; return 1; }
    memcpy(*alias, line + alias_start, position - alias_start);
    (*alias)[position - alias_start] = '\0';
    while (position < length && is_space(line[position])) position++;
    if (position >= length || line[position++] != '"') { *invalid = 1; return 1; }
    size_t capacity = length - position + 1, used = 0;
    *library = malloc(capacity);
    if (!*library) { *invalid = 1; return 1; }
    int closed = 0;
    while (position < length) {
        char character = line[position++];
        if (character == '"') { closed = 1; break; }
        if (character == '\\' && position < length &&
                (line[position] == '\\' || line[position] == '"')) character = line[position++];
        (*library)[used++] = character;
    }
    while (position < length && is_space(line[position])) position++;
    if (!closed || !used || (position < length && line[position] != '#')) *invalid = 1;
    if (*invalid) return 1;
    (*library)[used] = '\0';
    return 1;
}

static char *native_import_line(const char *alias, const char *path) {
    size_t alias_length = strlen(alias), path_length = strlen(path);
    if (path_length > (SIZE_MAX - alias_length - 32) / 2) return NULL;
    size_t length = alias_length + path_length * 2 + 32;
    if (length > VK_MODULE_MAX_BYTES) return NULL;
    char *line = malloc(length);
    if (!line) return NULL;
    size_t used = (size_t)snprintf(line, length, "import native %s \"", alias);
    for (const char *cursor = path; *cursor; cursor++) {
        if ((*cursor == '\\' || *cursor == '"') && used + 1 < length) line[used++] = '\\';
        if (used + 1 >= length) { free(line); return NULL; }
        line[used++] = *cursor;
    }
    if (used + 2 > length) { free(line); return NULL; }
    line[used++] = '"';
    line[used] = '\0';
    return line;
}

static char *canonical_path(const char *path) {
    char *resolved = malloc(VK_PATH_MAX);
    if (!resolved) return NULL;
    if (!vk_realpath(path, resolved)) { free(resolved); return NULL; }
    return resolved;
}

static char *relative_path(const char *importer, const char *name) {
    const char *slash = strrchr(importer, '/');
#ifdef _WIN32
    const char *backslash = strrchr(importer, '\\');
    if (!slash || (backslash && backslash > slash)) slash = backslash;
#endif
    size_t directory_length = slash ? (size_t)(slash - importer + 1) : 0;
    if (name[0] == '/' || (name[0] && name[1] == ':')) return strdup(name);
    size_t name_length = strlen(name);
    if (directory_length > SIZE_MAX - name_length - 1) return NULL;
    char *joined = malloc(directory_length + name_length + 1);
    if (!joined) return NULL;
    memcpy(joined, importer, directory_length);
    memcpy(joined + directory_length, name, name_length + 1);
    return joined;
}

static int expand_text(Expansion *expansion, const char *path, const char *source, size_t length,
        const size_t *line_map, size_t line_map_count);

static int expand_file(Expansion *expansion, const char *path, const char *source, size_t length) {
    char *flat = NULL;
    size_t flat_length = 0, *line_map = NULL, line_map_count = 0;
    char message[256];
    if (!vk_blocks_desugar(source, length, &flat, &flat_length, &line_map, &line_map_count, message, sizeof(message))) {
        snprintf(expansion->error, expansion->error_size, "%s:%zu: %s", path, line_map_count, message);
        return 0;
    }
    int ok = expand_text(expansion, path, flat, flat_length, line_map, line_map_count);
    free(flat);
    free(line_map);
    return ok;
}

static int expand_text(Expansion *expansion, const char *path, const char *source, size_t length,
        const size_t *line_map, size_t line_map_count) {
    char **grown_stack;
    if (expansion->depth >= VK_MODULE_MAX_DEPTH) {
        snprintf(expansion->error, expansion->error_size, "%s: import nesting exceeds %d files.",
                path, VK_MODULE_MAX_DEPTH);
        return 0;
    }
    grown_stack = realloc(expansion->stack, (expansion->depth + 1) * sizeof(*grown_stack));
    if (!grown_stack) {
        snprintf(expansion->error, expansion->error_size, "%s: out of memory while expanding imports.", path);
        return 0;
    }
    expansion->stack = grown_stack;
    expansion->stack[expansion->depth++] = (char *)path;
    size_t start = 0, line_index = 0, line_number = 1;
    while (start < length) {
        if (line_index < line_map_count) line_number = line_map[line_index];
        size_t end = start;
        while (end < length && source[end] != '\n' && source[end] != '\r') end++;
        char *alias = NULL, *library = NULL;
        int malformed_native = 0;
        int is_native_import = native_import(source + start, end - start, &alias, &library, &malformed_native);
        if (malformed_native) {
            snprintf(expansion->error, expansion->error_size, "%s:%zu: malformed native import; expected import native alias \"path\".",
                    path, line_number);
            free(alias);
            free(library);
            expansion->depth--;
            return 0;
        }
        if (is_native_import) {
            char *joined = relative_path(path, library);
            char *resolved = joined ? canonical_path(joined) : NULL;
            free(joined);
            if (!resolved) {
                snprintf(expansion->error, expansion->error_size, "%s:%zu: cannot resolve native library \"%s\".",
                        path, line_number, library);
                free(alias);
                free(library);
                expansion->depth--;
                return 0;
            }
            char *rewritten = native_import_line(alias, resolved);
            free(alias);
            free(library);
            free(resolved);
            if (!rewritten || !append_line(expansion->result, rewritten, strlen(rewritten), path, line_number)) {
                snprintf(expansion->error, expansion->error_size, "%s:%zu: could not expand native library path.",
                        path, line_number);
                free(rewritten);
                expansion->depth--;
                return 0;
            }
            free(rewritten);
            while (end < length && (source[end] == '\n' || source[end] == '\r')) {
                if (source[end++] == '\n') break;
            }
            start = end;
            line_index++;
            continue;
        }
        char *name = NULL;
        int invalid = 0;
        int is_import = imported_path(source + start, end - start, &name, &invalid);
        if (invalid) {
            snprintf(expansion->error, expansion->error_size, "%s:%zu: malformed import path.", path, line_number);
            expansion->depth--;
            free(name);
            return 0;
        }
        if (is_import && name) {
            char *joined = relative_path(path, name);
            char *resolved = joined ? canonical_path(joined) : NULL;
            free(joined);
            if (!resolved) {
                snprintf(expansion->error, expansion->error_size, "%s:%zu: cannot resolve import \"%s\".",
                        path, line_number, name);
                free(name);
                expansion->depth--;
                return 0;
            }
            free(name);
            size_t stack_index = 0;
            while (stack_index < expansion->depth && strcmp(expansion->stack[stack_index], resolved)) stack_index++;
            if (stack_index < expansion->depth) {
                snprintf(expansion->error, expansion->error_size, "%s:%zu: import cycle reaches %s.",
                        path, line_number, resolved);
                free(resolved);
                expansion->depth--;
                return 0;
            }
            size_t visited_index = 0;
            while (visited_index < expansion->visited_count && strcmp(expansion->visited[visited_index], resolved)) visited_index++;
            if (visited_index == expansion->visited_count) {
                if (expansion->visited_count >= VK_MODULE_MAX_FILES) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: too many imported files.",
                            path, line_number);
                    free(resolved);
                    expansion->depth--;
                    return 0;
                }
                FILE *file = fopen(resolved, "rb");
                if (!file) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: cannot read imported file %s.",
                            path, line_number, resolved);
                    free(resolved);
                    expansion->depth--;
                    return 0;
                }
                if (fseek(file, 0, SEEK_END) != 0) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: could not seek imported file.",
                            path, line_number);
                    fclose(file); free(resolved); expansion->depth--; return 0;
                }
                long file_size = ftell(file);
                if (file_size < 0 || (unsigned long)file_size > VK_MODULE_MAX_BYTES) {
                    fclose(file);
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: imported file is too large.",
                            path, line_number);
                    free(resolved);
                    expansion->depth--;
                    return 0;
                }
                rewind(file);
                char *contents = malloc((size_t)file_size + 1);
                if (!contents || fread(contents, 1, (size_t)file_size, file) != (size_t)file_size) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: could not read imported file.",
                            path, line_number);
                    fclose(file); free(contents); free(resolved); expansion->depth--; return 0;
                }
                fclose(file);
                contents[file_size] = '\0';
                char **grown = realloc(expansion->visited, (expansion->visited_count + 1) * sizeof(*grown));
                if (!grown) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: out of memory while tracking imports.",
                            path, line_number);
                    free(contents); free(resolved); expansion->depth--; return 0;
                }
                expansion->visited = grown;
                expansion->visited[expansion->visited_count++] = strdup(resolved);
                if (!expansion->visited[expansion->visited_count - 1]) {
                    snprintf(expansion->error, expansion->error_size, "%s:%zu: out of memory while tracking imports.",
                            path, line_number);
                    free(contents); free(resolved); expansion->depth--; return 0;
                }
                int ok = expansion->visited[expansion->visited_count - 1] &&
                    expand_file(expansion, resolved, contents, (size_t)file_size);
                free(contents);
                free(resolved);
                if (!ok) { expansion->depth--; return 0; }
            } else free(resolved);
        } else if (!append_line(expansion->result, source + start, end - start, path, line_number)) {
            snprintf(expansion->error, expansion->error_size, "%s:%zu: expanded source exceeds limits or memory.",
                    path, line_number);
            expansion->depth--;
            return 0;
        }
        while (end < length && (source[end] == '\n' || source[end] == '\r')) {
            if (source[end++] == '\n') break;
        }
        start = end;
        line_index++;
    }
    expansion->depth--;
    return 1;
}

int vk_modules_expand(const char *root_path, const char *source, size_t length,
        VkModuleSource *expanded, char *error, size_t error_size) {
    if (!root_path || (!source && length) || !expanded || !error || !error_size) return 0;
    if (!source) source = "";
    memset(expanded, 0, sizeof(*expanded));
    error[0] = '\0';
    char *root = canonical_path(root_path);
    if (!root) {
        snprintf(error, error_size, "Cannot resolve source path %s.", root_path);
        return 0;
    }
    Expansion state = {.result = expanded, .error = error, .error_size = error_size};
    int ok = expand_file(&state, root, source, length);
    for (size_t index = 0; index < state.visited_count; index++) free(state.visited[index]);
    free(state.visited);
    free(state.stack);
    free(root);
    if (!ok) vk_modules_free(expanded);
    return ok;
}

void vk_modules_free(VkModuleSource *expanded) {
    if (!expanded) return;
    free(expanded->source);
    for (size_t index = 0; index < expanded->line_count; index++) free(expanded->paths[index]);
    free(expanded->paths);
    free(expanded->lines);
    memset(expanded, 0, sizeof(*expanded));
}

char *vk_modules_map_error(const VkModuleSource *expanded, const char *error) {
    if (!expanded || !error) return NULL;
    size_t capacity = strlen(error) * 2 + 1, used = 0;
    char *mapped = malloc(capacity);
    if (!mapped) return NULL;
    for (size_t index = 0; error[index];) {
        size_t start = index;
        while (error[index] && !((error[index] == 'L' || error[index] == 'l') &&
                (!strncmp(error + index, "Line ", 5) || !strncmp(error + index, "line ", 5)))) index++;
        size_t prefix = index - start;
        if (used + prefix + 1 > capacity) { capacity = (used + prefix + 1) * 2; char *grown = realloc(mapped, capacity); if (!grown) { free(mapped); return NULL; } mapped = grown; }
        memcpy(mapped + used, error + start, prefix); used += prefix;
        if (!error[index]) break;
        index += 5;
        char *end = NULL;
        unsigned long number = strtoul(error + index, &end, 10);
        if (end == error + index || number == 0 || number > expanded->line_count) {
            if (used + 6 > capacity) {
                capacity = (used + 6) * 2;
                char *grown = realloc(mapped, capacity);
                if (!grown) { free(mapped); return NULL; }
                mapped = grown;
            }
            memcpy(mapped + used, "Line ", 5);
            used += 5;
            continue;
        }
        const char *path = expanded->paths[number - 1];
        size_t path_length = strlen(path);
        char replacement[64];
        int replacement_length = snprintf(replacement, sizeof(replacement), ":%zu", expanded->lines[number - 1]);
        size_t extra = path_length + (size_t)replacement_length;
        if (used + extra + 1 > capacity) { capacity = (used + extra + 1) * 2; char *grown = realloc(mapped, capacity); if (!grown) { free(mapped); return NULL; } mapped = grown; }
        memcpy(mapped + used, path, path_length); used += path_length;
        memcpy(mapped + used, replacement, (size_t)replacement_length); used += (size_t)replacement_length;
        index = (size_t)(end - error);
    }
    mapped[used] = '\0';
    return mapped;
}
