#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "vkpackage.h"
#include "vkpython.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "vkcompat.h"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define unlink _unlink
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

typedef struct {
    const char *name;
    const unsigned char *data;
    size_t size;
    uint32_t crc;
    uint32_t offset;
    uint32_t attributes;
} VkZipEntry;

static void set_error(char *error, size_t size, const char *message) {
    if (error && size) snprintf(error, size, "%s", message);
}

static int write_u16(FILE *file, uint16_t value) {
    unsigned char bytes[2] = {(unsigned char)value, (unsigned char)(value >> 8)};
    return fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
}

static int write_u32(FILE *file, uint32_t value) {
    unsigned char bytes[4] = {
        (unsigned char)value, (unsigned char)(value >> 8),
        (unsigned char)(value >> 16), (unsigned char)(value >> 24)
    };
    return fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
}

static uint32_t crc32_bytes(const unsigned char *data, size_t size) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1));
    }
    return ~crc;
}

static int read_runtime(const char *path, unsigned char **data, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return 0; }
    long length = ftell(file);
    if (length <= 0 || (unsigned long)length > 256u * 1024u * 1024u ||
        fseek(file, 0, SEEK_SET) != 0) { fclose(file); return 0; }
    unsigned char *contents = malloc((size_t)length);
    if (!contents) { fclose(file); return 0; }
    int ok = fread(contents, 1, (size_t)length, file) == (size_t)length && !ferror(file);
    if (fclose(file) != 0) ok = 0;
    if (!ok) { free(contents); return 0; }
    *data = contents;
    *size = (size_t)length;
    return 1;
}

static int current_runtime_path(const char *fallback, char *path, size_t path_size) {
#ifdef _WIN32
    DWORD length = GetModuleFileNameA(NULL, path, (DWORD)path_size);
    if (length && length < path_size) return 1;
#elif defined(__APPLE__)
    uint32_t length = (uint32_t)path_size;
    if (_NSGetExecutablePath(path, &length) == 0) {
        char resolved[4096];
        if (realpath(path, resolved)) {
            snprintf(path, path_size, "%s", resolved);
            return 1;
        }
    }
#else
    ssize_t length = readlink("/proc/self/exe", path, path_size - 1);
    if (length > 0 && (size_t)length < path_size) {
        path[length] = '\0';
        return 1;
    }
#endif
    if (fallback && strlen(fallback) < path_size) {
        snprintf(path, path_size, "%s", fallback);
        return 1;
    }
    return 0;
}

static int write_entry(FILE *file, VkZipEntry *entry, int executable) {
    size_t name_size = strlen(entry->name);
    long offset = ftell(file);
    if (offset < 0 || (unsigned long)offset > UINT32_MAX || entry->size > UINT32_MAX ||
        name_size > UINT16_MAX) return 0;
    entry->offset = (uint32_t)offset;
    entry->crc = crc32_bytes(entry->data, entry->size);
#ifndef _WIN32
    entry->attributes = executable ? (uint32_t)(0100755u << 16) : 0;
#else
    (void)executable;
    entry->attributes = 0;
#endif
    return write_u32(file, 0x04034b50u) && write_u16(file, 20) &&
        write_u16(file, 0x0800) && write_u16(file, 0) && write_u16(file, 0x21) &&
        write_u16(file, 0) && write_u32(file, entry->crc) &&
        write_u32(file, (uint32_t)entry->size) && write_u32(file, (uint32_t)entry->size) &&
        write_u16(file, (uint16_t)name_size) && write_u16(file, 0) &&
        fwrite(entry->name, 1, name_size, file) == name_size &&
        fwrite(entry->data, 1, entry->size, file) == entry->size;
}

static int write_central_entry(FILE *file, const VkZipEntry *entry) {
    size_t name_size = strlen(entry->name);
#ifndef _WIN32
    const uint16_t host_version = (uint16_t)((3u << 8) | 20u);
#else
    const uint16_t host_version = 20;
#endif
    return write_u32(file, 0x02014b50u) && write_u16(file, host_version) && write_u16(file, 20) &&
        write_u16(file, 0x0800) && write_u16(file, 0) && write_u16(file, 0x21) &&
        write_u16(file, 0) && write_u32(file, entry->crc) &&
        write_u32(file, (uint32_t)entry->size) && write_u32(file, (uint32_t)entry->size) &&
        write_u16(file, (uint16_t)name_size) && write_u16(file, 0) && write_u16(file, 0) &&
        write_u16(file, 0) && write_u16(file, 0) && write_u32(file, entry->attributes) &&
        write_u32(file, entry->offset) && fwrite(entry->name, 1, name_size, file) == name_size;
}

