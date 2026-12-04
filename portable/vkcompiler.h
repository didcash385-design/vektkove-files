#ifndef VKCOMPILER_H
#define VKCOMPILER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { unsigned char *data; size_t size, capacity; } VkBuffer;
typedef struct { int opcode; size_t count; char **operands; } VkInstruction;

int vk_compile_source(const char *source, size_t length, VkBuffer *output,
                      char *message, size_t message_size);
int vk_decode_bytecode(const unsigned char *data, size_t length, VkInstruction **instructions,
                       size_t *count, char *message, size_t message_size);
void vk_free_instructions(VkInstruction *instructions, size_t count);

#ifdef __cplusplus
}
#endif

#endif
