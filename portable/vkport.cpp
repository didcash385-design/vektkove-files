/* Portable Vektkove compiler and bytecode runner (optional SDL3 UI rendering).
 * Compiles .vk source to VK01 bytecode identical to the macOS engine and runs it.
 * Usage: vkport run file.vk|file.vkb [--emulate] | compile file.vk out.vkb |
 *        package file.vk|file.vkb out.zip | transpile-{python,c,cpp,java,lua} input [out.vk]
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sodium.h>
#include "vkcodec.h"
#include "vkcrypto.h"
#include "vkmodules.h"
#include "vknative.h"
#include "vkpackage.h"
#include "vklang.h"
#include "vkai.h"
#include "vkpy.h"
#include "vkpython.h"
#include "vkemulator.h"
#include "vkclock.h"
#include "vkfile.h"
#include "vkopcodes.h"
#include "vknumeric.h"
#include "vkcompiler.h"
#include "vkcore.h"
#include "vkruntime.h"
#include "../third_party/cjson/cJSON.h"
#define VK_VERSION "2.3.0"
#define VK_EXTRAS_VERSION "2.1.1"
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#define getcwd _getcwd
typedef SOCKET VkSocket;
#define VK_INVALID_SOCKET INVALID_SOCKET
#else
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
typedef int VkSocket;
#define VK_INVALID_SOCKET (-1)
#endif
#include "vkcompat.h"

typedef struct { const char *aliases; int opcode; int arity; } Definition;

static const Definition definitions[] = {
#define VK_COMMAND(mac, portable, arity, aliases) { aliases, portable, arity },
#include "vkcommands.inc"
#undef VK_COMMAND
};
#define DEFINITION_COUNT (sizeof(definitions) / sizeof(definitions[0]))

#include "vkhelpers.h"

static int read_file(const char *path, Buffer *buffer) {
    FILE *file = fopen(path, "rb");
    if (!file) { perror(path); return 0; }
    unsigned char chunk[4096]; size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        if (buffer->size + got > 64u * 1024u * 1024u || !buffer_append(buffer, chunk, got)) { fclose(file); fprintf(stderr, "File too large.\n"); return 0; }
    }
    if (ferror(file)) { fclose(file); fprintf(stderr, "Could not read file.\n"); return 0; }
    fclose(file);
    return 1;
}

static int package_command(const char *source_path, const char *output_path, const char *runtime_path) {
    const char *source_dot = strrchr(source_path, '.');
    const char *output_dot = strrchr(output_path, '.');
    if (!source_dot || (strcasecmp(source_dot, ".vk") && strcasecmp(source_dot, ".vkb"))) {
        fprintf(stderr, "Package input must be a .vk source or .vkb bytecode file.\n");
        return 1;
    }
    if (!output_dot || strcasecmp(output_dot, ".zip")) {
        fprintf(stderr, "Package output must use the .zip extension.\n");
        return 1;
    }
    Buffer input = {0};
    Buffer bytecode = {0};
    char message[512] = "";
    if (!read_file(source_path, &input)) return 1;
    int compiled = 1;
    if (!strcasecmp(source_dot, ".vkb")) {
        if (input.size < 4 || memcmp(input.data, "VK01", 4)) {
            fprintf(stderr, "Invalid Vektkove bytecode.\n");
            free(input.data);
            return 1;
        }
        bytecode = input;
        input.data = NULL;
    } else {
        if (!valid_utf8(input.data, input.size) || (input.size && memchr(input.data, '\0', input.size))) {
            fprintf(stderr, "Source must be UTF-8 text without NUL characters.\n");
            free(input.data);
            return 1;
        }
        VkModuleSource expanded = {0};
        if (!vk_modules_expand(source_path, (const char *)input.data, input.size,
                    &expanded, message, sizeof(message))) {
            fprintf(stderr, "%s\n", message);
            free(input.data);
            return 1;
        }
        compiled = vk_compile_source(expanded.source, expanded.length, &bytecode, message, sizeof(message));
        if (!compiled) {
            char *mapped = vk_modules_map_error(&expanded, message);
            if (mapped) { snprintf(message, sizeof(message), "%s", mapped); free(mapped); }
        }
        vk_modules_free(&expanded);
        if (!compiled) {
            fprintf(stderr, "%s\n", message);
            free(input.data);
            free(bytecode.data);
            return 1;
        }
    }
    free(input.data);
#ifdef _WIN32
    const char *runtime_name = "vkport.exe";
#else
    const char *runtime_name = "vkport";
#endif
    int ok = vk_package_create(bytecode.data, bytecode.size, source_path, runtime_path,
            runtime_name, output_path, message, sizeof(message));
    free(bytecode.data);
    if (!ok) {
        fprintf(stderr, "%s\n", message);
        return 1;
    }
    printf("Created %s\n", output_path);
    return 0;
}

/* VKLINK/2 carries authenticated, encrypted UTF-8 text; messages are never evaluated as code. */
#define VK_CHAT_MAX_MESSAGE 16384u
typedef struct { VkSocket socket; crypto_secretstream_xchacha20poly1305_state stream; } VkChatReceiver;

