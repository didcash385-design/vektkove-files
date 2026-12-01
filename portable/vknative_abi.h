#ifndef VKNATIVE_ABI_H
#define VKNATIVE_ABI_H

#include <stddef.h>

#define VEKTKOVE_NATIVE_ABI_VERSION 1
#define VEKTKOVE_NATIVE_ENTRYPOINT "vektkove_call"

typedef int (*VektkoveNativeEntrypoint)(const char *function_name,
        const char *arguments_json, char *result_json, size_t result_capacity,
        char *error, size_t error_capacity);

#endif
