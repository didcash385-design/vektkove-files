#ifndef VKPACKAGE_H
#define VKPACKAGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

int vk_package_create(const unsigned char *bytecode, size_t bytecode_size,
        const char *source_path, const char *runtime_path, const char *runtime_name,
        const char *output_path, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
