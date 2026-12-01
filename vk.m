#import "VKEngine.h"
#include "portable/vkcodec.h"
#include "portable/vkai.h"
#include "portable/vkpy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(NSString *message) {
    fprintf(stderr, "%s\n", message.UTF8String);
    return 1;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc == 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) {
            puts("Vektkove 1.9.0");
            return 0;
        }
        if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
            puts("Vektkove 1.9.0\nUsage: vk run file.vk|file.vkb\n       vk compile file.vk out.vkb\n       vk check file.vk\n       vk ast file.vk\n       vk score file.vk\n       vk transpile-python file.py [out.vk]\n       vk encode FORMAT [input|-] [output|-]\n       vk decode FORMAT [input|-] [output|-]\n       vk /createai NAME trained|manual [payload]\n       vk formats\n       vk keywords\n       vk --version\n\ntranspile-python converts the documented Python subset to Vektkove source; it does not run arbitrary Python or install pip packages.\n/createai stores local training text or manual code in ~/.vektkove/local-ai. UI instructions are validated but require the macOS app to display.");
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
        if (argc >= 3 && argc <= 4 && !strcmp(argv[1], "transpile-python")) {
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
            if (!vkpy_transpile(sourceData.bytes, sourceData.length, &generated, &generatedLength, message, sizeof(message)))
                return fail([NSString stringWithUTF8String:message] ?: @"Python translation failed.");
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
        if (argc < 3 || argc > 4) return fail(@"Usage: vk run file.vk|file.vkb | vk compile file.vk file.vkb | vk check file.vk | vk transpile-python file.py [out.vk] | vk keywords");
        NSString *action = [NSString stringWithUTF8String:argv[1]];
        NSString *path = [NSString stringWithUTF8String:argv[2]];
        if (![action isEqualToString:@"run"] && ![action isEqualToString:@"compile"] && ![action isEqualToString:@"check"] && ![action isEqualToString:@"ast"] && ![action isEqualToString:@"score"]) return fail(@"Unknown action. Use run, compile, check, ast, score, transpile-python, or keywords.");
        if (([action isEqualToString:@"compile"] && argc != 4) || (![action isEqualToString:@"compile"] && argc != 3)) return fail(@"Incorrect number of arguments.");
        NSError *fileError = nil;
        NSData *input = [NSData dataWithContentsOfFile:path options:0 error:&fileError];
        if (!input) return fail(fileError.localizedDescription);
        NSString *error = nil;
        NSData *bytecode = nil;
        if ([path.pathExtension.lowercaseString isEqualToString:@"vkb"] && [action isEqualToString:@"run"]) bytecode = input;
        else {
            NSString *source = [[NSString alloc] initWithData:input encoding:NSUTF8StringEncoding];
            if (!source) return fail(@"Source must be UTF-8 text.");
            bytecode = [VKEngine compile:source error:&error];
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
            if (![bytecode writeToFile:[NSString stringWithUTF8String:argv[3]] options:NSDataWritingAtomic error:&fileError]) return fail(fileError.localizedDescription);
            return 0;
        }
        NSMutableArray *ui = [NSMutableArray array];
        NSString *output = [VKEngine run:bytecode ui:ui error:&error];
        if (!output) return fail(error);
        printf("%s", output.UTF8String);
        if (ui.count) fprintf(stderr, "UI instructions require the Vektkove app.\n");
        return 0;
    }
}