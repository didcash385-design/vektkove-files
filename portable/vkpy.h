#ifndef VKPY_H
#define VKPY_H

#include <stddef.h>

int vkpy_transpile(const char *source, size_t length, char **output, size_t *output_length,
        char *message, size_t message_size);

#endif
