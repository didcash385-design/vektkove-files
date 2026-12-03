#ifndef VKNATIVE_H
#define VKNATIVE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

int vk_native_call(const char *library_path, const char *function_name,
        const char *arguments_json, char *result_json, size_t result_capacity,
        char *error, size_t error_capacity);
int vk_native_load(const char *library_path, char *error, size_t error_capacity);

#ifdef __cplusplus
}
#endif

#endif
