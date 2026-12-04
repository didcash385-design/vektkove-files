#ifndef VKRUNTIME_H
#define VKRUNTIME_H

#include "vkcompiler.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Appends output to an initialized VkBuffer; caller owns output->data.
 * error and ui_total must be non-NULL, and error_size must be nonzero. */
int vk_runtime_execute(const unsigned char *data, size_t length, VkBuffer *output,
        char *error, size_t error_size, size_t *ui_total, int emulate_ui);

#ifdef __cplusplus
}
#endif

#endif
