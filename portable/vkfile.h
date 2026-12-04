#ifndef VKFILE_H
#define VKFILE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

char *vk_file_read_text(const char *path, char *error, size_t error_size);
int vk_file_write_text(const char *path, const char *text, int append, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
