#ifndef VKHELPERS_H
#define VKHELPERS_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vkcodec.h"
#include "vkcompiler.h"

typedef VkBuffer Buffer;

static int buffer_append(Buffer *buffer, const void *bytes, size_t length) {
    if (length > SIZE_MAX - buffer->size) return 0;
    if (buffer->size + length > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity : 256;
        while (capacity < buffer->size + length) {
            if (capacity > SIZE_MAX / 2) { capacity = buffer->size + length; break; }
            capacity *= 2;
        }
        unsigned char *grown = realloc(buffer->data, capacity);
        if (!grown) return 0;
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    if (length) memcpy(buffer->data + buffer->size, bytes, length);
    buffer->size += length;
    return 1;
}

static char *copy_text(const char *text, size_t length) {
    if (length == SIZE_MAX) return NULL;
    char *copy = malloc(length + 1);
    if (copy) { memcpy(copy, text, length); copy[length] = '\0'; }
    return copy;
}

static int valid_utf8(const unsigned char *text, size_t length) {
    return vkc_valid_utf8(text, length);
}

#endif
