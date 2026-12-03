#ifndef VKCOMPAT_H
#define VKCOMPAT_H

#ifdef __cplusplus
#include <cstdlib>

/* Lets C-style allocation assign to any pointer type in C++. Include after system headers. */
struct VkAllocation {
    void *pointer;
    template <class T> operator T *() const { return static_cast<T *>(pointer); }
    explicit operator bool() const { return pointer != nullptr; }
};
inline VkAllocation vk_malloc(size_t size) { return {std::malloc(size)}; }
inline VkAllocation vk_calloc(size_t count, size_t size) { return {std::calloc(count, size)}; }
inline VkAllocation vk_realloc(void *old, size_t size) { return {std::realloc(old, size)}; }
#define malloc(size) vk_malloc(size)
#define calloc(count, size) vk_calloc(count, size)
#define realloc(old, size) vk_realloc(old, size)
#endif

#endif
