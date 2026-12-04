#ifndef VKNUMERIC_H
#define VKNUMERIC_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VK_NUMERIC_OK,
    VK_NUMERIC_INVALID_OPCODE,
    VK_NUMERIC_DIVISION_BY_ZERO,
    VK_NUMERIC_NONFINITE
} VkNumericStatus;

VkNumericStatus vk_numeric_eval(int opcode, double left, double right, double *result);

#ifdef __cplusplus
}
#endif

#endif
