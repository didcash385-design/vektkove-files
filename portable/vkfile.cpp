#include "vkfile.h"
#include "vkcodec.h"

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#endif

static FILE *open_file(const char *path, int writing, int append) {
#ifdef _WIN32
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!length || (size_t)length > SIZE_MAX / sizeof(wchar_t)) return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)length * sizeof(wchar_t));
    if (!wide) return NULL;
    FILE *file = NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, length))
        file = _wfopen(wide, writing ? (append ? L"ab" : L"wb") : L"rb");
    free(wide);
    return file;
#else
    return fopen(path, writing ? (append ? "ab" : "wb") : "rb");
#endif
}

char *vk_file_read_text(const char *path, char *error, size_t error_size) {
    if (!path || !*path) { snprintf(error, error_size, "File path must not be empty."); return NULL; }
    FILE *file = open_file(path, 0, 0);
    if (!file) { snprintf(error, error_size, "Could not open file for reading."); return NULL; }
    size_t length = 0, capacity = 4096;
    char *text = (char *)malloc(capacity + 1);
    if (!text) { fclose(file); snprintf(error, error_size, "Out of memory."); return NULL; }
    int good = 1;
    while (good) {
        if (length == capacity) {
            if (capacity == 64u * 1024u * 1024u) {
                int next = fgetc(file);
                if (next != EOF || ferror(file)) { snprintf(error, error_size, "File exceeds the 64 MiB limit or could not be read."); good = 0; }
                break;
            }
            capacity *= 2;
            char *grown = (char *)realloc(text, capacity + 1);
            if (!grown) { snprintf(error, error_size, "Out of memory."); good = 0; break; }
            text = grown;
        }
        size_t count = fread(text + length, 1, capacity - length, file);
        length += count;
        if (!count) {
            if (ferror(file)) { snprintf(error, error_size, "Could not read file."); good = 0; }
            break;
        }
    }
    if (fclose(file) != 0 && good) { snprintf(error, error_size, "Could not close file after reading."); good = 0; }
    if (good && (memchr(text, '\0', length) || !vkc_valid_utf8((const uint8_t *)text, length))) {
        snprintf(error, error_size, "File must contain UTF-8 text without NUL bytes.");
        good = 0;
    }
    if (!good) { free(text); return NULL; }
    text[length] = '\0';
    return text;
}

int vk_file_write_text(const char *path, const char *text, int append, char *error, size_t error_size) {
    if (!path || !*path) { snprintf(error, error_size, "File path must not be empty."); return 0; }
    if (!text) { snprintf(error, error_size, "File contents must be text."); return 0; }
    FILE *file = open_file(path, 1, append);
    if (!file) { snprintf(error, error_size, "Could not open file for writing."); return 0; }
    size_t length = strlen(text);
    int good = fwrite(text, 1, length, file) == length;
    if (fclose(file) != 0) good = 0;
    if (!good) snprintf(error, error_size, "Could not write file.");
    return good;
}