static void vk_socket_close(VkSocket socket) {
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}
static void vk_socket_shutdown(VkSocket socket) {
#ifdef _WIN32
    shutdown(socket, SD_BOTH);
#else
    shutdown(socket, SHUT_RDWR);
#endif
}
static int vk_send_all(VkSocket socket, const void *buffer, size_t length) {
    const char *bytes = (const char *)buffer;
    while (length) {
#ifdef _WIN32
        int sent = send(socket, bytes, (int)(length > INT_MAX ? INT_MAX : length), 0);
#else
        ssize_t sent = send(socket, bytes, length, 0);
#endif
        if (sent <= 0) return 0;
        bytes += sent;
        length -= (size_t)sent;
    }
    return 1;
}
static int vk_recv_all(VkSocket socket, void *buffer, size_t length) {
    char *bytes = (char *)buffer;
    size_t received = 0;
    while (received < length) {
#ifdef _WIN32
        int count = recv(socket, bytes + received, (int)(length - received), 0);
#else
        ssize_t count = recv(socket, bytes + received, length - received, 0);
#endif
        if (count == 0) return received ? -1 : 0;
        if (count < 0) return -1;
        received += (size_t)count;
    }
    return 1;
}
static int vk_send_cipher_frame(VkSocket socket, const unsigned char *cipher, size_t length) {
    if (length > UINT32_MAX) return 0;
    uint32_t size = (uint32_t)length;
    unsigned char header[4] = {(unsigned char)(size >> 24), (unsigned char)(size >> 16), (unsigned char)(size >> 8), (unsigned char)size};
    return vk_send_all(socket, header, sizeof(header)) && vk_send_all(socket, cipher, length);
}
static int vk_send_encrypted(VkSocket socket, crypto_secretstream_xchacha20poly1305_state *stream, const char *text, size_t length, unsigned char tag) {
    if (length > VK_CHAT_MAX_MESSAGE) return 0;
    unsigned char cipher[VK_CHAT_MAX_MESSAGE + crypto_secretstream_xchacha20poly1305_ABYTES];
    unsigned long long cipher_length = 0;
    if (crypto_secretstream_xchacha20poly1305_push(stream, cipher, &cipher_length,
            (const unsigned char *)text, length, NULL, 0, tag) != 0) return 0;
    return vk_send_cipher_frame(socket, cipher, (size_t)cipher_length);
}
static int vk_receive_encrypted(VkSocket socket, crypto_secretstream_xchacha20poly1305_state *stream,
        unsigned char *message, size_t *message_length, unsigned char *tag) {
    unsigned char header[4];
    if (vk_recv_all(socket, header, sizeof(header)) != 1) return 0;
    uint32_t cipher_length = ((uint32_t)header[0] << 24) | ((uint32_t)header[1] << 16) | ((uint32_t)header[2] << 8) | header[3];
    if (cipher_length < crypto_secretstream_xchacha20poly1305_ABYTES ||
            cipher_length > VK_CHAT_MAX_MESSAGE + crypto_secretstream_xchacha20poly1305_ABYTES) return 0;
    unsigned char cipher[VK_CHAT_MAX_MESSAGE + crypto_secretstream_xchacha20poly1305_ABYTES];
    unsigned long long plain_length = 0;
    if (vk_recv_all(socket, cipher, cipher_length) != 1 ||
            crypto_secretstream_xchacha20poly1305_pull(stream, message, &plain_length, tag,
                cipher, cipher_length, NULL, 0) != 0 || plain_length > VK_CHAT_MAX_MESSAGE) return 0;
    *message_length = (size_t)plain_length;
    return 1;
}
static void vk_chat_receive_loop(VkChatReceiver *receiver) {
    for (;;) {
        unsigned char message[VK_CHAT_MAX_MESSAGE + 1], tag = 0;
        size_t length = 0;
        if (!vk_receive_encrypted(receiver->socket, &receiver->stream, message, &length, &tag)) {
            fprintf(stderr, "Encrypted peer message failed authentication or the connection closed.\n");
            break;
        }
        message[length] = '\0';
        if (tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL) break;
        if (!valid_utf8(message, length)) { fprintf(stderr, "Peer sent invalid UTF-8.\n"); break; }
        printf("Peer: %s\n", message);
        fflush(stdout);
    }
}
#ifdef _WIN32
static DWORD WINAPI vk_chat_receiver_thread(LPVOID context) {
    VkChatReceiver *receiver = (VkChatReceiver *)context;
    vk_chat_receive_loop(receiver);
    return 0;
}
#else
static void *vk_chat_receiver_thread(void *context) {
    VkChatReceiver *receiver = (VkChatReceiver *)context;
    vk_chat_receive_loop(receiver);
    return NULL;
}
#endif

static int vk_read_passphrase(char passphrase[1024], const char *environment_name, const char *purpose) {
    const char *environment = getenv(environment_name);
    if (environment) {
        size_t length = strlen(environment);
        if (length < 12 || length >= 1024) { fprintf(stderr, "%s passphrase must be 12 to 1023 bytes.\n", purpose); return 0; }
        memcpy(passphrase, environment, length + 1);
        return 1;
    }
    fprintf(stderr, "%s passphrase (12+ characters): ", purpose);
    fflush(stderr);
#ifdef _WIN32
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD original_mode = 0;
    int hidden = GetConsoleMode(input, &original_mode) != 0;
    if (hidden && !SetConsoleMode(input, original_mode & ~ENABLE_ECHO_INPUT)) { fprintf(stderr, "Could not disable passphrase echo.\n"); return 0; }
    char *result = fgets(passphrase, 1024, stdin);
    if (hidden) { SetConsoleMode(input, original_mode); fputc('\n', stderr); }
#else
    struct termios original_mode, hidden_mode;
    int hidden = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &original_mode) == 0;
    if (hidden) {
        hidden_mode = original_mode; hidden_mode.c_lflag &= (tcflag_t)~ECHO;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden_mode) != 0) { fprintf(stderr, "Could not disable passphrase echo.\n"); return 0; }
    }
    char *result = fgets(passphrase, 1024, stdin);
    if (hidden) { tcsetattr(STDIN_FILENO, TCSAFLUSH, &original_mode); fputc('\n', stderr); }
