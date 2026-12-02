#import "VKEngine.h"
#include "portable/vkcodec.h"
#include "portable/vkcrypto.h"
#include "portable/vkai.h"
#include "portable/vkpy.h"
#include "portable/vkpython.h"
#include "portable/vkpackage.h"
#include "portable/vklang.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_VERSION "2.1.1"

static int fail(NSString *message) {
    fprintf(stderr, "%s\n", message.UTF8String);
    return 1;
}

int main(int argc, char *argv[]) {
    @autoreleasepool {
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
            return vk_python_install_extra(argv[0], argv[2], VK_VERSION);
        }
        if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
            puts("Vektkove " VK_VERSION "\nUsage: vk run file.vk|file.vkb\n       vk run file.vebr --key-file keyfile\n       vk run-python file.py [arguments ...]\n       vk install id\n       vk compile file.vk out.vkb\n       vk compile file.vk out.vebr --key-file keyfile\n       vk package file.vk|file.vkb output.zip\n       vk keygen keyfile\n       vk check file.vk\n       vk ast file.vk\n       vk score file.vk\n       vk transpile-python file.py [out.vk]\n       vk transpile-c file.c [out.vk]\n       vk transpile-cpp file.cpp [out.vk]\n       vk transpile-java file.java [out.vk]\n       vk transpile-lua file.lua [out.vk]\n       vk encode FORMAT [input|-] [output|-]\n       vk decode FORMAT [input|-] [output|-]\n       vk /createai NAME trained|manual [payload]\n       vk formats\n       vk keywords\n       vk --version\n\nUse run-python for full CPython behavior. Use install ID to add a Vektkove extra to the current project's isolated Python environment. Extra installers may install third-party code and packages. transpile-python remains a documented subset translator. .vebr files use authenticated encryption; keep the separate key file private and backed up.\n/createai stores local training text or manual code in ~/.vektkove/local-ai. UI instructions are validated but require the macOS app to display.");
            return 0;
        }
        if (argc == 4 && !strcmp(argv[1], "package")) {
            NSString *sourcePath = [NSString stringWithUTF8String:argv[2]];
            NSString *outputPath = [NSString stringWithUTF8String:argv[3]];
            NSString *sourceExtension = sourcePath.pathExtension.lowercaseString;
            if (![sourceExtension isEqualToString:@"vk"] && ![sourceExtension isEqualToString:@"vkb"])
                return fail(@"Package input must be a .vk source or .vkb bytecode file.");
            if (![outputPath.pathExtension.lowercaseString isEqualToString:@"zip"])
                return fail(@"Package output must use the .zip extension.");
            NSError *fileError = nil;
            NSData *input = [NSData dataWithContentsOfFile:sourcePath options:0 error:&fileError];
            if (!input) return fail(fileError.localizedDescription);
            NSData *bytecode = nil;
            NSString *compileError = nil;
            if ([sourceExtension isEqualToString:@"vkb"]) {
                if (input.length < 4 || memcmp(input.bytes, "VK01", 4))
                    return fail(@"Invalid Vektkove bytecode.");
                bytecode = input;
            } else {
                NSString *source = [[NSString alloc] initWithData:input encoding:NSUTF8StringEncoding];
                if (!source || (input.length && memchr(input.bytes, '\0', input.length)))
                    return fail(@"Source must be UTF-8 text without NUL characters.");
                bytecode = [VKEngine compile:source sourcePath:sourcePath error:&compileError];
                if (!bytecode) return fail(compileError ?: @"Could not compile package source.");
            }
            char message[512] = {0};
            if (!vk_package_create(bytecode.bytes, bytecode.length, sourcePath.fileSystemRepresentation,
                        argv[0], "vk", outputPath.fileSystemRepresentation, message, sizeof(message)))
                return fail([NSString stringWithUTF8String:message] ?: @"Could not create ZIP package.");
            printf("Created %s\n", outputPath.UTF8String);
            return 0;
        }
        if (argc == 3 && !strcmp(argv[1], "keygen")) {
            char message[512] = {0};
            if (!vk_bytecode_keygen(argv[2], message, sizeof(message)))
                return fail([NSString stringWithUTF8String:message] ?: @"Could not create bytecode key.");
            puts("Created a 32-byte bytecode key. Store it separately from .vebr files.");
            return 0;
        }
        if (argc >= 3 && !strcmp(argv[1], "/createai")) {
            NSString *name = [NSString stringWithUTF8String:argv[2]];
            NSString *mode = argc >= 4 ? [NSString stringWithUTF8String:argv[3]] : @"trained";
            NSString *payload = argc >= 5 ? [NSString stringWithUTF8String:argv[4]] : @"";
            NSCharacterSet *invalidNameCharacters = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"] invertedSet];
            if (!name.length || name.length > 200 || [name rangeOfCharacterFromSet:invalidNameCharacters].location != NSNotFound ||
                (! [mode isEqualToString:@"trained"] && ![mode isEqualToString:@"manual"]) || argc > 5) {
                return fail(@"Usage: vk /createai NAME trained|manual [payload]");
            }
            NSString *directory = [NSHomeDirectory() stringByAppendingPathComponent:@".vektkove/local-ai"];
            NSError *directoryError = nil;
            if (![[NSFileManager defaultManager] createDirectoryAtPath:directory withIntermediateDirectories:YES attributes:nil error:&directoryError]) return fail(directoryError.localizedDescription);
            NSMutableDictionary *profile = [@{ @"name": name, @"mode": mode, @"updatedAt": [NSDate date].description } mutableCopy];
            profile[[mode isEqualToString:@"manual"] ? @"code" : @"training"] = payload;
            NSData *json = [NSJSONSerialization dataWithJSONObject:profile options:NSJSONWritingPrettyPrinted error:nil];
            NSString *path = [directory stringByAppendingPathComponent:[name stringByAppendingPathExtension:@"vkai.json"]];
            if (!json || ![json writeToFile:path atomically:YES]) return fail(@"Could not create local AI profile.");
            puts("Local AI profile created on this device.");
            printf("%s\n", path.UTF8String);
            return 0;
        }
        if (argc == 2 && !strcmp(argv[1], "formats")) { puts(vkc_format_list()); return 0; }
        if (argc >= 3 && argc <= 5 && (!strcmp(argv[1], "encode") || !strcmp(argv[1], "decode")))
            return vkc_cli(!strcmp(argv[1], "encode"), argv[2], argc > 3 ? argv[3] : NULL, argc > 4 ? argv[4] : NULL);
        if (argc == 2 && !strcmp(argv[1], "keywords")) {
            for (NSUInteger index = 0; index < [VKEngine keywordCount]; index++) printf("%s\n", [VKEngine keywordAtIndex:index].UTF8String);
            return 0;
        }
        if (argc >= 3 && argc <= 4 &&
            (!strcmp(argv[1], "transpile-python") || !strcmp(argv[1], "transpile-c") ||
             !strcmp(argv[1], "transpile-cpp") || !strcmp(argv[1], "transpile-java") ||
             !strcmp(argv[1], "transpile-lua"))) {
            if (!strcmp(argv[1], "transpile-python"))
                vk_python_prompt_install_if_missing();
            NSString *sourcePath = [NSString stringWithUTF8String:argv[2]];
            NSError *fileError = nil;
            NSData *sourceData = [NSData dataWithContentsOfFile:sourcePath options:0 error:&fileError];
            if (!sourceData) return fail(fileError.localizedDescription);
            NSString *source = [[NSString alloc] initWithData:sourceData encoding:NSUTF8StringEncoding];
            if (!source || (sourceData.length && memchr(sourceData.bytes, '\0', sourceData.length)))
                return fail(@"Python source must be UTF-8 text without NUL characters.");
            char message[512] = {0};
            char *generated = NULL;
            size_t generatedLength = 0;
            const char *language = !strcmp(argv[1], "transpile-c") ? "c" :
                    !strcmp(argv[1], "transpile-cpp") ? "cpp" :
                    !strcmp(argv[1], "transpile-java") ? "java" :
                    !strcmp(argv[1], "transpile-lua") ? "lua" : NULL;
            int translated = language ?
                    vklang_transpile(language, sourceData.bytes, sourceData.length,
                            &generated, &generatedLength, message, sizeof(message)) :
                    vkpy_transpile(sourceData.bytes, sourceData.length,
                            &generated, &generatedLength, message, sizeof(message));
            if (!translated)
                return fail([NSString stringWithUTF8String:message] ?: @"Source translation failed.");
            NSString *generatedSource = [[NSString alloc] initWithBytes:generated length:generatedLength encoding:NSUTF8StringEncoding];
            if (!generatedSource) { free(generated); return fail(@"Python translation produced invalid UTF-8."); }
            NSString *compileError = nil;
            if (![VKEngine compile:generatedSource error:&compileError]) {
                free(generated);
                return fail(compileError ?: @"Translated Vektkove source did not compile.");
            }
            BOOL written = YES;
            if (argc == 4) {
                NSData *generatedData = [NSData dataWithBytes:generated length:generatedLength];
                written = [generatedData writeToFile:[NSString stringWithUTF8String:argv[3]] options:NSDataWritingAtomic error:&fileError];
            } else if (generatedLength && fwrite(generated, 1, generatedLength, stdout) != generatedLength) {
                written = NO;
            }
            free(generated);
            if (!written) return fail(fileError.localizedDescription ?: @"Could not write translated Vektkove source.");
            return 0;
        }
        if (argc < 3 || argc > 6) return fail(@"Usage: vk run file.vk|file.vkb | vk run file.vebr --key-file keyfile | vk compile file.vk out.vkb | vk compile file.vk out.vebr --key-file keyfile | vk keygen keyfile");
        NSString *action = [NSString stringWithUTF8String:argv[1]];
        NSString *path = [NSString stringWithUTF8String:argv[2]];
        if (![action isEqualToString:@"run"] && ![action isEqualToString:@"compile"] && ![action isEqualToString:@"check"] && ![action isEqualToString:@"ast"] && ![action isEqualToString:@"score"]) return fail(@"Unknown action. Use run, compile, check, ast, score, transpile-python, or keywords.");
        const char *keyFile = NULL;
        if ([action isEqualToString:@"compile"]) {
            if (argc == 6 && !strcmp(argv[4], "--key-file")) keyFile = argv[5];
            else if (argc != 4) return fail(@"Usage: vk compile source.vk output.vkb|output.vebr [--key-file keyfile]");
        } else if ([action isEqualToString:@"run"]) {
            if (argc == 5 && !strcmp(argv[3], "--key-file")) keyFile = argv[4];
            else if (argc != 3) return fail(@"Usage: vk run file.vk|file.vkb|file.vebr [--key-file keyfile]");
        } else if (argc != 3) {
            return fail(@"Incorrect number of arguments.");
        }
        BOOL encryptedOutput = [action isEqualToString:@"compile"] &&
                [[NSString stringWithUTF8String:argv[3]].pathExtension.lowercaseString isEqualToString:@"vebr"];
        if ([action isEqualToString:@"compile"] && encryptedOutput != (keyFile != NULL))
            return fail(encryptedOutput ? @"Compiling .vebr requires --key-file KEYFILE. Create a key with vk keygen KEYFILE." : @"--key-file is only used when compiling .vebr bytecode.");
        NSError *fileError = nil;
        NSData *input = [NSData dataWithContentsOfFile:path options:0 error:&fileError];
        if (!input) return fail(fileError.localizedDescription);
        NSString *error = nil;
        NSData *bytecode = nil;
        BOOL encryptedInput = vk_bytecode_is_encrypted(input.bytes, input.length) ||
                [path.pathExtension.lowercaseString isEqualToString:@"vebr"];
        NSMutableData *decryptedBytecode = nil;
        if (encryptedInput) {
            if (![action isEqualToString:@"run"]) return fail(@".vebr files can only be used with vk run.");
            if (!keyFile) return fail(@"Running encrypted bytecode requires --key-file KEYFILE.");
            unsigned char key[VK_BYTECODE_KEYBYTES] = {0};
            unsigned char *decrypted = NULL;
            size_t decryptedLength = 0;
            char message[512] = {0};
            if (!vk_bytecode_read_key(keyFile, key, message, sizeof(message)))
                return fail([NSString stringWithUTF8String:message] ?: @"Could not read bytecode key.");
            int ok = vk_bytecode_decrypt(input.bytes, input.length, key, &decrypted, &decryptedLength,
                    message, sizeof(message));
            vk_bytecode_clear(key, sizeof(key));
            if (!ok) return fail([NSString stringWithUTF8String:message] ?: @"Could not decrypt bytecode.");
            decryptedBytecode = [NSMutableData dataWithBytes:decrypted length:decryptedLength];
            vk_bytecode_clear(decrypted, decryptedLength);
            free(decrypted);
            bytecode = decryptedBytecode;
        } else if (keyFile && [action isEqualToString:@"run"]) {
            return fail(@"--key-file is only used when running .vebr bytecode.");
        } else if ([path.pathExtension.lowercaseString isEqualToString:@"vkb"] && [action isEqualToString:@"run"]) bytecode = input;
        else {
            NSString *source = [[NSString alloc] initWithData:input encoding:NSUTF8StringEncoding];
            if (!source) return fail(@"Source must be UTF-8 text.");
            bytecode = [VKEngine compile:source sourcePath:path error:&error];
        }
        if ([action isEqualToString:@"score"]) { puts(bytecode ? "1" : "0"); return 0; }
        if (!bytecode) return fail(error);
        if ([action isEqualToString:@"check"]) { puts("Syntax OK"); return 0; }
        if ([action isEqualToString:@"ast"]) {
            NSString *source = [[NSString alloc] initWithData:input encoding:NSUTF8StringEncoding];
            char message[512] = {0};
            char *tree = vk_ai_code_tree(bytecode.bytes, bytecode.length, source.UTF8String, message, sizeof(message));
            if (!tree) return fail([NSString stringWithUTF8String:message]);
            puts(tree);
            free(tree);
            return 0;
        }
        if ([action isEqualToString:@"compile"]) {
            if (encryptedOutput) {
                unsigned char key[VK_BYTECODE_KEYBYTES] = {0};
                unsigned char *encrypted = NULL;
                size_t encryptedLength = 0;
                char message[512] = {0};
                if (!vk_bytecode_read_key(keyFile, key, message, sizeof(message)))
                    return fail([NSString stringWithUTF8String:message] ?: @"Could not read bytecode key.");
                int ok = vk_bytecode_encrypt(bytecode.bytes, bytecode.length, key, &encrypted, &encryptedLength,
                        message, sizeof(message));
                vk_bytecode_clear(key, sizeof(key));
                if (!ok) return fail([NSString stringWithUTF8String:message] ?: @"Could not encrypt bytecode.");
                NSData *encryptedData = [NSData dataWithBytes:encrypted length:encryptedLength];
                vk_bytecode_clear(encrypted, encryptedLength);
                free(encrypted);
                if (![encryptedData writeToFile:[NSString stringWithUTF8String:argv[3]] options:NSDataWritingAtomic error:&fileError])
                    return fail(fileError.localizedDescription);
            } else if (![bytecode writeToFile:[NSString stringWithUTF8String:argv[3]] options:NSDataWritingAtomic error:&fileError]) return fail(fileError.localizedDescription);
            return 0;
        }
        NSMutableArray *ui = [NSMutableArray array];
        NSString *output = [VKEngine run:bytecode ui:ui error:&error];
        if (decryptedBytecode) vk_bytecode_clear(decryptedBytecode.mutableBytes, decryptedBytecode.length);
        if (!output) return fail(error);
        printf("%s", output.UTF8String);
        if (ui.count) fprintf(stderr, "UI instructions require the Vektkove app.\n");
        return 0;
    }
}