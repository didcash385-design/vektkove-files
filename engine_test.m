#import "VKEngine.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct { NSData *code; NSString *output; NSString *error; } VKNetworkTestServer;
typedef struct { NSData *code; NSString *output; NSString *error; } VKNetworkTestClient;

static void *runNetworkTestServer(void *context) {
    @autoreleasepool {
        VKNetworkTestServer *server = context;
        NSString *error = nil;
        server->output = [VKEngine run:server->code error:&error];
        server->error = error;
    }
    return NULL;
}

static void *runNetworkTestClient(void *context) {
    @autoreleasepool {
        VKNetworkTestClient *client = context;
        for (NSUInteger attempt = 0; attempt < 100 && !client->output; attempt++) {
            NSString *error = nil;
            client->output = [VKEngine run:client->code error:&error];
            client->error = error;
            if (!client->output) usleep(10000);
        }
    }
    return NULL;
}

static unsigned short availableLoopbackPort(void) {
    int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return 0;
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(descriptor, (struct sockaddr *)&address, sizeof(address)) != 0) { close(descriptor); return 0; }
    socklen_t length = sizeof(address);
    if (getsockname(descriptor, (struct sockaddr *)&address, &length) != 0) { close(descriptor); return 0; }
    unsigned short port = ntohs(address.sin_port);
    close(descriptor);
    return port;
}

static BOOL expect(NSString *source, NSString *expected) {
    NSString *error = nil;
    NSData *bytecode = [VKEngine compile:source error:&error];
    NSString *output = bytecode ? [VKEngine run:bytecode error:&error] : nil;
    if (![output isEqualToString:expected]) { NSLog(@"FAIL: %@, output: %@, error: %@", source, output, error); return NO; }
    return YES;
}

