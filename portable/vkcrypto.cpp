#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "vkcrypto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sodium.h>
#include "vkcompat.h"

#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#define vk_open _open
#define vk_write _write
#define vk_sync _commit
#define vk_close _close
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#ifndef O_EXCL
#define O_EXCL _O_EXCL
#endif
#else
#include <unistd.h>
#define vk_open open
#define vk_write write
#define vk_sync fsync
#define vk_close close
#define O_BINARY 0
#endif

enum {
    VK_BYTECODE_MAGIC_SIZE = 8,
    VK_BYTECODE_HEADER_SIZE = VK_BYTECODE_MAGIC_SIZE + crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
};

static const unsigned char vk_bytecode_magic[VK_BYTECODE_MAGIC_SIZE] = {'V', 'K', 'E', 'B', 'R', '0', '1', 0};

static int set_error(char *error, size_t error_size, const char *message) {
    if (error && error_size) snprintf(error, error_size, "%s", message);
    return 0;
}

static int ensure_sodium(char *error, size_t error_size) {
    if (sodium_init() < 0) return set_error(error, error_size, "libsodium initialization failed.");
    return 1;
}

void vk_bytecode_clear(void *data, size_t length) {
    if (data && length) sodium_memzero(data, length);
}

int vk_bytecode_keygen(const char *path, char *error, size_t error_size) {
    if (!path || !path[0]) return set_error(error, error_size, "A key file path is required.");
    if (!ensure_sodium(error, error_size)) return 0;

    unsigned char key[VK_BYTECODE_KEYBYTES];
    randombytes_buf(key, sizeof(key));
    int descriptor = vk_open(path, O_WRONLY | O_CREAT | O_EXCL | O_BINARY,
#ifdef _WIN32
            _S_IREAD | _S_IWRITE
#else
            0600
#endif
    );
    if (descriptor < 0) {
        char message[512];
        snprintf(message, sizeof(message), "Could not create key file '%s': %s", path, strerror(errno));
        sodium_memzero(key, sizeof(key));
        return set_error(error, error_size, message);
    }

    size_t written = 0;
    int ok = 1;
    int failure_errno = 0;
    while (written < sizeof(key)) {
        int count = (int)vk_write(descriptor, key + written, (unsigned int)(sizeof(key) - written));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { ok = 0; failure_errno = count < 0 ? errno : EIO; break; }
        written += (size_t)count;
    }
    if (ok && vk_sync(descriptor) != 0) { ok = 0; failure_errno = errno; }
    if (vk_close(descriptor) != 0 && ok) { ok = 0; failure_errno = errno; }
    sodium_memzero(key, sizeof(key));
    if (!ok) {
        remove(path);
        char message[512];
        snprintf(message, sizeof(message), "Could not securely write key file '%s': %s", path, strerror(failure_errno ? failure_errno : EIO));
        return set_error(error, error_size, message);
    }
    return 1;
}

int vk_bytecode_read_key(const char *path, unsigned char key[VK_BYTECODE_KEYBYTES], char *error, size_t error_size) {
    if (!path || !path[0] || !key) return set_error(error, error_size, "A key file path is required.");
    if (!ensure_sodium(error, error_size)) return 0;

    FILE *file = fopen(path, "rb");
    if (!file) {
        char message[512];
        snprintf(message, sizeof(message), "Could not read key file '%s': %s", path, strerror(errno));
        return set_error(error, error_size, message);
    }
    size_t length = fread(key, 1, VK_BYTECODE_KEYBYTES, file);
    int extra = length == VK_BYTECODE_KEYBYTES ? fgetc(file) : EOF;
    int failed = ferror(file);
    int close_failed = fclose(file) != 0;
    if (failed || close_failed) {
        sodium_memzero(key, VK_BYTECODE_KEYBYTES);
        return set_error(error, error_size, "Could not read the complete bytecode key file.");
    }
    if (length != VK_BYTECODE_KEYBYTES || extra != EOF) {
        sodium_memzero(key, VK_BYTECODE_KEYBYTES);
        return set_error(error, error_size, "Key files must contain exactly 32 bytes.");
    }
    return 1;
}

int vk_bytecode_is_encrypted(const unsigned char *data, size_t length) {
    return data && length >= sizeof(vk_bytecode_magic) && memcmp(data, vk_bytecode_magic, sizeof(vk_bytecode_magic)) == 0;
}

