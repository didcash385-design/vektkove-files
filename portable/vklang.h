#ifndef VKLANG_H
#define VKLANG_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

int vklang_transpile(const char *language, const char *source, size_t length,
        char **output, size_t *output_length, char *message, size_t message_size);

#ifdef __cplusplus
}
#endif

#endif