#endif
    if (!result) { fprintf(stderr, "Could not read passphrase.\n"); return 0; }
    if (strlen(passphrase) == 1023 && passphrase[1022] != '\n') {
        sodium_memzero(passphrase, 1024);
        fprintf(stderr, "%s passphrase must be at most 1022 bytes.\n", purpose);
        return 0;
    }
    passphrase[strcspn(passphrase, "\r\n")] = '\0';
    size_t length = strlen(passphrase);
    if (length < 12) { sodium_memzero(passphrase, 1024); fprintf(stderr, "%s passphrase must be at least 12 bytes.\n", purpose); return 0; }
    return 1;
}

static int vk_game_archive(int argc, char **argv, int encrypting) {
    static const unsigned char magic[8] = {'V', 'K', 'G', 'A', 'M', 'E', '0', '1'};
    enum { HEADER_SIZE = 8 + crypto_pwhash_SALTBYTES + crypto_aead_xchacha20poly1305_ietf_NPUBBYTES };
    if (argc != 4) { fprintf(stderr, "Usage: vk encrypt-game input-archive output | vk decrypt-game input output-archive\n"); return 1; }
    if (sodium_init() < 0) { fprintf(stderr, "libsodium initialization failed.\n"); return 1; }
    Buffer input = {0};
    if (!read_file(argv[2], &input)) { free(input.data); return 1; }
    if ((encrypting && input.size > 64u * 1024u * 1024u - HEADER_SIZE - crypto_aead_xchacha20poly1305_ietf_ABYTES) ||
        (!encrypting && (input.size < HEADER_SIZE + crypto_aead_xchacha20poly1305_ietf_ABYTES || memcmp(input.data, magic, sizeof(magic))))) {
        fprintf(stderr, "Invalid or oversized game archive.\n"); free(input.data); return 1;
    }
    char passphrase[1024] = {0}, confirmation[1024] = {0};
    if (!vk_read_passphrase(passphrase, "VEKTKOVE_GAME_PASSPHRASE", "Game")) { free(input.data); return 1; }
    if (encrypting && !getenv("VEKTKOVE_GAME_PASSPHRASE")) {
        if (!vk_read_passphrase(confirmation, "VEKTKOVE_GAME_PASSPHRASE", "Confirm game") || strcmp(passphrase, confirmation)) {
            fprintf(stderr, "Passphrases do not match.\n"); sodium_memzero(passphrase, sizeof(passphrase)); sodium_memzero(confirmation, sizeof(confirmation)); free(input.data); return 1;
        }
    }
    sodium_memzero(confirmation, sizeof(confirmation));
    unsigned char header[HEADER_SIZE], key[crypto_aead_xchacha20poly1305_ietf_KEYBYTES];
    if (encrypting) { memcpy(header, magic, sizeof(magic)); randombytes_buf(header + sizeof(magic), HEADER_SIZE - sizeof(magic)); }
    else memcpy(header, input.data, HEADER_SIZE);
    if (crypto_pwhash(key, sizeof(key), passphrase, strlen(passphrase), header + sizeof(magic), crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE, crypto_pwhash_ALG_ARGON2ID13) != 0) {
        fprintf(stderr, "Could not derive game encryption key.\n"); sodium_memzero(passphrase, sizeof(passphrase)); free(input.data); return 1;
    }
    sodium_memzero(passphrase, sizeof(passphrase));
    size_t capacity = encrypting ? input.size + crypto_aead_xchacha20poly1305_ietf_ABYTES : input.size - HEADER_SIZE - crypto_aead_xchacha20poly1305_ietf_ABYTES;
    unsigned char *output = malloc(capacity ? capacity : 1);
    unsigned long long output_length = 0;
    int ok = output != NULL;
    if (ok && encrypting) ok = crypto_aead_xchacha20poly1305_ietf_encrypt(output, &output_length, input.data ? input.data : (const unsigned char *)"", input.size, header, sizeof(header), NULL, header + sizeof(magic) + crypto_pwhash_SALTBYTES, key) == 0;
    else if (ok) ok = crypto_aead_xchacha20poly1305_ietf_decrypt(output, &output_length, NULL, input.data + HEADER_SIZE, input.size - HEADER_SIZE, header, sizeof(header), header + sizeof(magic) + crypto_pwhash_SALTBYTES, key) == 0;
    sodium_memzero(key, sizeof(key));
    if (input.data) { sodium_memzero(input.data, input.size); free(input.data); }
    if (!ok) { fprintf(stderr, "Game encryption failed or authentication failed.\n"); if (output) { sodium_memzero(output, capacity); free(output); } return 1; }
#ifdef _WIN32
    int descriptor = _open(argv[3], _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    FILE *file = descriptor < 0 ? NULL : _fdopen(descriptor, "wb");
#else
    int descriptor = open(argv[3], O_WRONLY | O_CREAT | O_EXCL, 0600);
    FILE *file = descriptor < 0 ? NULL : fdopen(descriptor, "wb");
#endif
    if (!file) {
        if (descriptor >= 0) {
#ifdef _WIN32
            _close(descriptor);
#else
            close(descriptor);
#endif
            remove(argv[3]);
        }
        fprintf(stderr, "Could not create output; it may already exist.\n"); sodium_memzero(output, capacity); free(output); return 1;
    }
    ok = (!encrypting || fwrite(header, 1, sizeof(header), file) == sizeof(header)) && fwrite(output, 1, (size_t)output_length, file) == (size_t)output_length;
    if (fclose(file) != 0) ok = 0;
    sodium_memzero(output, capacity); free(output);
    if (!ok) { remove(argv[3]); fprintf(stderr, "Could not write game archive.\n"); return 1; }
    return 0;
}

static int vk_chat_session(VkSocket socket, int server, const char *passphrase) {
    static const char hello[] = "VKLINK/2\n";
    static const char ready[] = "VKLINK/2 OK\n";
    unsigned char salt[crypto_pwhash_SALTBYTES], master[crypto_secretstream_xchacha20poly1305_KEYBYTES];
    unsigned char send_key[crypto_secretstream_xchacha20poly1305_KEYBYTES], receive_key[crypto_secretstream_xchacha20poly1305_KEYBYTES];
    crypto_secretstream_xchacha20poly1305_state sender, receiver;
    VkChatReceiver receiver_context;
    memset(&sender, 0, sizeof(sender)); memset(&receiver, 0, sizeof(receiver)); memset(&receiver_context, 0, sizeof(receiver_context));
    static const char c2s[] = "VKLINK/2 client to server";
    static const char s2c[] = "VKLINK/2 server to client";
    int connected = 0;
    if (server) {
        char peer_hello[sizeof(hello) - 1];
        randombytes_buf(salt, sizeof(salt));
        if (vk_recv_all(socket, peer_hello, sizeof(peer_hello)) != 1 || memcmp(peer_hello, hello, sizeof(peer_hello)) ||
                !vk_send_all(socket, ready, sizeof(ready) - 1) || !vk_send_all(socket, salt, sizeof(salt))) {
            fprintf(stderr, "Peer does not speak VKLINK/2.\n");
            goto finish;
        }
    } else {
        char response[sizeof(ready) - 1];
        if (!vk_send_all(socket, hello, sizeof(hello) - 1) || vk_recv_all(socket, response, sizeof(response)) != 1 ||
                memcmp(response, ready, sizeof(response)) || vk_recv_all(socket, salt, sizeof(salt)) != 1) {
            fprintf(stderr, "Peer does not speak VKLINK/2.\n");
            goto finish;
        }
    }
    if (crypto_pwhash(master, sizeof(master), passphrase, strlen(passphrase), salt,
                crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE,
                crypto_pwhash_ALG_ARGON2ID13) != 0) {
        fprintf(stderr, "Could not derive the VKLINK encryption key.\n");
        goto finish;
    }
    {
    const char *send_label = server ? s2c : c2s;
    const char *receive_label = server ? c2s : s2c;
    if (crypto_generichash(send_key, sizeof(send_key), (const unsigned char *)send_label, strlen(send_label), master, sizeof(master)) != 0 ||
            crypto_generichash(receive_key, sizeof(receive_key), (const unsigned char *)receive_label, strlen(receive_label), master, sizeof(master)) != 0) {
        fprintf(stderr, "Could not derive VKLINK session keys.\n");
        sodium_memzero(master, sizeof(master));
        goto finish;
    }
    sodium_memzero(master, sizeof(master));
    unsigned char send_header[crypto_secretstream_xchacha20poly1305_HEADERBYTES];
    unsigned char receive_header[crypto_secretstream_xchacha20poly1305_HEADERBYTES];
    if (crypto_secretstream_xchacha20poly1305_init_push(&sender, send_header, send_key) != 0 ||
            !vk_send_all(socket, send_header, sizeof(send_header)) ||
            vk_recv_all(socket, receive_header, sizeof(receive_header)) != 1 ||
            crypto_secretstream_xchacha20poly1305_init_pull(&receiver, receive_header, receive_key) != 0) {
        fprintf(stderr, "VKLINK encryption setup failed.\n");
        sodium_memzero(send_key, sizeof(send_key)); sodium_memzero(receive_key, sizeof(receive_key));
        goto finish;
    }
    sodium_memzero(send_key, sizeof(send_key)); sodium_memzero(receive_key, sizeof(receive_key));
    static const char auth[] = "VKLINK/2 authenticated";
    if (!vk_send_encrypted(socket, &sender, auth, sizeof(auth) - 1, crypto_secretstream_xchacha20poly1305_TAG_MESSAGE)) {
        fprintf(stderr, "VKLINK authentication failed.\n");
        goto finish;
    }
    unsigned char auth_message[VK_CHAT_MAX_MESSAGE + 1], auth_tag = 0;
    size_t auth_length = 0;
    if (!vk_receive_encrypted(socket, &receiver, auth_message, &auth_length, &auth_tag) ||
            auth_length != sizeof(auth) - 1 || memcmp(auth_message, auth, auth_length) ||
            auth_tag != crypto_secretstream_xchacha20poly1305_TAG_MESSAGE) {
        fprintf(stderr, "Passphrase mismatch or VKLINK authentication failed.\n");
        goto finish;
    }
    connected = 1;
    fprintf(stderr, "Connected using encrypted VKLINK/2 (UTF-8 text only). Enter a message; Ctrl-D/Ctrl-Z ends the chat.\n");
    receiver_context.socket = socket;
    memcpy(&receiver_context.stream, &receiver, sizeof(receiver));
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, vk_chat_receiver_thread, &receiver_context, 0, NULL);
    if (!thread) { fprintf(stderr, "Could not start chat receiver.\n"); goto finish; }
#else
    pthread_t thread;
    if (pthread_create(&thread, NULL, vk_chat_receiver_thread, &receiver_context) != 0) { fprintf(stderr, "Could not start chat receiver.\n"); goto finish; }
#endif
    char *line = malloc(VK_CHAT_MAX_MESSAGE + 3);
    if (!line) {
        vk_socket_shutdown(socket);
#ifdef _WIN32
        WaitForSingleObject(thread, INFINITE); CloseHandle(thread);
#else
        pthread_join(thread, NULL);
#endif
        goto finish;
    }
    while (fgets(line, VK_CHAT_MAX_MESSAGE + 3, stdin)) {
        size_t length = strlen(line);
        int terminated = length && line[length - 1] == '\n';
        if (terminated) line[--length] = '\0';
        if (length && line[length - 1] == '\r') line[--length] = '\0';
        if (!terminated && !feof(stdin)) {
            int character;
            while ((character = getchar()) != '\n' && character != EOF) {}
            fprintf(stderr, "Message exceeds the %u-byte limit and was discarded.\n", VK_CHAT_MAX_MESSAGE);
            continue;
        }
        if (!valid_utf8((const unsigned char *)line, length)) { fprintf(stderr, "Message is not valid UTF-8.\n"); continue; }
        if (!vk_send_encrypted(socket, &sender, line, length, crypto_secretstream_xchacha20poly1305_TAG_MESSAGE)) break;
        if (length) { printf("You: %s\n", line); fflush(stdout); }
    }
    vk_send_encrypted(socket, &sender, "", 0, crypto_secretstream_xchacha20poly1305_TAG_FINAL);
    free(line);
    vk_socket_shutdown(socket);
#ifdef _WIN32
    WaitForSingleObject(thread, INFINITE); CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
    }
finish:
    vk_socket_close(socket);
    sodium_memzero(master, sizeof(master));
    sodium_memzero(send_key, sizeof(send_key));
    sodium_memzero(receive_key, sizeof(receive_key));
    sodium_memzero(&sender, sizeof(sender));
    sodium_memzero(&receiver, sizeof(receiver));
    sodium_memzero(&receiver_context, sizeof(receiver_context));
    return connected ? 0 : 1;
}

