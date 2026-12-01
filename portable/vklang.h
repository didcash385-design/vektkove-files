#ifndef VKLANG_H
#define VKLANG_H

#include <stddef.h>

int vklang_transpile(const char *language, const char *source, size_t length,
        char **output, size_t *output_length, char *message, size_t message_size);

#endif