int main(void) {
    @autoreleasepool {
        NSString *error = nil;
        NSData *code = [VKEngine compile:@"text greeting \"Hello\"\nout $greeting\nset total 2\nadd total 3\nout $total\nhalt\nout \"unreachable\"" error:&error];
        if (!code || ![[VKEngine run:code error:&error] isEqualToString:@"Hello\n5\n"]) { NSLog(@"FAIL: %@", error); return 1; }
        NSString *savePath = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"vektkove-save-%@.json", NSUUID.UUID.UUIDString]];
        NSString *stateSource = [NSString stringWithFormat:@"track score 10\ntrack_add score 5\ntrack_count events\ntrack_max best 8\ntrack_max best 12\ntrack_min low 90\ntrack_min low 70\ntext player \"Ari\"\nsave \"%@\"\ntrack score 0\ntrack_reset events\nload \"%@\"\nout $score\nout $events\nout $best\nout $low\nout $player", savePath, savePath];
        NSData *stateCode = [VKEngine compile:stateSource error:&error];
        NSString *stateOutput = stateCode ? [VKEngine run:stateCode error:&error] : nil;
        [NSFileManager.defaultManager removeItemAtPath:savePath error:nil];
        if (![stateOutput isEqualToString:@"15\n1\n12\n70\nAri\n"]) { NSLog(@"Game state save/load failed: %@", error); return 140; }
        NSString *collectionsPath = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"vektkove-collections-%@.json", NSUUID.UUID.UUIDString]];
        NSString *collectionsSource = [NSString stringWithFormat:
            @"list items\nlist_append items \"axe\"\nmap player\nmap_set player \"name\" \"Ada\"\nmap_set player \"items\" $items\nsave \"%@\"\nlist items\nmap player\nload \"%@\"\nmap_get restored_items $player \"items\"\nlist_get first_item $restored_items 0\nmap_get player_name $player \"name\"\nout $player_name\nout $first_item\nout $player",
            collectionsPath, collectionsPath];
        NSData *collectionsCode = [VKEngine compile:collectionsSource error:&error];
        NSString *collectionsOutput = collectionsCode ? [VKEngine run:collectionsCode error:&error] : nil;
        [NSFileManager.defaultManager removeItemAtPath:collectionsPath error:nil];
        if (![collectionsOutput isEqualToString:@"Ada\naxe\n{\"items\":[\"axe\"],\"name\":\"Ada\"}\n"]) {
            NSLog(@"Nested collection save/load failed: %@", error);
            return 157;
        }
        NSMutableDictionary *trackerVariables = [NSMutableDictionary dictionary];
        NSArray *trackerActions = [VKEngine runFrameCallback:@[@[@(VKTrackCount), @[@"touches"]]] variables:trackerVariables error:&error];
        if (!trackerActions || [trackerVariables[@"touches"] integerValue] != 1) { NSLog(@"Frame tracker failed: %@", error); return 141; }
        NSMutableArray *frameUI = [NSMutableArray array];
        NSData *frameTrackerCode = [VKEngine compile:@"set hits 0\nimport ui\nwindow \"Tracker\" 100 100\nui_scene2d 0 0 100 100\nui_frame2d\ntrack_count hits\nui_end_frame2d" error:&error];
        if (!frameTrackerCode || ![VKEngine run:frameTrackerCode ui:frameUI error:&error]) { NSLog(@"Frame tracker compile failed: %@", error); return 143; }
        NSArray *framePayload = frameUI.lastObject[1];
        if (![VKEngine runFrameCallback:framePayload[1] variables:framePayload[2] error:&error] ||
            [framePayload[2][@"hits"] integerValue] != 1) { NSLog(@"Frame tracker callback failed: %@", error); return 144; }
        if ([VKEngine run:[VKEngine compile:@"text score \"bad\"\ntrack_add score 1" error:&error] error:&error] || ![error containsString:@"Numeric game trackers"]) return 142;
        NSString *invalidSavePath = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"vektkove-invalid-save-%@.json", NSUUID.UUID.UUIDString]];
        [@"{\"format\":\"VKGS\",\"version\":1,\"variables\":{}} trailing" writeToFile:invalidSavePath atomically:YES encoding:NSUTF8StringEncoding error:nil];
        NSData *invalidSaveCode = [VKEngine compile:[NSString stringWithFormat:@"load \"%@\"", invalidSavePath] error:&error];
        if ([VKEngine run:invalidSaveCode error:&error] || ![error containsString:@"Invalid Vektkove game save"]) return 145;
        NSString *caughtSaveSource = [NSString stringWithFormat:@"try caught_save save_error\nload \"%@\"\nend_try\nlabel caught_save\nout $save_error", invalidSavePath];
        NSData *caughtSaveCode = [VKEngine compile:caughtSaveSource error:&error];
        NSString *caughtSaveOutput = caughtSaveCode ? [VKEngine run:caughtSaveCode error:&error] : nil;
        if (![caughtSaveOutput containsString:@"Invalid Vektkove game save"]) return 158;
        [NSFileManager.defaultManager removeItemAtPath:invalidSavePath error:nil];
        if (!expect(@"list items\ntry caught_collection collection_error\nlist_get missing $items 0\nend_try\nlabel caught_collection\nout $collection_error",
                @"List index is out of bounds.\n")) return 159;
        if ([VKEngine compile:@"end_try" error:&error] || ![error containsString:@"no matching try"]) return 160;
        if ([VKEngine compile:@"unknown" error:&error] != nil) return 2;
        if ([VKEngine compile:@"window \"Missing import\" 400 300" error:&error] || ![error containsString:@"import ui"]) return 45;
        if ([VKEngine compile:@"window \"Late import\" 400 300\nimport ui" error:&error] || ![error containsString:@"must come before"]) return 46;
        if ([VKEngine run:[@"bad" dataUsingEncoding:NSUTF8StringEncoding] error:&error] != nil) return 3;
        if ([VKEngine keywordCount] != [VKEngine baseKeywordCount]) return 4;
        if ([VKEngine dimensionForKeyword:@"ui_scene2d"] != 2 || [VKEngine dimensionForKeyword:@"op_game_rect"] != 2 ||
            [VKEngine dimensionForKeyword:@"ui_scene3d"] != 3 || [VKEngine dimensionForKeyword:@"vk_box3d"] != 3 ||
            [VKEngine dimensionForKeyword:@"ui_id"] != -1 || [VKEngine dimensionForKeyword:@"add"] != 0) return 74;
        if ([VKEngine compile:@"add_0 n" error:nil] || [VKEngine compile:@"add_99999 n" error:nil] || [VKEngine compile:@"plus n 1" error:nil] || [VKEngine compile:@"vk_add n 1" error:nil]) return 24;
        if (!expect(@"set total 1e300\nadd total 1e300\nout $total", @"2e+300\n")) return 25;
        for (NSUInteger keywordIndex = 0; keywordIndex < [VKEngine baseKeywordCount]; keywordIndex++) {
            NSString *keyword = [VKEngine keywordAtIndex:keywordIndex];
            if (![VKEngine helpForKeyword:keyword]) return 22;
            NSString *base = keyword;
            for (NSString *prefix in @[@"vk_", @"do_", @"op_"]) if ([base hasPrefix:prefix]) { base = [base substringFromIndex:prefix.length]; break; }
            NSString *header = [[VKEngine categoryForKeyword:base] isEqualToString:@"UI"] && ![base isEqualToString:@"import"] ? @"import ui\n" : @"";
            NSString *scopePrefix = [base isEqualToString:@"end_scope"] ? @"scope\n" : @"";
            NSString *scopeSuffix = [base isEqualToString:@"scope"] ? @"\nend_scope" : @"";
            VKOpcode opcode = 0;
            if ([@[@"function", @"fn"] containsObject:base]) opcode = VKFunction;
            else if ([@[@"end_function", @"end_fn"] containsObject:base]) opcode = VKEndFunction;
            else if ([@[@"call", @"invoke"] containsObject:base]) opcode = VKCall;
            else if ([base isEqualToString:@"try"]) opcode = VKTry;
            else if ([base isEqualToString:@"end_try"]) opcode = VKEndTry;
            else if ([base isEqualToString:@"return"]) opcode = VKReturn;
            if (opcode == VKFunction) scopeSuffix = @"\nend_function";
            else if (opcode == VKEndFunction) scopePrefix = @"function target\n";
            else if (opcode == VKReturn) { scopePrefix = @"function target\n"; scopeSuffix = @"\nend_function"; }
            else if (opcode == VKCall) scopePrefix = @"function target\nend_function\n";
            else if (opcode == VKTry) scopeSuffix = @"\nend_try\nlabel value";
            else if (opcode == VKEndTry) scopePrefix = @"try target failure\nlabel target\n";
            BOOL matched = NO;
            for (NSUInteger count = 0; count <= 7; count++) {
                NSString *arguments = opcode == VKCall ? (count ? [@" result target" stringByAppendingString:[@" value" stringByPaddingToLength:count * 6 withString:@" value" startingAtIndex:0]] : @" result target") :
                    [base isEqualToString:@"import"] ? @" ui" : [@" value" stringByPaddingToLength:count * 6 withString:@" value" startingAtIndex:0];
                NSString *prefix = [header stringByAppendingString:scopePrefix];
                NSData *original = [VKEngine compile:[prefix stringByAppendingFormat:@"%@%@%@", base, arguments, scopeSuffix] error:nil];
                NSData *alias = [VKEngine compile:[prefix stringByAppendingFormat:@"%@%@%@", keyword, arguments, scopeSuffix] error:nil];
                if (original && [original isEqualToData:alias]) { matched = YES; break; }
            }
            if (!matched) { NSLog(@"Invalid alias: %@", keyword); return 13; }
        }
        if (!expect(@"set n 12\nsubtract n 2\nmultiply n 3\ndivide n 5\nmodulo n 4\npower n 2\nout $n", @"4\n")) return 5;
        if (!expect(@"text x \"Hi\"\nconcat x \" there\"\nupper x\nout $x\nlower x\nlength x\nout $x", @"HI THERE\n8\n")) return 6;
        if (!expect(@"list items\nlist_append items \"sword\"\nlist_append items 3\nlist_set items 1 \"shield\"\nlist_get first $items 0\nlist_slice copy $items 1 1\nset copy_count $copy\nlength copy_count\nset found $items\ncontains found \"shield\"\nset list_type $items\nis_list list_type\nout $first\nout $copy_count\nout $found\nout $list_type\nout $items", @"sword\n1\n1\n1\n[\"sword\",\"shield\"]\n")) return 158;
        if (!expect(@"map stats\nmap_set stats \"health\" 100\nmap_set stats \"inventory\" $stats\nmap_get health $stats \"health\"\nmap_has has_health $stats \"health\"\nmap_has has_missing $stats \"missing\"\nset map_type $stats\nis_map map_type\nout $health\nout $has_health\nout $has_missing\nout $map_type\nout $stats", @"100\n1\n0\n1\n{\"health\":100,\"inventory\":{\"health\":100}}\n")) return 159;
        if (!expect(@"list original\nlist_append original 1\nset copy $original\nlist_append copy 2\nout $original\nout $copy", @"[1]\n[1,2]\n")) return 160;
        if (!expect(@"text player \"Ada\"\nset score 42\ntext message \"\"\nconcat message \"Player: \" $player \", score=\" $score \"!\"\nformat summary \"Hi {player}: {score}, {{ready}}\"\nout $message\nout $summary", @"Player: Ada, score=42!\nHi Ada: 42, {ready}\n")) return 169;
        if (!expect(@"list items\nlist_append items \"gem\"\nformat summary \"Inventory: {items}\"\nout $summary", @"Inventory: [\"gem\"]\n")) return 170;
        if ([VKEngine compile:@"concat message" error:&error] || [VKEngine diagnose:@"concat message"].count == 0) return 171;
        if (![[[VKEngine diagnose:@"format result \"{missing}\""] componentsJoinedByString:@"\n"] containsString:@"Variable $missing is used but never defined."] ||
            [[[VKEngine diagnose:@"format result \"{{missing}}\""] componentsJoinedByString:@"\n"] containsString:@"Variable $missing is used but never defined."]) return 176;
        if ([VKEngine run:[VKEngine compile:@"format result \"{missing}\"" error:&error] error:&error] ||
            ![error isEqualToString:@"Unknown variable $missing."]) return 172;
        if ([VKEngine run:[VKEngine compile:@"format result \"open {brace\"" error:&error] error:&error] ||
            ![error isEqualToString:@"format template has an unmatched opening brace."]) return 173;
        if ([VKEngine run:[VKEngine compile:@"format result \"close } brace\"" error:&error] error:&error] ||
            ![error isEqualToString:@"format template has an unmatched closing brace."]) return 174;
        if ([VKEngine run:[VKEngine compile:@"format result \"{bad name}\"" error:&error] error:&error] ||
            ![error isEqualToString:@"format placeholder must be a variable name."]) return 175;
        if ([VKEngine compile:@"scope\nset value 1" error:&error] || ![error isEqualToString:@"scope is missing end_scope."] ||
            [VKEngine compile:@"end_scope" error:&error] || ![error containsString:@"no matching scope"]) return 177;
        NSMutableDictionary *scopeVariables = [@{@"outer": @1} mutableCopy];
        NSData *scopeCode = [VKEngine compile:@"scope\nset outer 2\ntext local \"temporary\"\nscope\nset outer 3\nend_scope\nout $outer\nend_scope\nout $outer" error:&error];
        NSString *scopeOutput = scopeCode ? [VKEngine run:scopeCode ui:[NSMutableArray array] variables:scopeVariables error:&error] : nil;
        if (![scopeOutput isEqualToString:@"2\n1\n"] || [scopeVariables[@"outer"] integerValue] != 1 || scopeVariables[@"local"]) return 178;
        NSMutableDictionary *haltScopeVariables = [@{@"value": @1} mutableCopy];
        NSData *haltScopeCode = [VKEngine compile:@"scope\nset value 2\nhalt\nend_scope" error:&error];
        NSString *haltScopeOutput = [VKEngine run:haltScopeCode ui:[NSMutableArray array] variables:haltScopeVariables error:&error];
        if (!haltScopeOutput || [haltScopeVariables[@"value"] integerValue] != 1) { NSLog(@"Scope halt failed: %@ / %@", error, haltScopeVariables); return 179; }
        NSData *crossingScopeCode = [VKEngine compile:@"jump inside\nscope\nlabel inside\nend_scope" error:&error];
        if ([VKEngine run:crossingScopeCode error:&error] || ![error containsString:@"crosses a scope boundary"]) return 180;
        NSData *outwardScopeCode = [VKEngine compile:@"scope\njump outside\nend_scope\nlabel outside" error:&error];
        if ([VKEngine run:outwardScopeCode error:&error] || ![error containsString:@"crosses a scope boundary"]) return 181;
        if (!expect(@"function add left right\nadd left $right\nreturn $left\nend_function\ncall result add 2 3\nout $result", @"5\n")) return 183;
        if (!expect(@"function factorial n\nset condition $n\nless condition 2\nif $condition base\nset previous $n\nsubtract previous 1\ncall partial factorial $previous\nmultiply partial $n\nreturn $partial\nlabel base\nreturn 1\nend_function\ncall result factorial 6\nout $result", @"720\n")) return 184;
        if (!expect(@"set original 9\nfunction local_value input\nset input 4\nreturn $input\nend_function\ncall result local_value 2\nout $result\nout $original", @"4\n9\n")) return 185;
        if ([VKEngine compile:@"return 1" error:&error] || ![error containsString:@"inside a function"]) return 186;
        if ([VKEngine compile:@"function duplicate value value\nreturn $value\nend_function" error:&error] || ![error containsString:@"duplicate function parameter"]) return 187;
        if ([VKEngine compile:@"call result absent 1" error:&error] || ![error containsString:@"Unknown function"]) return 188;
        if ([VKEngine compile:@"function one value\nreturn $value\nend_function\ncall result one 1 2" error:&error] || ![error containsString:@"expects 1 argument"]) return 189;
        if ([VKEngine compile:@"function outer\nfunction inner\nreturn 1\nend_function\nend_function" error:&error] || ![error containsString:@"nested"]) return 190;
        if ([VKEngine compile:@"function open\nscope\nset local 1\nend_function\nend_scope" error:&error] || ![error containsString:@"end outside scopes"]) return 191;
        NSData *scopedCallbackCode = [VKEngine compile:@"import ui\nwindow \"Scoped callback\" 100 100\nui_button \"Button\" 0 0 10 10 \"\"\nui_id \"button\"\nui_onclick \"button\" clicked\nscope\nlabel clicked\nend_scope" error:&error];
        if ([VKEngine run:scopedCallbackCode error:&error] || ![error containsString:@"crosses a scope boundary"]) return 182;
        if (!expect(@"list items\nlist_append items 1\nlist_append items 2\nlist_set items 0 \"one\"\nlist_remove items 1\nmap stats\nmap_set stats \"health\" 100\nmap_set stats \"health\" 90\nset has_health $stats\ncontains has_health \"health\"\nmap_remove stats \"health\"\nempty stats\nout $items\nout $has_health\nout $stats", @"[\"one\"]\n1\n1\n")) return 165;
        if (!expect(@"list empty\nunless $empty empty_list\nout \"bad\"\nlabel empty_list\nmap populated\nmap_set populated \"key\" 1\nif $populated nonempty_map\nout \"bad\"\nlabel nonempty_map\nout \"ok\"", @"ok\n")) return 166;
        if ([VKEngine diagnose:@"list items\nlist_append items 1\nlist_get item $items 0\nout $item\nhalt"].count != 0) return 167;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Frame collections\" 100 100\nui_scene2d 0 0 100 100\nui_frame2d\nlist items\nui_end_frame2d" error:&error] ui:[NSMutableArray array] error:&error] ||
            ![error isEqualToString:@"Frame callbacks allow variable, branch, and 2D action instructions only."]) return 168;
        if ([VKEngine run:[VKEngine compile:@"list items\nlist_get item $items -1" error:&error] error:&error] ||
            ![error isEqualToString:@"List index must be a nonnegative integer."]) return 161;
        if ([VKEngine run:[VKEngine compile:@"list items\nlist_get item $items 0" error:&error] error:&error] ||
            ![error isEqualToString:@"List index is out of bounds."]) return 162;
        if ([VKEngine run:[VKEngine compile:@"map stats\nmap_get value $stats \"missing\"" error:&error] error:&error] ||
            ![error isEqualToString:@"Map key does not exist."]) return 163;
        if ([VKEngine run:[VKEngine compile:@"map stats\nmap_set stats 1 \"bad\"" error:&error] error:&error] ||
            ![error isEqualToString:@"Map keys must be text without NUL characters."]) return 164;
        if (!expect(@"text message \"Hello\"\nencode message \"base64\"\nout $message\ndecode message \"base64\"\nout $message", @"SGVsbG8=\nHello\n")) return 70;
        if (!expect(@"text message \"Hello\"\nencode message \"zstd+base64\"\ndecode message \"base64+zstd\"\nout $message", @"Hello\n")) return 71;
        NSMutableArray *key3DUI = [NSMutableArray array];
        NSData *key3DCode = [VKEngine compile:@"import ui\nwindow \"3D\" 100 100\nui_scene3d 0 0 100 100\nui_box3d 0 0 0 1 1 1 \"#FF0000\"\nui_id \"cube\"\nui_keymove3d \"cube\" \"w\" 0 0 -1" error:&error];
        if (!key3DCode || ![VKEngine run:key3DCode ui:key3DUI error:&error]) { NSLog(@"3D key binding failed: %@", error); return 75; }
        NSArray *voxelDiagnostics = [VKEngine diagnose:@"import ui\nwindow \"World\" 100 100\nui_voxel3d 0 0 0 \"#FFFFFF\""];
        if (![[voxelDiagnostics componentsJoinedByString:@"\n"] containsString:@"Add ui_scene3d"]) return 76;
        NSData *codecList = [VKEngine compile:@"codec_list" error:&error];
        if (!codecList || ![[VKEngine run:codecList error:&error] containsString:@"base64"]) return 72;
        NSMutableString *largeSource = [NSMutableString stringWithString:@"text shared \"value\"\nimport ui\nwindow \"Many controls\" 100 100\n"];
        for (NSUInteger index = 0; index < 220; index++) {
            [largeSource appendFormat:@"ui_label \"Item\" 0 0 1 1\nui_id \"item%lu\"\nui_bind \"item%lu\" shared\n", (unsigned long)index, (unsigned long)index];
        }
        NSMutableArray *largeUI = [NSMutableArray array];
        NSData *largeCode = [VKEngine compile:largeSource error:&error];
        if (!largeCode || ![VKEngine run:largeCode ui:largeUI error:&error] || largeUI.count != 661) { NSLog(@"Large UI failed: %@", error); return 73; }
        if (!expect(@"set n 0\nlabel loop\nadd n 1\nset check $n\nless check 3\nif $check loop\nout $n", @"3\n")) return 7;
        if (!expect(@"vk_set n -9\ndo_absolute n\nop_sqrt n\nprint $n", @"3\n")) return 8;
        if (!expect(@"set n 12\nadd n 8\nsubtract n 5\nmultiply n 2\ndivide n 3\nout $n", @"10\n")) return 17;
        for (NSString *shortcut in @[@"set_0 n", @"subtract_1 n", @"multiply_1 n", @"divide_1 n", @"add_1 n", @"plus n 1", @"sum n 1", @"vk_add n 1"]) {
            if ([VKEngine compile:shortcut error:nil]) { NSLog(@"Unexpected shortcut accepted: %@", shortcut); return 18; }
        }
        if (!expect(@"set n 5\nequal n 5\nnot n\nunless $n done\nout \"bad\"\nlabel done\nout \"ok\"", @"ok\n")) return 9;
        NSArray *operationCases = @[
            @[@"set n 5\nmin n 2\nout $n", @"2\n"],
            @[@"set n 5\nmax n 8\nout $n", @"8\n"],
            @[@"set n 0\nsin n\nout $n", @"0\n"],
            @[@"set n 0\ncos n\nout $n", @"1\n"],
            @[@"set n 0\ntan n\nout $n", @"0\n"],
            @[@"set n 0\nasin n\nout $n", @"0\n"],
            @[@"set n 1\nacos n\nout $n", @"0\n"],
            @[@"set n 0\natan n\nout $n", @"0\n"],
            @[@"set n 1\nlog n\nout $n", @"0\n"],
            @[@"set n 100\nlog10 n\nout $n", @"2\n"],
            @[@"set n 0\nexp n\nout $n", @"1\n"],
            @[@"set n -5\nsign n\nout $n", @"-1\n"],
            @[@"set n -2.6\ntruncate n\nout $n", @"-2\n"],
            @[@"set n 3\nis_number n\nout $n", @"1\n"],
            @[@"text n \"hello\"\nis_text n\nout $n", @"1\n"],
            @[@"text n \"\"\nempty n\nout $n", @"1\n"],
            @[@"text n \"  hi  \"\ntrim n\nout $n", @"hi\n"],
            @[@"text n \"hello\"\ncontains n \"ell\"\nout $n", @"1\n"],
            @[@"text n \"hello\"\nstarts_with n \"he\"\nout $n", @"1\n"],
            @[@"text n \"hello\"\nends_with n \"lo\"\nout $n", @"1\n"],
            @[@"text n \"hello\"\nreplace n \"l\" \"x\"\nout $n", @"hexxo\n"],
            @[@"set n 5\nnot_equal n 4\nout $n", @"1\n"],
            @[@"set n 5\nless_equal n 5\nout $n", @"1\n"],
            @[@"set n 5\ngreater n 4\nout $n", @"1\n"],
            @[@"set n 5\ngreater_equal n 6\nout $n", @"0\n"],
            @[@"set n 1\nand n 0\nout $n", @"0\n"],
            @[@"set n 0\nor n 1\nout $n", @"1\n"],
            @[@"set n 5\nnegate n\nout $n", @"-5\n"],
            @[@"set n 2.6\nround n\nout $n", @"3\n"],
            @[@"set n 2.6\nfloor n\nout $n", @"2\n"],
            @[@"set n 2.1\nceil n\nout $n", @"3\n"]
        ];
        for (NSArray *test in operationCases) if (!expect(test[0], test[1])) return 14;
        if ([VKEngine run:[VKEngine compile:@"set n 1\ndivide n 0" error:&error] error:&error] != nil) return 10;
        if (![VKEngine compile:@"label loop\njump loop" error:&error]) return 11;
        if ([VKEngine run:[VKEngine compile:@"jump missing" error:&error] error:&error] != nil) return 15;
        if ([VKEngine run:[VKEngine compile:@"set n 1\nsqrt n\nadd n $missing" error:&error] error:&error] != nil) return 16;
        if ([VKEngine run:[VKEngine compile:@"text n \"hello\"\nreplace n \"\" \"x\"" error:&error] error:&error] != nil) return 20;
        NSMutableArray *ui = [NSMutableArray array];
        NSData *uiCode = [VKEngine compile:@"import ui\nwindow \"Hello\" 400 300\nui_label \"Welcome\" 10 20 100 30\nui_button \"OK\" 10 60 100 30 \"Clicked\"\nui_input \"Name\" 10 100 100 30" error:&error];
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 4) return 12;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"import ui\nwindow \"Music\" 400 300\nui_shortcut \"F1\" \"Help\"\nui_note \"piano\" 60 0.5\nui_keynote \"A\" \"guitar\" 64 1\nui_sound \"audio.wav\"" error:&error];
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 5) { NSLog(@"Action failure: %@", error); return 28; }
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Music\" 400 300\nui_note \"piano\" 128 1" error:&error] ui:[NSMutableArray array] error:&error]) return 29;
        if ([VKEngine run:[VKEngine compile:@"import ui\nui_keynote \"A\" \"piano\" 60 1" error:&error] ui:[NSMutableArray array] error:&error]) return 30;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"import ui\nwindow \"Music\" 400 300\nui_keyboard \"piano\" 60\nui_label \"Spin\" 10 10 100 30\nauto_turn 2" error:&error];
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 4) return 31;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Music\" 400 300\nauto_turn 2" error:&error] ui:[NSMutableArray array] error:&error]) return 32;
        if ([VKEngine run:[VKEngine compile:@"window \"Missing import\" 400 300" error:&error] ui:[NSMutableArray array] error:&error]) return 43;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"text username \"guest\"\nimport ui\nwindow \"Bound\" 400 300\nui_input \"Name\" 10 10 100 30\nui_id \"name_input\"\nui_label \"Guest\" 10 50 100 30\nui_id \"name_label\"\nui_bind \"name_input\" username\nui_bind \"name_label\" username" error:&error];
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 7 || ![ui[5][1][2] isEqualToString:@"guest"] || ![ui[6][1][2] isEqualToString:@"guest"]) return 44;
        if ([VKEngine diagnose:@"text username \"guest\"\nimport ui\nwindow \"Bound\" 400 300\nui_input \"Name\" 10 10 100 30\nui_id \"name\"\nui_bind \"name\" username"].count != 0) return 47;
        NSString *callbackSource = @"set clicks 0\ntext username \"guest\"\nimport ui\nwindow \"Callbacks\" 400 300\nui_input \"Name\" 10 10 100 30\nui_id \"name_input\"\nui_bind \"name_input\" username\nui_button \"Submit\" 10 50 100 30 \"Default\"\nui_id \"submit\"\nui_onclick \"submit\" clicked\nhalt\nlabel clicked\ntrack_count clicks\ntext message \"Hello \"\nconcat message $username\nconcat message \" from \"\nconcat message $event_button_text\nout $message\nout $clicks\nhalt";
        NSMutableArray *callbackUI = [NSMutableArray array];
        NSMutableDictionary *callbackVariables = [NSMutableDictionary dictionary];
        NSData *callbackCode = [VKEngine compile:callbackSource error:&error];
        if (!callbackCode || [VKEngine diagnose:callbackSource].count ||
            ![VKEngine run:callbackCode ui:callbackUI variables:callbackVariables error:&error]) {
            NSLog(@"Button callback setup failed: %@; code length: %lu; diagnostics: %@", error, (unsigned long)callbackCode.length, [VKEngine diagnose:callbackSource]);
            return 149;
        }
        if (![callbackUI.lastObject[0] isEqual:@(VKUIOnClick)] ||
            ![callbackUI.lastObject[1] isEqual:@[@"submit", @"clicked"]]) return 150;
        callbackVariables[@"username"] = @"Ada";
        callbackVariables[@"event_button_id"] = @"submit";
        callbackVariables[@"event_button_text"] = @"Submit";
        NSString *callbackOutput = [VKEngine runCallback:callbackCode label:@"clicked" variables:callbackVariables error:&error];
        if (![callbackOutput isEqualToString:@"Hello Ada from Submit\n1\n"] || [callbackVariables[@"clicks"] integerValue] != 1) return 151;
        callbackOutput = [VKEngine runCallback:callbackCode label:@"clicked" variables:callbackVariables error:&error];
        if (![callbackOutput isEqualToString:@"Hello Ada from Submit\n2\n"] || [callbackVariables[@"clicks"] integerValue] != 2) return 152;
        NSData *badButtonCallback = [VKEngine compile:@"import ui\nwindow \"Bad\" 100 100\nui_label \"Not a button\" 0 0 10 10\nui_id \"label\"\nui_onclick \"label\" missing\nlabel missing\nhalt" error:&error];
        if (!badButtonCallback || [VKEngine run:badButtonCallback ui:[NSMutableArray array] error:&error] ||
            ![error containsString:@"requires a button id"]) return 153;
        NSData *missingLabelCallback = [VKEngine compile:@"import ui\nwindow \"Bad\" 100 100\nui_button \"Button\" 0 0 10 10 \"\"\nui_id \"button\"\nui_onclick \"button\" missing\nhalt" error:&error];
        if (!missingLabelCallback || [VKEngine run:missingLabelCallback ui:[NSMutableArray array] error:&error] ||
            ![error containsString:@"callback label"]) return 154;
        NSData *duplicateCallbacks = [VKEngine compile:@"import ui\nwindow \"Bad\" 100 100\nui_button \"Button\" 0 0 10 10 \"\"\nui_id \"button\"\nui_onclick \"button\" first\nui_onclick \"button\" second\nhalt\nlabel first\nhalt\nlabel second\nhalt" error:&error];
        if (!duplicateCallbacks || [VKEngine run:duplicateCallbacks ui:[NSMutableArray array] error:&error] ||
            ![error containsString:@"already has a callback"]) return 156;
        NSData *rollbackCode = [VKEngine compile:@"set value 4\nhalt\nlabel failing\nadd value 1\ndivide value 0\nhalt" error:&error];
        NSMutableDictionary *rollbackVariables = [NSMutableDictionary dictionary];
        if (![VKEngine run:rollbackCode ui:[NSMutableArray array] variables:rollbackVariables error:&error] ||
            [VKEngine runCallback:rollbackCode label:@"failing" variables:rollbackVariables error:&error] ||
            [rollbackVariables[@"value"] integerValue] != 4) return 155;
        if (!expect(@"terminal_echo \"hello\"", @"hello\n")) return 53;
        if (!expect(@"terminal_run \"help\"", @"Available terminal_run keywords: date, help, pwd. Use terminal_echo to print text.\n")) return 54;
        if (!expect(@"terminal_keywords", @"terminal_run help|date|pwd; terminal_echo value; terminal_keywords\n")) return 55;
        if (!expect(@"cite \"Ada Lovelace\" \"Notes\" 1843 \"https://example.test/notes\"", @"Ada Lovelace. (1843). Notes. https://example.test/notes\n")) return 59;
        if ([VKEngine run:[VKEngine compile:@"cite \"\" \"Title\" 2024 \"https://example.test\"" error:&error] error:&error] != nil) return 60;
        NSData *dateCode = [VKEngine compile:@"terminal_run \"date\"" error:&error];
        NSString *dateOutput = dateCode ? [VKEngine run:dateCode error:&error] : nil;
        NSRegularExpression *isoDate = [NSRegularExpression regularExpressionWithPattern:@"^\\d{4}-\\d{2}-\\d{2}\\n$" options:0 error:nil];
        if (!dateOutput || [isoDate numberOfMatchesInString:dateOutput options:0 range:NSMakeRange(0, dateOutput.length)] != 1) return 57;
        if (!expect(@"terminal_run \"pwd\"", [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingString:@"\n"])) return 58;
        if ([VKEngine run:[VKEngine compile:@"terminal_run \"rm\"" error:&error] error:&error] != nil || ![error containsString:@"Unsupported terminal keyword"]) return 56;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"import ui\nwindow \"3D\" 640 480\nui_scene3d 20 20 600 440\nui_camera3d 0 0 12\nui_light3d 4 6 8 900\nui_box3d 0 0 0 2 2 2 \"#FF5533\"\nui_id \"box\"\nui_spin3d \"box\" 3\nui_sphere3d 3 0 0 1 \"#33AAFF\"" error:&error];
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 8 || [VKEngine categoryForKeyword:@"ui_scene3d"] == nil) { NSLog(@"3D scene failure: %@", error); return 48; }
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"3D\" 640 480\nui_box3d 0 0 0 1 1 1 \"#FFFFFF\"" error:&error] ui:[NSMutableArray array] error:&error]) return 49;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"3D\" 640 480\nui_scene3d 0 0 500 400\nui_sphere3d 0 0 0 -1 \"#FFFFFF\"" error:&error] ui:[NSMutableArray array] error:&error]) return 50;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"3D\" 640 480\nui_scene3d 0 0 500 400\nui_camera3d 0 0 0" error:&error] ui:[NSMutableArray array] error:&error]) return 52;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"3D\" 640 480\nui_scene3d 0 0 500 400\nui_box3d 0 0 0 1 1 1 \"#FFFFFF\"\nui_id \"box\"\nui_spin3d \"missing\" 2" error:&error] ui:[NSMutableArray array] error:&error]) return 51;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"import ui\nwindow \"Follow\" 200 200\nui_scene3d 0 0 200 200\nui_box3d 0 0 0 1 1 1 \"#FFFFFF\"\nui_id \"follower\"\nui_box3d 4 0 0 1 1 1 \"#FF0000\"\nui_id \"target\"\nui_follow3d \"follower\" \"target\" 2" error:&error];
        if (!uiCode || ![VKEngine run:uiCode ui:ui error:&error] || ui.count != 7) { NSLog(@"3D follow setup failed: %@", error); return 134; }
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"set value 15\nimport ui\nwindow \"Clamp\" 100 100\nui_scene3d 0 0 100 100\nui_frame3d\nclamp value 0 10\nui_end_frame3d" error:&error];
        if (!uiCode || ![VKEngine run:uiCode ui:ui error:&error]) return 135;
        NSArray *clampFrame = ui.lastObject;
        NSMutableDictionary *clampVariables = clampFrame[1][2];
        if (![VKEngine runFrameCallback:clampFrame[1][1] variables:clampVariables error:&error] || ![clampVariables[@"value"] isEqual:@10]) return 136;
        [ui removeAllObjects];
        uiCode = [VKEngine compile:@"import ui\nwindow \"Arcade\" 480 300\nui_scene2d 0 0 480 300\nui_circle2d \"player\" 20 30 36 \"#32C8B2\"\nui_rect2d \"orb\" 220 80 28 28 \"#FF7059\"\nui_velocity2d \"orb\" -38 27\nui_keymove2d \"player\" \"a\" -12 0" error:&error];
        if (!uiCode) { NSLog(@"2D game compile failure: %@", error); return 61; }
        if (![VKEngine run:uiCode ui:ui error:&error] || ui.count != 6 || [VKEngine categoryForKeyword:@"ui_scene2d"] == nil) { NSLog(@"2D game scene failure: %@", error); return 61; }
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Arcade\" 480 300\nui_rect2d \"orphan\" 0 0 20 20 \"#FFFFFF\"" error:&error] ui:[NSMutableArray array] error:&error]) return 62;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Arcade\" 480 300\nui_scene2d 0 0 480 300\nui_circle2d \"bad\" 0 0 0 \"#FFFFFF\"" error:&error] ui:[NSMutableArray array] error:&error]) return 63;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Arcade\" 480 300\nui_scene2d 0 0 480 300\nui_circle2d \"player\" 0 0 20 \"#FFFFFF\"\nui_velocity2d \"missing\" 1 1" error:&error] ui:[NSMutableArray array] error:&error]) return 64;
        [ui removeAllObjects];
        NSString *frameSource = @"set frames 0\nset hits 0\nimport ui\nwindow \"Physics\" 480 300\nui_scene2d 0 0 480 300\nui_circle2d \"ball\" 80 80 24 \"#FF5533\"\nui_physics2d \"ball\" 1 0.8\nui_gravity2d 0 120\nui_frame2d\nadd frames 1\nif $collision hit\njump done\nlabel hit\nadd hits 1\nui_force2d \"ball\" -2 0\nlabel done\nui_end_frame2d\nhalt";
        uiCode = [VKEngine compile:frameSource error:&error];
        if (!uiCode || ![VKEngine run:uiCode ui:ui error:&error]) { NSLog(@"Frame callback setup failed: %@", error); return 72; }
        NSArray *frameData = ui.lastObject;
        if ([frameData[0] unsignedCharValue] != VKUIFrameData || [frameData[1][0] unsignedCharValue] != VKUIScene2D || [ui[3][0] unsignedCharValue] != VKUIPhysics2D) return 73;
        NSMutableDictionary *frameVariables = frameData[1][2];
        frameVariables[@"collision"] = @1;
        NSArray *frameActions = [VKEngine runFrameCallback:frameData[1][1] variables:frameVariables error:&error];
        if (![frameVariables[@"frames"] isEqual:@1] || ![frameVariables[@"hits"] isEqual:@1] || frameActions.count != 1 || [frameActions[0][0] unsignedCharValue] != VKUIForce2D) return 74;
        frameVariables[@"collision"] = @0;
        frameActions = [VKEngine runFrameCallback:frameData[1][1] variables:frameVariables error:&error];
        if (![frameVariables[@"frames"] isEqual:@2] || ![frameVariables[@"hits"] isEqual:@1] || frameActions.count != 0) return 75;
        if ([VKEngine run:[VKEngine compile:@"import ui\nwindow \"Bad frame\" 100 100\nui_scene2d 0 0 100 100\nui_frame2d\nadd frames 1" error:&error] ui:[NSMutableArray array] error:&error] || ![error containsString:@"missing ui_end_frame2d"]) return 76;
        if ([VKEngine compile:@"set n 1\nserver_script" error:&error] || ![error containsString:@"first instruction"]) return 65;
        if ([VKEngine run:[VKEngine compile:@"local_script\nnet_listen \"127.0.0.1\" 41001" error:&error] error:&error] || ![error containsString:@"net_listen requires server_script"]) return 66;
        if ([VKEngine run:[VKEngine compile:@"server_script\nimport ui\nwindow \"No UI\" 100 100" error:&error] error:&error] || ![error containsString:@"Server scripts cannot create UI"]) return 67;
        unsigned short port = availableLoopbackPort();
        if (!port) return 68;
        NSString *serverSource = [NSString stringWithFormat:@"server_script\nnet_listen \"127.0.0.1\" %u\nnet_receive incoming\nnet_send $incoming\nnet_close\n", port];
        NSString *clientSource = [NSString stringWithFormat:@"local_script\nnet_connect \"127.0.0.1\" %u\nnet_send \"Vektkove loopback\"\nnet_receive reply\nout $reply\nnet_close\n", port];
        VKNetworkTestServer networkServer = { [VKEngine compile:serverSource error:&error], nil, nil };
        NSData *clientCode = [VKEngine compile:clientSource error:&error];
        if (!networkServer.code || !clientCode) return 69;
        pthread_t serverThread;
        if (pthread_create(&serverThread, NULL, runNetworkTestServer, &networkServer) != 0) return 70;
        NSString *networkOutput = nil;
        for (NSUInteger attempt = 0; attempt < 100 && !networkOutput; attempt++) {
            networkOutput = [VKEngine run:clientCode error:&error];
            if (!networkOutput) usleep(10000);
        }
        if (!networkOutput) pthread_cancel(serverThread);
        pthread_join(serverThread, NULL);
        if (![networkOutput isEqualToString:@"Vektkove loopback\n"] || !networkServer.output || networkServer.error) {
            NSLog(@"TCP loopback failure: client=%@ server=%@ error=%@", networkOutput, networkServer.output, networkServer.error);
            return 71;
        }
        unsigned short multiPort = availableLoopbackPort();
        if (!multiPort) return 77;
        NSString *multiServerSource = [NSString stringWithFormat:@"server_script\nnet_listen_multi \"127.0.0.1\" %u 2\nnet_receive_from sender message\nnet_send_to $sender $message\nnet_receive_from sender2 message2\nnet_send_to $sender2 $message2\nnet_broadcast \"ready\"\nnet_close\n", multiPort];
        NSString *firstClientSource = [NSString stringWithFormat:@"local_script\nnet_connect \"127.0.0.1\" %u\nnet_send \"player one\"\nnet_receive reply\nnet_receive status\nout $reply\nout $status\nnet_close\n", multiPort];
        NSString *secondClientSource = [NSString stringWithFormat:@"local_script\nnet_connect \"127.0.0.1\" %u\nnet_send \"player two\"\nnet_receive reply\nnet_receive status\nout $reply\nout $status\nnet_close\n", multiPort];
        VKNetworkTestServer multiServer = { [VKEngine compile:multiServerSource error:&error], nil, nil };
        VKNetworkTestClient firstClient = { [VKEngine compile:firstClientSource error:&error], nil, nil };
        VKNetworkTestClient secondClient = { [VKEngine compile:secondClientSource error:&error], nil, nil };
        if (!multiServer.code || !firstClient.code || !secondClient.code) return 78;
        pthread_t multiServerThread, firstClientThread, secondClientThread;
        if (pthread_create(&multiServerThread, NULL, runNetworkTestServer, &multiServer) != 0) return 79;
        if (pthread_create(&firstClientThread, NULL, runNetworkTestClient, &firstClient) != 0 || pthread_create(&secondClientThread, NULL, runNetworkTestClient, &secondClient) != 0) {
            pthread_cancel(multiServerThread); pthread_join(multiServerThread, NULL); return 80;
        }
        pthread_join(firstClientThread, NULL);
        pthread_join(secondClientThread, NULL);
        if (!firstClient.output || !secondClient.output) pthread_cancel(multiServerThread);
        pthread_join(multiServerThread, NULL);
        if (![firstClient.output isEqualToString:@"player one\nready\n"] || ![secondClient.output isEqualToString:@"player two\nready\n"] || !multiServer.output || multiServer.error) {
            NSLog(@"Multi-client loopback failure: one=%@ two=%@ server=%@ error=%@", firstClient.output, secondClient.output, multiServer.output, multiServer.error);
            return 81;
        }
        unsigned short nativeMultiPort = availableLoopbackPort();
        if (!nativeMultiPort) return 82;
        NSString *nativeMultiServerSource = [NSString stringWithFormat:@"server_script\nnet_listen_multi \"127.0.0.1\" %u 2\nnet_receive_from sender message\nnet_send_to $sender $message\nnet_receive_from sender2 message2\nnet_send_to $sender2 $message2\nnet_broadcast \"ready\"\nnet_close\n", nativeMultiPort];
        NSString *nativeFirstClientSource = [NSString stringWithFormat:@"local_script\nnet_connect \"127.0.0.1\" %u\nnet_send \"native one\"\nnet_receive reply\nnet_receive status\nout $reply\nout $status\nnet_close\n", nativeMultiPort];
        NSString *nativeSecondClientSource = [NSString stringWithFormat:@"local_script\nnet_connect \"127.0.0.1\" %u\nnet_send \"native two\"\nnet_receive reply\nnet_receive status\nout $reply\nout $status\nnet_close\n", nativeMultiPort];
        VKNetworkTestServer nativeMultiServer = { [VKEngine compile:nativeMultiServerSource error:&error], nil, nil };
        VKNetworkTestClient nativeFirstClient = { [VKEngine compile:nativeFirstClientSource error:&error], nil, nil };
        VKNetworkTestClient nativeSecondClient = { [VKEngine compile:nativeSecondClientSource error:&error], nil, nil };
        if (!nativeMultiServer.code || !nativeFirstClient.code || !nativeSecondClient.code) return 83;
        pthread_t nativeServerThread, nativeFirstThread, nativeSecondThread;
        if (pthread_create(&nativeServerThread, NULL, runNetworkTestServer, &nativeMultiServer) != 0) return 84;
        if (pthread_create(&nativeFirstThread, NULL, runNetworkTestClient, &nativeFirstClient) != 0) { pthread_cancel(nativeServerThread); pthread_join(nativeServerThread, NULL); return 85; }
        if (pthread_create(&nativeSecondThread, NULL, runNetworkTestClient, &nativeSecondClient) != 0) {
            pthread_cancel(nativeFirstThread); pthread_cancel(nativeServerThread); pthread_join(nativeFirstThread, NULL); pthread_join(nativeServerThread, NULL); return 86;
        }
        pthread_join(nativeFirstThread, NULL);
        pthread_join(nativeSecondThread, NULL);
        if (!nativeFirstClient.output || !nativeSecondClient.output) pthread_cancel(nativeServerThread);
        pthread_join(nativeServerThread, NULL);
        if (![nativeFirstClient.output isEqualToString:@"native one\nready\n"] || ![nativeSecondClient.output isEqualToString:@"native two\nready\n"] || !nativeMultiServer.output || nativeMultiServer.error) {
            NSLog(@"Native multi-client failure: one=%@ two=%@ server=%@ error=%@", nativeFirstClient.output, nativeSecondClient.output, nativeMultiServer.output, nativeMultiServer.error);
            return 87;
        }
        {
            NSString *bad = @"bogus 1\nadd missing 1\nout $nothing\njump nowhere\nlabel a\nlabel a\nhalt\nout \"dead\"\ntext unused \"x\"\nui_label \"x\" 1 1 1 1\nset 5";
            NSString *joined = [[VKEngine diagnose:bad] componentsJoinedByString:@"\n"];
            NSArray *expected = @[@"Error line 1: Unknown command", @"Error line 2: Variable $missing", @"Error line 3: Variable $nothing", @"Error line 4: Unknown label nowhere", @"Error line 6: Label a is already defined", @"Warning line 8: Unreachable", @"Warning line 9: Variable $unused", @"Error line 10: Create a window", @"Error line 11: set needs 2"];
            for (NSString *piece in expected) if (![joined containsString:piece]) { NSLog(@"Missing diagnostic '%@' in:\n%@", piece, joined); return 40; }
            if ([VKEngine compile:bad error:&error] || ![error containsString:@"Line 1"] || ![error containsString:@"Line 11"]) return 41;
            if ([VKEngine diagnose:@"text n 1\nout $n"].count != 0) return 42;
        }
        NSLog(@"Bytecode smoke tests passed");
    }
    return 0;
}