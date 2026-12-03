#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "vkpython.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkcompat.h"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <direct.h>
#define access _access
#define getcwd _getcwd
#define isatty _isatty
#define fileno _fileno
#define PATH_SEPARATOR ';'
#define DIR_SEPARATOR '\\'
#else
#include <limits.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#define PATH_SEPARATOR ':'
#define DIR_SEPARATOR '/'
extern char **environ;
#endif

#define VKPY_PATH_CAPACITY 4096

static int has_path_separator(const char *path) {
    return strchr(path, '/') != NULL || strchr(path, '\\') != NULL;
}

static int executable_file(const char *path) {
#ifdef _WIN32
    return access(path, 0) == 0;
#else
    return access(path, X_OK) == 0;
#endif
}

static int find_program(const char *name, char *result, size_t result_size) {
    if (has_path_separator(name)) {
        if (!executable_file(name) || strlen(name) >= result_size) return 0;
        snprintf(result, result_size, "%s", name);
        return 1;
    }
    const char *path = getenv("PATH");
    if (!path) return 0;
    size_t name_length = strlen(name);
    const char *part = path;
    while (*part) {
        const char *end = strchr(part, PATH_SEPARATOR);
        size_t directory_length = end ? (size_t)(end - part) : strlen(part);
        if (directory_length + name_length + 2 < result_size) {
            if (directory_length) {
                memcpy(result, part, directory_length);
                result[directory_length] = DIR_SEPARATOR;
                memcpy(result + directory_length + 1, name, name_length + 1);
            } else {
                memcpy(result, name, name_length + 1);
            }
            if (executable_file(result)) return 1;
        }
        if (!end) break;
        part = end + 1;
    }
    return 0;
}

static int find_python(char *result, size_t result_size) {
    const char *override = getenv("VEKTKOVE_PYTHON");
    if (override && *override)
        return find_program(override, result, result_size);
#ifdef _WIN32
    return find_program("python.exe", result, result_size) ||
           find_program("python", result, result_size);
#else
    return find_program("python3", result, result_size);
#endif
}

static int prompt_for_python(void) {
    char answer[32];
    if (!isatty(fileno(stdin))) {
        fprintf(stderr, "Python 3 is required for full Python execution. Install it from https://www.python.org/downloads/.\n");
        return 0;
    }
    fputs("Python 3 is not installed. Open https://www.python.org/downloads/ to install it? [y/N] ",
          stderr);
    fflush(stderr);
    if (!fgets(answer, sizeof(answer), stdin)) return 0;
    if (answer[0] == 'y' || answer[0] == 'Y')
        fprintf(stderr, "Install Python 3 from https://www.python.org/downloads/, then rerun the command.\n");
    return 0;
}

int vk_python_prompt_install_if_missing(void) {
    char python[VKPY_PATH_CAPACITY];
    if (find_python(python, sizeof(python))) return 1;
    prompt_for_python();
    return 0;
}

static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    fclose(file);
    return 1;
}

static int candidate_helper(const char *directory, const char *name,
        char *result, size_t result_size) {
    int written = snprintf(result, result_size, "%s%c%s", directory, DIR_SEPARATOR, name);
    return written > 0 && (size_t)written < result_size && file_exists(result);
}

int vk_python_helper_path(const char *executable_path, char *result, size_t result_size) {
    if (!result || !result_size) return 0;
    const char *override = getenv("VEKTKOVE_PYTHON_HELPER");
    if (override && *override && file_exists(override)) {
        if (strlen(override) >= result_size) return 0;
        snprintf(result, result_size, "%s", override);
        return 1;
    }
    char directory[VKPY_PATH_CAPACITY];
    if (executable_path && *executable_path) {
        char resolved_executable[VKPY_PATH_CAPACITY];
        const char *path = executable_path;
        if (!has_path_separator(path) &&
            find_program(path, resolved_executable, sizeof(resolved_executable)))
            path = resolved_executable;
        const char *slash = strrchr(path, '/');
        const char *backslash = strrchr(path, '\\');
        if (!slash || (backslash && backslash > slash)) slash = backslash;
        if (slash) {
            size_t length = (size_t)(slash - path);
            if (length && length < sizeof(directory)) {
                memcpy(directory, path, length);
                directory[length] = '\0';
                if (candidate_helper(directory, "python_runtime.py", result, result_size) ||
                    candidate_helper(directory, "portable/python_runtime.py", result, result_size))
                    return 1;
            }
        }
    }
    if (getcwd(directory, sizeof(directory))) {
        if (candidate_helper(directory, "python_runtime.py", result, result_size) ||
            candidate_helper(directory, "portable/python_runtime.py", result, result_size))
            return 1;
    }
    return 0;
}

