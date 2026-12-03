#ifndef VKCRYPTO_H
#define VKCRYPTO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#define VK_BYTECODE_KEYBYTES 32

int vk_bytecode_keygen(const char *path, char *error, size_t error_size);
int vk_bytecode_read_key(const char *path, unsigned char key[VK_BYTECODE_KEYBYTES], char *error, size_t error_size);
int vk_bytecode_is_encrypted(const unsigned char *data, size_t length);
int vk_bytecode_encrypt(const unsigned char *bytecode, size_t bytecode_length,
        const unsigned char key[VK_BYTECODE_KEYBYTES], unsigned char **encrypted, size_t *encrypted_length,
        char *error, size_t error_size);
int vk_bytecode_decrypt(const unsigned char *encrypted, size_t encrypted_length,
        const unsigned char key[VK_BYTECODE_KEYBYTES], unsigned char **bytecode, size_t *bytecode_length,
        char *error, size_t error_size);
void vk_bytecode_clear(void *data, size_t length);

#ifdef __cplusplus
}
#endif

#endif
