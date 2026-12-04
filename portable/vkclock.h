#ifndef VKCLOCK_H
#define VKCLOCK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int vk_clock_now(double *epoch_seconds, char *utc, size_t utc_size);

#ifdef __cplusplus
}
#endif

#endif