static int vk_chat(int argc, char **argv) {
    if (argc != 5 || (strcmp(argv[2], "listen") && strcmp(argv[2], "connect"))) {
        fprintf(stderr, "Usage: vk chat listen <bind-address> <port> | vk chat connect <host> <port>\n");
        return 1;
    }
    char *end = NULL;
    unsigned long port = strtoul(argv[4], &end, 10);
    if (!end || *end || port == 0 || port > 65535) { fprintf(stderr, "Port must be from 1 to 65535.\n"); return 1; }
    if (sodium_init() < 0) { fprintf(stderr, "libsodium initialization failed.\n"); return 1; }
    char passphrase[1024] = {0};
    if (!vk_read_passphrase(passphrase, "VEKTKOVE_CHAT_PASSPHRASE", "VKLINK")) return 1;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) { fprintf(stderr, "Winsock startup failed.\n"); return 1; }
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_text[8]; snprintf(port_text, sizeof(port_text), "%lu", port);
    struct addrinfo *addresses = NULL;
    int error = getaddrinfo(argv[3], port_text, &hints, &addresses);
    if (error != 0) {
#ifdef _WIN32
        fprintf(stderr, "Could not resolve address (error %d).\n", error);
        WSACleanup();
#else
        fprintf(stderr, "Could not resolve address: %s\n", gai_strerror(error));
#endif
        sodium_memzero(passphrase, sizeof(passphrase));
        return 1;
    }
    VkSocket peer_socket = VK_INVALID_SOCKET;
    int listening = !strcmp(argv[2], "listen");
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        peer_socket = (VkSocket)socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (peer_socket == VK_INVALID_SOCKET) continue;
        if (listening) {
            int reuse = 1;
            setsockopt(peer_socket, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
            if (bind(peer_socket, address->ai_addr, (int)address->ai_addrlen) == 0 && listen(peer_socket, 1) == 0) break;
        } else if (connect(peer_socket, address->ai_addr, (int)address->ai_addrlen) == 0) break;
        vk_socket_close(peer_socket); peer_socket = VK_INVALID_SOCKET;
    }
    freeaddrinfo(addresses);
    if (peer_socket == VK_INVALID_SOCKET) {
        fprintf(stderr, "Could not %s %s:%s.\n", listening ? "listen on" : "connect to", argv[3], port_text);
#ifdef _WIN32
        WSACleanup();
#endif
    sodium_memzero(passphrase, sizeof(passphrase));
        return 1;
    }
    if (listening) {
    fprintf(stderr, "Waiting for one encrypted VKLINK/2 peer on %s:%s.\n", argv[3], port_text);
        VkSocket peer = (VkSocket)accept(peer_socket, NULL, NULL);
        vk_socket_close(peer_socket);
        if (peer == VK_INVALID_SOCKET) {
            fprintf(stderr, "Accept failed.\n");
#ifdef _WIN32
            WSACleanup();
#endif
            sodium_memzero(passphrase, sizeof(passphrase));
            return 1;
        }
        peer_socket = peer;
    }
    int result = vk_chat_session(peer_socket, listening, passphrase);
    sodium_memzero(passphrase, sizeof(passphrase));
