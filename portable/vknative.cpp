#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "vknative.h"
#include "vknative_abi.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define strdup _strdup
typedef HMODULE VkNativeHandle;
static SRWLOCK library_lock = SRWLOCK_INIT;
static void lock_libraries(void) { AcquireSRWLockExclusive(&library_lock); }
static void unlock_libraries(void) { ReleaseSRWLockExclusive(&library_lock); }
#else
#include <dlfcn.h>
#include <pthread.h>
typedef void *VkNativeHandle;
static pthread_mutex_t library_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_libraries(void) { (void)pthread_mutex_lock(&library_lock); }
static void unlock_libraries(void) { (void)pthread_mutex_unlock(&library_lock); }
#endif

typedef struct VkNativeLibrary {
    char *path;
    VkNativeHandle handle;
    struct VkNativeLibrary *next;
} VkNativeLibrary;

static VkNativeLibrary *libraries;

static VkNativeHandle load_library(const char *path, char *error, size_t error_capacity) {
#ifdef _WIN32
    int path_length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!path_length) {
        snprintf(error, error_capacity, "Native library path is not valid UTF-8.");
        return NULL;
    }
    wchar_t *wide_path = malloc((size_t)path_length * sizeof(*wide_path));
    if (!wide_path) {
        snprintf(error, error_capacity, "Out of memory loading native library.");
        return NULL;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide_path, path_length)) {
        free(wide_path);
        snprintf(error, error_capacity, "Could not decode native library path.");
        return NULL;
    }
    VkNativeHandle handle = LoadLibraryW(wide_path);
    free(wide_path);
    if (!handle) snprintf(error, error_capacity, "Could not load native library (Windows error %lu).", (unsigned long)GetLastError());
    return handle;
#else
    dlerror();
    VkNativeHandle handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *message = dlerror();
        snprintf(error, error_capacity, "Could not load native library: %s", message ? message : "unknown loader error");
    }
    return handle;
#endif
}

static void *load_symbol(VkNativeHandle handle, const char *name, char *error, size_t error_capacity) {
#ifdef _WIN32
    FARPROC symbol = GetProcAddress(handle, name);
    if (!symbol) snprintf(error, error_capacity, "Native function %s was not found (Windows error %lu).", name, (unsigned long)GetLastError());
    return (void *)(uintptr_t)symbol;
#else
    dlerror();
    void *symbol = dlsym(handle, name);
    const char *message = dlerror();
    if (message) snprintf(error, error_capacity, "Native function %s was not found: %s", name, message);
    return symbol;
#endif
}

static VkNativeLibrary *find_library(const char *path, char *error, size_t error_capacity) {
    VkNativeLibrary *library = libraries;
    while (library && strcmp(library->path, path)) library = library->next;
    if (library) return library;
    VkNativeHandle handle = load_library(path, error, error_capacity);
    if (!handle) return NULL;
    VkNativeLibrary *entry = calloc(1, sizeof(*entry));
    if (!entry || !(entry->path = strdup(path))) {
#ifdef _WIN32
        FreeLibrary(handle);
#else
        dlclose(handle);
#endif
        free(entry);
        snprintf(error, error_capacity, "Out of memory caching native library.");
        return NULL;
    }
    entry->handle = handle;
    entry->next = libraries;
    libraries = entry;
    return entry;
}

int vk_native_load(const char *library_path, char *error, size_t error_capacity) {
    if (!library_path || !*library_path || !error || !error_capacity) {
        if (error && error_capacity) snprintf(error, error_capacity, "Invalid native library path.");
        return 0;
    }
    error[0] = '\0';
    lock_libraries();
    VkNativeLibrary *library = find_library(library_path, error, error_capacity);
    unlock_libraries();
    return library != NULL;
}

int vk_native_call(const char *library_path, const char *function_name,
        const char *arguments_json, char *result_json, size_t result_capacity,
        char *error, size_t error_capacity) {
    if (!library_path || !*library_path || !function_name || !*function_name ||
            !arguments_json || !result_json || result_capacity < 2 || !error || !error_capacity) {
        if (error && error_capacity) snprintf(error, error_capacity, "Invalid native call arguments.");
        return 0;
    }
    error[0] = '\0';
    result_json[0] = '\0';
    lock_libraries();
    VkNativeLibrary *library = find_library(library_path, error, error_capacity);
    unlock_libraries();
    if (!library) return 0;
    void *symbol = load_symbol(library->handle, VEKTKOVE_NATIVE_ENTRYPOINT, error, error_capacity);
    if (!symbol) return 0;
    VektkoveNativeEntrypoint call = (VektkoveNativeEntrypoint)(uintptr_t)symbol;
    char native_error[4096] = {0};
    result_json[result_capacity - 1] = '\0';
    int status = call(function_name, arguments_json, result_json, result_capacity, native_error, sizeof(native_error));
    native_error[sizeof(native_error) - 1] = '\0';
    if (status != 0) {
        snprintf(error, error_capacity, "%s", native_error[0] ? native_error : "Native function reported failure.");
        return 0;
    }
    if (!memchr(result_json, '\0', result_capacity)) {
        snprintf(error, error_capacity, "Native function returned an unterminated result.");
        return 0;
    }
    if (!result_json[0]) {
        snprintf(error, error_capacity, "Native function returned an empty JSON result.");
        return 0;
    }
    return 1;
}
