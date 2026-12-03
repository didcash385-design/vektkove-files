#ifndef VKMODULES_H
#define VKMODULES_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

typedef struct {
    char *source;
    size_t length;
    char **paths;
    size_t *lines;
    size_t line_count;
} VkModuleSource;

int vk_modules_expand(const char *root_path, const char *source, size_t length,
        VkModuleSource *expanded, char *error, size_t error_size);
void vk_modules_free(VkModuleSource *expanded);
char *vk_modules_map_error(const VkModuleSource *expanded, const char *error);

#ifdef __cplusplus
}
#endif

#endif
