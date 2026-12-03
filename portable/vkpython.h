#ifndef VKPYTHON_H
#define VKPYTHON_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

int vk_python_prompt_install_if_missing(void);
int vk_python_helper_path(const char *executable_path, char *result, size_t result_size);
int vk_python_run(const char *executable_path, int argc, char **argv);
int vk_python_install_extra(const char *executable_path, const char *extra_id,
        const char *vektkove_version);

#ifdef __cplusplus
}
#endif

#endif