int vk_bytecode_encrypt(const unsigned char *bytecode, size_t bytecode_length,
        const unsigned char key[VK_BYTECODE_KEYBYTES], unsigned char **encrypted, size_t *encrypted_length,
        char *error, size_t error_size) {
    if (encrypted) *encrypted = NULL;
    if (encrypted_length) *encrypted_length = 0;
    if (!encrypted || !encrypted_length || !key || (!bytecode && bytecode_length))
        return set_error(error, error_size, "Invalid bytecode encryption arguments.");
    if (!ensure_sodium(error, error_size)) return 0;
    if (bytecode_length < 4 || memcmp(bytecode, "VK01", 4) != 0)
        return set_error(error, error_size, "Only valid Vektkove bytecode can be encrypted.");
    if (bytecode_length > SIZE_MAX - VK_BYTECODE_HEADER_SIZE - crypto_aead_xchacha20poly1305_ietf_ABYTES)
        return set_error(error, error_size, "Bytecode is too large to encrypt.");

    size_t capacity = VK_BYTECODE_HEADER_SIZE + bytecode_length + crypto_aead_xchacha20poly1305_ietf_ABYTES;
    unsigned char *output = malloc(capacity);
    if (!output) return set_error(error, error_size, "Not enough memory to encrypt bytecode.");
    memcpy(output, vk_bytecode_magic, sizeof(vk_bytecode_magic));
    unsigned char *nonce = output + VK_BYTECODE_MAGIC_SIZE;
    randombytes_buf(nonce, crypto_aead_xchacha20poly1305_ietf_NPUBBYTES);

    unsigned long long ciphertext_length = 0;
    if (crypto_aead_xchacha20poly1305_ietf_encrypt(output + VK_BYTECODE_HEADER_SIZE, &ciphertext_length,
                bytecode, (unsigned long long)bytecode_length, output, VK_BYTECODE_HEADER_SIZE,
                NULL, nonce, key) != 0 || ciphertext_length > SIZE_MAX - VK_BYTECODE_HEADER_SIZE) {
        sodium_memzero(output, capacity);
        free(output);
        return set_error(error, error_size, "Bytecode encryption failed.");
    }
    *encrypted = output;
    *encrypted_length = VK_BYTECODE_HEADER_SIZE + (size_t)ciphertext_length;
    return 1;
}

int vk_bytecode_decrypt(const unsigned char *encrypted, size_t encrypted_length,
        const unsigned char key[VK_BYTECODE_KEYBYTES], unsigned char **bytecode, size_t *bytecode_length,
        char *error, size_t error_size) {
    if (bytecode) *bytecode = NULL;
    if (bytecode_length) *bytecode_length = 0;
    if (!bytecode || !bytecode_length || !key || !encrypted)
        return set_error(error, error_size, "Invalid bytecode decryption arguments.");
    if (!ensure_sodium(error, error_size)) return 0;
    if (!vk_bytecode_is_encrypted(encrypted, encrypted_length) ||
            encrypted_length < VK_BYTECODE_HEADER_SIZE + crypto_aead_xchacha20poly1305_ietf_ABYTES)
        return set_error(error, error_size, "Invalid or truncated .vebr bytecode.");

    size_t capacity = encrypted_length - VK_BYTECODE_HEADER_SIZE - crypto_aead_xchacha20poly1305_ietf_ABYTES;
    unsigned char *output = malloc(capacity ? capacity : 1);
    if (!output) return set_error(error, error_size, "Not enough memory to decrypt bytecode.");
    unsigned long long plaintext_length = 0;
    const unsigned char *nonce = encrypted + VK_BYTECODE_MAGIC_SIZE;
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(output, &plaintext_length, NULL,
                encrypted + VK_BYTECODE_HEADER_SIZE,
                (unsigned long long)(encrypted_length - VK_BYTECODE_HEADER_SIZE),
                encrypted, VK_BYTECODE_HEADER_SIZE, nonce, key) != 0) {
        sodium_memzero(output, capacity);
        free(output);
        return set_error(error, error_size, "Could not authenticate .vebr bytecode (wrong key or modified file).");
    }
    if (plaintext_length < 4 || memcmp(output, "VK01", 4) != 0) {
        sodium_memzero(output, capacity);
        free(output);
        return set_error(error, error_size, "Decrypted file does not contain Vektkove bytecode.");
    }
    *bytecode = output;
    *bytecode_length = (size_t)plaintext_length;
    return 1;
}