#ifdef _WIN32
    WSACleanup();
#endif
    return result;
}

int main(int argc, char **argv) {
    if (argc == 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) {
        puts("Vektkove " VK_VERSION);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "run-python"))
        return vk_python_run(argv[0], argc - 2, &argv[2]);
    if (argc > 1 && !strcmp(argv[1], "install")) {
        if (argc != 3) {
            fprintf(stderr, "Usage: vk install id\n");
            return 2;
        }
        return vk_python_install_extra(argv[0], argv[2], VK_EXTRAS_VERSION);
    }
    if (argc >= 3 && !strcmp(argv[1], "/createai")) {
        const char *name = argv[2];
        const char *mode = argc >= 4 ? argv[3] : "trained";
        int valid_name = name[0] != '\0' && strlen(name) <= 200;
        for (const unsigned char *character = (const unsigned char *)name; *character; character++) {
            if (!isalnum(*character) && *character != '_' && *character != '-') valid_name = 0;
        }
        if (!valid_name || (strcmp(mode, "trained") != 0 && strcmp(mode, "manual") != 0) || argc > 5) {
            fprintf(stderr, "Usage: /createai name trained|manual [payload]\n");
            return 1;
        }
        cJSON *profile = cJSON_CreateObject();
        cJSON_AddStringToObject(profile, "name", name);
        cJSON_AddStringToObject(profile, "mode", mode);
        cJSON_AddStringToObject(profile, !strcmp(mode, "manual") ? "code" : "training", argc >= 5 ? argv[4] : "");
        char *json = cJSON_PrintUnformatted(profile);
        cJSON_Delete(profile);
        char path[4096];
        const char *home = getenv("HOME");
#ifdef _WIN32
        const char *drive = getenv("USERPROFILE");
        if (home) snprintf(path, sizeof(path), "%s\\.vektkove\\local-ai", home);
        else if (drive) snprintf(path, sizeof(path), "%s\\.vektkove\\local-ai", drive);
        else snprintf(path, sizeof(path), ".vektkove\\local-ai");
#else
        snprintf(path, sizeof(path), "%s/.vektkove/local-ai", home ? home : ".");
#endif
#ifdef _WIN32
        _mkdir(path);
#else
        mkdir(path, 0700);
#endif
#ifdef _WIN32
        snprintf(path + strlen(path), sizeof(path) - strlen(path), "\\%s.vkai.json", name);
#else
        snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.vkai.json", name);
#endif
        FILE *file = fopen(path, "wb");
        int ok = json && file && fwrite(json, 1, strlen(json), file) == strlen(json) && fclose(file) == 0;
        if (!ok && file) fclose(file);
        cJSON_free(json);
        if (!ok) { fprintf(stderr, "Could not create local AI profile.\n"); return 1; }
        printf("Local AI profile created on this device: %s\n", path);
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        puts("Vektkove " VK_VERSION "\nUsage: vk run file.vk|file.vkb [--emulate]\n       vk run file.vebr --key-file keyfile [--emulate]\n       vk run-python file.py [arguments ...]\n       vk install id\n       vk compile file.vk out.vkb\n       vk compile file.vk out.vebr --key-file keyfile\n       vk package file.vk|file.vkb output.zip\n       vk keygen keyfile\n       vk check file.vk\n       vk ast file.vk\n       vk score file.vk\n       vk transpile-python file.py [out.vk]\n       vk transpile-c file.c [out.vk]\n       vk transpile-cpp file.cpp [out.vk]\n       vk transpile-java file.java [out.vk]\n       vk transpile-lua file.lua [out.vk]\n       vk encode FORMAT [input|-] [output|-]\n       vk decode FORMAT [input|-] [output|-]\n       vk /createai NAME trained|manual [payload]\n       vk encrypt-game archive output\n       vk decrypt-game input archive\n       vk formats\n       vk keyword-count\n       vk chat listen|connect address port\n       vk --version\n\nUse run-python for full CPython behavior. Use install ID to add a Vektkove extra to the current project's isolated Python environment. Extra installers may install third-party code and packages. transpile-python remains a documented subset translator. .vebr files use authenticated encryption; keep the separate key file private and backed up.\n/createai stores local training text or manual code in ~/.vektkove/local-ai. UI programs can use --emulate in an SDL3-enabled build; see EMULATOR.md for supported features.");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "package"))
        return package_command(argv[2], argv[3], argv[0]);
    if (argc == 3 && !strcmp(argv[1], "keygen")) {
        char message[512] = "";
        if (!vk_bytecode_keygen(argv[2], message, sizeof(message))) {
            fprintf(stderr, "%s\n", message);
            return 1;
        }
        puts("Created a 32-byte bytecode key. Store it separately from .vebr files.");
        return 0;
    }
    if (argc >= 3 && argc <= 4 &&
            (!strcmp(argv[1], "transpile-python") || !strcmp(argv[1], "transpile-c") ||
             !strcmp(argv[1], "transpile-cpp") || !strcmp(argv[1], "transpile-java") ||
             !strcmp(argv[1], "transpile-lua"))) {
        if (!strcmp(argv[1], "transpile-python"))
            vk_python_prompt_install_if_missing();
        Buffer python = {0};
        if (!read_file(argv[2], &python)) return 1;
        if (!valid_utf8(python.data, python.size) || (python.size && memchr(python.data, '\0', python.size))) {
            free(python.data);
            fprintf(stderr, "Python source must be UTF-8 text without NUL characters.\n");
            return 1;
        }
        char *generated = NULL;
        size_t generated_length = 0;
        char message[512] = "";
        const char *language = !strcmp(argv[1], "transpile-c") ? "c" :
                !strcmp(argv[1], "transpile-cpp") ? "cpp" :
                !strcmp(argv[1], "transpile-java") ? "java" :
                !strcmp(argv[1], "transpile-lua") ? "lua" : NULL;
        int translated = language ?
                vklang_transpile(language, (const char *)python.data, python.size, &generated,
                    &generated_length, message, sizeof(message)) :
                vkpy_transpile((const char *)python.data, python.size, &generated,
                    &generated_length, message, sizeof(message));
        free(python.data);
        if (!translated) { fprintf(stderr, "%s\n", message); return 1; }
        Buffer validation = {0};
        if (!vk_compile_source(generated, generated_length, &validation, message, sizeof(message))) {
            free(validation.data);
            free(generated);
            fprintf(stderr, "%s\n", message);
            return 1;
        }
        free(validation.data);
        int written = 1;
        if (argc == 4) {
            FILE *file = fopen(argv[3], "wb");
            if (!file) { perror(argv[3]); written = 0; }
            else {
                written = fwrite(generated, 1, generated_length, file) == generated_length;
                if (fclose(file) != 0) written = 0;
            }
        } else if (generated_length && fwrite(generated, 1, generated_length, stdout) != generated_length) written = 0;
        free(generated);
        if (!written) { fprintf(stderr, "Could not write translated Vektkove source.\n"); return 1; }
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "formats")) { puts(vkc_format_list()); return 0; }
    if (argc >= 3 && argc <= 5 && (!strcmp(argv[1], "encode") || !strcmp(argv[1], "decode")))
        return vkc_cli(!strcmp(argv[1], "encode"), argv[2], argc > 3 ? argv[3] : NULL, argc > 4 ? argv[4] : NULL);
    if (argc > 1 && !strcmp(argv[1], "chat")) return vk_chat(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "encrypt-game") || !strcmp(argv[1], "decrypt-game"))) return vk_game_archive(argc, argv, !strcmp(argv[1], "encrypt-game"));
    if (argc == 2 && !strcmp(argv[1], "keyword-count")) {
        size_t base = 0;
        for (size_t i = 0; i < DEFINITION_COUNT; i++) {
            size_t aliases = 0;
            for (const char *p = definitions[i].aliases; *p; p++) if (p == definitions[i].aliases || p[-1] == ' ') aliases++;
            base += aliases * ((definitions[i].opcode == OP_ADD || definitions[i].opcode == OP_IMPORT) ? 1 : 4);
        }
        printf("%zu\n", base);
        return 0;
    }
    int compile_action = !strcmp(argv[1], "compile");
    int run_action = !strcmp(argv[1], "run");
    int emulate_ui = 0;
    const char *key_file = NULL;
    if (compile_action) {
        if (argc == 6 && !strcmp(argv[4], "--key-file")) key_file = argv[5];
        else if (argc != 4) {
            fprintf(stderr, "Usage: vk compile source.vk output.vkb|output.vebr [--key-file keyfile]\n");
            return 1;
        }
    } else if (run_action) {
        for (int argument = 3; argument < argc; argument++) {
            if (!strcmp(argv[argument], "--emulate")) emulate_ui = 1;
            else if (!strcmp(argv[argument], "--key-file") && argument + 1 < argc && !key_file)
                key_file = argv[++argument];
            else {
                fprintf(stderr, "Usage: vk run file.vk|file.vkb|file.vebr [--key-file keyfile] [--emulate]\n");
                return 1;
            }
        }
    } else if (argc != 3 || (strcmp(argv[1], "check") && strcmp(argv[1], "ast") && strcmp(argv[1], "score"))) {
        fprintf(stderr, "Usage: vk run file.vk|file.vkb | vk run file.vebr --key-file keyfile | vk compile source.vk output.vkb|output.vebr [--key-file keyfile] | vk check file.vk | vk ast file.vk | vk score file.vk\n");
        return 1;
    }
    const char *output_dot = compile_action ? strrchr(argv[3], '.') : NULL;
    int encrypted_output = output_dot && !strcasecmp(output_dot, ".vebr");
    if (compile_action && encrypted_output != (key_file != NULL)) {
        fprintf(stderr, encrypted_output ? "Compiling .vebr requires --key-file KEYFILE. Create a key with vk keygen KEYFILE.\n" : "--key-file is only used when compiling .vebr bytecode.\n");
        return 1;
    }
    Buffer input = {0}; char message[512] = "";
    if (!read_file(argv[2], &input)) return 1;
    Buffer bytecode = {0};
    char *expanded_ast_source = NULL;
    const char *dot = strrchr(argv[2], '.');
    int encrypted_input = vk_bytecode_is_encrypted(input.data, input.size) || (dot && !strcasecmp(dot, ".vebr"));
    if (encrypted_input) {
        if (!run_action) {
            fprintf(stderr, ".vebr files can only be used with vk run.\n");
            free(input.data);
            return 1;
        }
        if (!key_file) {
            fprintf(stderr, "Running encrypted bytecode requires --key-file KEYFILE.\n");
            free(input.data);
            return 1;
        }
        unsigned char key[VK_BYTECODE_KEYBYTES] = {0};
        unsigned char *decrypted = NULL;
        size_t decrypted_size = 0;
        if (!vk_bytecode_read_key(key_file, key, message, sizeof(message))) {
            fprintf(stderr, "%s\n", message);
            free(input.data);
            return 1;
        }
        int ok = vk_bytecode_decrypt(input.data, input.size, key, &decrypted, &decrypted_size,
                message, sizeof(message));
        vk_bytecode_clear(key, sizeof(key));
        free(input.data);
        input.data = NULL;
        if (!ok) {
            fprintf(stderr, "%s\n", message);
            return 1;
        }
        bytecode.data = decrypted;
        bytecode.size = decrypted_size;
    } else if (key_file && !compile_action) {
        fprintf(stderr, "--key-file is only used when running .vebr bytecode.\n");
        free(input.data);
        return 1;
    } else if (dot && !strcasecmp(dot, ".vkb") && run_action) { bytecode = input; input.data = NULL; }
    else {
        if (!valid_utf8(input.data ? input.data : (const unsigned char *)"", input.size)) { fprintf(stderr, "Source must be UTF-8 text.\n"); return 1; }
        VkModuleSource expanded = {0};
        if (!vk_modules_expand(argv[2], (const char *)input.data, input.size, &expanded, message, sizeof(message))) {
            if (!strcmp(argv[1], "score")) { free(input.data); puts("0"); return 0; }
            fprintf(stderr, "%s\n", message);
            free(input.data);
            return 1;
        }
        int compiled = vk_compile_source(expanded.source, expanded.length, &bytecode, message, sizeof(message));
        if (!compiled) {
            char *mapped = vk_modules_map_error(&expanded, message);
            if (mapped) { snprintf(message, sizeof(message), "%s", mapped); free(mapped); }
        }
        if (!strcmp(argv[1], "ast")) expanded_ast_source = copy_text(expanded.source, expanded.length);
        vk_modules_free(&expanded);
        if (!compiled) {
            if (!strcmp(argv[1], "score")) { free(input.data); free(bytecode.data); puts("0"); return 0; }
            fprintf(stderr, "%s\n", message); free(input.data); free(bytecode.data); return 1;
        }
    }
    if (!strcmp(argv[1], "score")) { free(input.data); free(bytecode.data); puts("1"); return 0; }
    if (!strcmp(argv[1], "ast")) {
        char *source = expanded_ast_source ? expanded_ast_source :
            copy_text((const char *)(input.data ? input.data : (const unsigned char *)""), input.size);
        char *tree = source ? vk_ai_code_tree(bytecode.data, bytecode.size, source, message, sizeof(message)) : NULL;
        free(source); free(input.data); free(bytecode.data);
        if (!tree) { fprintf(stderr, "%s\n", message[0] ? message : "Out of memory."); return 1; }
        puts(tree); free(tree); return 0;
    }
    free(input.data);
    if (!strcmp(argv[1], "check")) { free(bytecode.data); puts("Syntax OK"); return 0; }
    if (compile_action) {
        unsigned char key[VK_BYTECODE_KEYBYTES] = {0};
        unsigned char *encrypted = NULL;
        size_t encrypted_size = 0;
        const unsigned char *output_data = bytecode.data;
        size_t output_size = bytecode.size;
        if (encrypted_output) {
            if (!vk_bytecode_read_key(key_file, key, message, sizeof(message))) {
                fprintf(stderr, "%s\n", message);
                free(bytecode.data);
                return 1;
            }
            int encrypted_ok = vk_bytecode_encrypt(bytecode.data, bytecode.size, key, &encrypted,
                    &encrypted_size, message, sizeof(message));
            vk_bytecode_clear(key, sizeof(key));
            if (!encrypted_ok) {
                fprintf(stderr, "%s\n", message);
                free(bytecode.data);
                return 1;
            }
            output_data = encrypted;
            output_size = encrypted_size;
        }
        FILE *file = fopen(argv[3], "wb");
        int ok = file && fwrite(output_data, 1, output_size, file) == output_size;
        if (file && fclose(file) != 0) ok = 0;
        if (!ok) perror(argv[3]);
        vk_bytecode_clear(encrypted, encrypted_size);
        free(encrypted);
        free(bytecode.data);
        return ok ? 0 : 1;
    }
    Buffer output = {0}; size_t ui_total = 0;
    int ok = vk_runtime_execute(bytecode.data, bytecode.size, &output, message, sizeof(message), &ui_total, emulate_ui);
    /* Like the macOS engine, a failed program produces no output, only the error. */
    if (ok && output.size) fwrite(output.data, 1, output.size, stdout);
    if (!ok) fprintf(stderr, "%s\n", message);
    else if (ui_total && !emulate_ui) fprintf(stderr, "UI instructions require the Vektkove app or the --emulate option in an SDL3-enabled build.\n");
    free(output.data);
    if (encrypted_input) vk_bytecode_clear(bytecode.data, bytecode.size);
    free(bytecode.data);
    return ok ? 0 : 1;
}
