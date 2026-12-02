#ifndef VKPYTHON_H
#define VKPYTHON_H

#include <stddef.h>

int vk_python_prompt_install_if_missing(void);
int vk_python_helper_path(const char *executable_path, char *result, size_t result_size);
int vk_python_run(const char *executable_path, int argc, char **argv);

#endif
