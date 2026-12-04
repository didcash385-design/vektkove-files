#ifndef VKCORE_H
#define VKCORE_H

#include "vkcompiler.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VkCoreProgram VkCoreProgram;

VkCoreProgram *vk_core_prepare(const VkInstruction *instructions, size_t count,
        char *error, size_t error_size);
void vk_core_destroy(VkCoreProgram *program);
size_t vk_core_scope_depth(const VkCoreProgram *program, size_t index);
/* Returns SIZE_MAX for instructions outside a function. */
size_t vk_core_function_owner(const VkCoreProgram *program, size_t index);
/* Returns SIZE_MAX when an instruction has no resolved target. */
size_t vk_core_target(const VkCoreProgram *program, size_t index);
/* Returns 1 for a taken branch, 0 for an untaken branch, -1 for an unknown label. */
int vk_core_branch(const VkCoreProgram *program, size_t index, int truth,
        size_t *destination, size_t *exited_tries);

#ifdef __cplusplus
}
#endif

#endif