int vk_package_create(const unsigned char *bytecode, size_t bytecode_size,
        const char *source_path, const char *runtime_path, const char *runtime_name,
        const char *output_path, char *error, size_t error_size) {
    if (!bytecode || !bytecode_size || !source_path || !runtime_path || !runtime_name ||
        !output_path || !error || !error_size) {
        set_error(error, error_size, "Invalid package arguments.");
        return 0;
    }
    if (bytecode_size > UINT32_MAX) {
        set_error(error, error_size, "Bytecode is too large for a ZIP package.");
        return 0;
    }
    char executable_path[4096];
    if (!current_runtime_path(runtime_path, executable_path, sizeof(executable_path))) {
        set_error(error, error_size, "Could not locate the Vektkove runtime executable.");
        return 0;
    }
    char python_helper_path[4096];
    if (!vk_python_helper_path(runtime_path, python_helper_path, sizeof(python_helper_path))) {
        set_error(error, error_size, "Could not locate python_runtime.py.");
        return 0;
    }
    struct stat output_stat, source_stat, runtime_stat, helper_stat;
    if (stat(output_path, &output_stat) == 0) {
        if ((stat(source_path, &source_stat) == 0 && output_stat.st_dev == source_stat.st_dev &&
                    output_stat.st_ino == source_stat.st_ino) ||
            (stat(executable_path, &runtime_stat) == 0 && output_stat.st_dev == runtime_stat.st_dev &&
                    output_stat.st_ino == runtime_stat.st_ino) ||
            (stat(python_helper_path, &helper_stat) == 0 && output_stat.st_dev == helper_stat.st_dev &&
                    output_stat.st_ino == helper_stat.st_ino)) {
            set_error(error, error_size, "The package output must not replace its source, runtime, or Python helper.");
            return 0;
        }
    }

    unsigned char *runtime = NULL;
    size_t runtime_size = 0;
    if (!read_runtime(executable_path, &runtime, &runtime_size)) {
        set_error(error, error_size, "Could not read the Vektkove runtime executable.");
        return 0;
    }
    unsigned char *python_helper = NULL;
    size_t python_helper_size = 0;
    if (!read_runtime(python_helper_path, &python_helper, &python_helper_size)) {
        free(runtime);
        set_error(error, error_size, "Could not locate or read python_runtime.py.");
        return 0;
    }
#ifdef _WIN32
    static const char *launcher_name = "run.bat";
    char launcher_contents[512];
    int launcher_length = snprintf(launcher_contents, sizeof(launcher_contents),
        "@echo off\r\n\"%%~dp0%s\" run \"%%~dp0program.vkb\" %%*\r\n", runtime_name);
#else
    static const char *launcher_name = "run.sh";
    char launcher_contents[512];
    int launcher_length = snprintf(launcher_contents, sizeof(launcher_contents),
        "#!/bin/sh\nDIR=$(CDPATH= cd \"$(dirname \"$0\")\" && pwd)\nexec \"$DIR/%s\" run \"$DIR/program.vkb\" \"$@\"\n",
        runtime_name);
#endif
    static const unsigned char readme[] =
        "Vektkove program package\n"
        "Run run.sh on macOS/Linux or run.bat on Windows.\n"
        "This package includes the Vektkove command-line runtime and compiled program.\n";
    if (launcher_length < 0 || (size_t)launcher_length >= sizeof(launcher_contents)) {
        free(runtime);
        free(python_helper);
        set_error(error, error_size, "Could not create the package launcher.");
        return 0;
    }
    VkZipEntry entries[] = {
        {"program.vkb", bytecode, bytecode_size, 0, 0, 0},
        {runtime_name, runtime, runtime_size, 0, 0, 0},
        {"python_runtime.py", python_helper, python_helper_size, 0, 0, 0},
        {launcher_name, (const unsigned char *)launcher_contents, (size_t)launcher_length, 0, 0, 0},
        {"README.txt", readme, sizeof(readme) - 1, 0, 0, 0}
    };
    FILE *file = fopen(output_path, "wb");
    if (!file) {
        free(runtime);
        free(python_helper);
        set_error(error, error_size, "Could not create the package output file.");
        return 0;
    }
    int ok = 1;
    for (size_t i = 0; ok && i < sizeof(entries) / sizeof(entries[0]); i++)
        ok = write_entry(file, &entries[i], i == 1 || i == 3);
    long central_offset = ftell(file);
    for (size_t i = 0; ok && i < sizeof(entries) / sizeof(entries[0]); i++)
        ok = write_central_entry(file, &entries[i]);
    long end_offset = ftell(file);
    if (central_offset < 0 || end_offset < 0 || (unsigned long)central_offset > UINT32_MAX ||
        (unsigned long)end_offset > UINT32_MAX) ok = 0;
    if (ok) {
        uint32_t central_size = (uint32_t)(end_offset - central_offset);
        uint16_t count = (uint16_t)(sizeof(entries) / sizeof(entries[0]));
        ok = write_u32(file, 0x06054b50u) && write_u16(file, 0) && write_u16(file, 0) &&
            write_u16(file, count) && write_u16(file, count) && write_u32(file, central_size) &&
            write_u32(file, (uint32_t)central_offset) && write_u16(file, 0);
    }
    if (fclose(file) != 0) ok = 0;
    free(runtime);
    free(python_helper);
    if (!ok) {
        unlink(output_path);
        set_error(error, error_size, "Could not write a valid ZIP package.");
        return 0;
    }
    return 1;
}