#ifdef _WIN32
static int append_quoted(char *command, size_t capacity, size_t *length, const char *argument) {
    size_t needed = strlen(argument) * 2 + 3;
    if (*length + needed >= capacity) return 0;
    command[(*length)++] = '"';
    size_t slashes = 0;
    for (const char *cursor = argument; ; cursor++) {
        if (*cursor == '\\') {
            slashes++;
            continue;
        }
        if (*cursor == '"') {
            while (slashes > 0) {
                command[(*length)++] = '\\';
                command[(*length)++] = '\\';
                slashes--;
            }
            command[(*length)++] = '\\';
            command[(*length)++] = '"';
            continue;
        }
        if (!*cursor) {
            while (slashes > 0) {
                command[(*length)++] = '\\';
                command[(*length)++] = '\\';
                slashes--;
            }
            break;
        }
        while (slashes > 0) {
            command[(*length)++] = '\\';
            slashes--;
        }
        command[(*length)++] = *cursor;
    }
    command[(*length)++] = '"';
    command[*length] = '\0';
    return 1;
}
#endif

int vk_python_run(const char *executable_path, int argc, char **argv) {
    if (argc < 1 || !argv || !argv[0]) {
        fprintf(stderr, "Usage: vk run-python file.py [arguments ...]\n");
        return 2;
    }
    char python[VKPY_PATH_CAPACITY], helper[VKPY_PATH_CAPACITY];
    if (!find_python(python, sizeof(python))) {
        prompt_for_python();
        return 1;
    }
    if (!vk_python_helper_path(executable_path, helper, sizeof(helper))) {
        fprintf(stderr, "Could not locate python_runtime.py. Keep it beside vk or in its portable/ directory.\n");
        return 1;
    }
#ifdef _WIN32
    size_t capacity = strlen(python) + strlen(helper) + 32;
    for (int i = 0; i < argc; i++) {
        size_t length = strlen(argv[i]);
        if (length > (SIZE_MAX - capacity) / 2) {
            fprintf(stderr, "Python command arguments are too large.\n");
            return 1;
        }
        capacity += length * 2 + 4;
    }
    char *command = malloc(capacity);
    if (!command) {
        fprintf(stderr, "Could not allocate Python command arguments.\n");
        return 1;
    }
    size_t length = 0;
    int ok = append_quoted(command, capacity, &length, python) &&
             append_quoted(command, capacity, &length, helper);
    for (int i = 0; ok && i < argc; i++) {
        if (length + 1 >= capacity) { ok = 0; break; }
        command[length++] = ' ';
        command[length] = '\0';
        ok = append_quoted(command, capacity, &length, argv[i]);
    }
    if (!ok) {
        free(command);
        fprintf(stderr, "Python command arguments are too large.\n");
        return 1;
    }
    STARTUPINFOA startup = {0};
    PROCESS_INFORMATION information = {0};
    startup.cb = sizeof(startup);
    BOOL created = CreateProcessA(python, command, NULL, NULL, TRUE, 0, NULL, NULL,
                                  &startup, &information);
    free(command);
    if (!created) {
        fprintf(stderr, "Could not start Python (Windows error %lu).\n", (unsigned long)GetLastError());
        return 1;
    }
    WaitForSingleObject(information.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(information.hProcess, &exit_code);
    CloseHandle(information.hThread);
    CloseHandle(information.hProcess);
    return (int)exit_code;
#else
    char **arguments = calloc((size_t)argc + 3, sizeof(*arguments));
    if (!arguments) {
        fprintf(stderr, "Could not allocate Python command arguments.\n");
        return 1;
    }
    arguments[0] = python;
    arguments[1] = helper;
    for (int i = 0; i < argc; i++) arguments[i + 2] = argv[i];
    pid_t child = 0;
    int spawned = posix_spawnp(&child, python, NULL, NULL, arguments, environ);
    free(arguments);
    if (spawned != 0) {
        fprintf(stderr, "Could not start Python: %s\n", strerror(spawned));
        return 1;
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            perror("Could not wait for Python");
            return 1;
        }
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
#endif
}

int vk_python_install_extra(const char *executable_path, const char *extra_id,
        const char *vektkove_version) {
    char *arguments[] = {
        (char *)"--install-extra",
        (char *)extra_id,
        (char *)vektkove_version,
    };
    if (!extra_id || !vektkove_version) {
        fprintf(stderr, "Usage: vk install id\n");
        return 2;
    }
    return vk_python_run(executable_path, 3, arguments);
}
