#import "VKEngine.h"
#include "portable/vkcodec.h"
#include "portable/vkai.h"
#include "portable/vkmodules.h"
#include "portable/vknative.h"
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static const NSUInteger VKNetworkMaxMessage = 16 * 1024;

@interface VKAIState : NSObject {
@public
    VKAIContext context;
}
@end

@implementation VKAIState
- (instancetype)init {
    self = [super init];
    if (self) vk_ai_init(&context);
    return self;
}
- (void)dealloc { vk_ai_destroy(&context); }
@end

@interface VKTCPChannel : NSObject
@property int descriptor;
- (instancetype)initWithDescriptor:(int)descriptor;
- (void)closeChannel;
@end

@implementation VKTCPChannel
- (instancetype)initWithDescriptor:(int)descriptor {
    self = [super init];
    if (self) _descriptor = descriptor;
    return self;
}
- (void)closeChannel {
    if (self.descriptor >= 0) { shutdown(self.descriptor, SHUT_RDWR); close(self.descriptor); self.descriptor = -1; }
}
- (void)dealloc { [self closeChannel]; }
@end

static BOOL VKSocketSendAll(int descriptor, const void *buffer, size_t length) {
    const unsigned char *bytes = buffer;
    while (length) {
        ssize_t sent = send(descriptor, bytes, length, 0);
        if (sent <= 0) return NO;
        bytes += sent;
        length -= (size_t)sent;
    }
    return YES;
}

static BOOL VKSocketReceiveAll(int descriptor, void *buffer, size_t length) {
    unsigned char *bytes = buffer;
    while (length) {
        ssize_t received = recv(descriptor, bytes, length, 0);
        if (received <= 0) return NO;
        bytes += received;
        length -= (size_t)received;
    }
    return YES;
}

static void VKConfigureSocket(int descriptor) {
#ifdef SO_NOSIGPIPE
    int noSignal = 1;
    setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &noSignal, sizeof(noSignal));
#endif
    struct timeval timeout = {60, 0};
    setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

static int VKOpenTCPConnection(NSString *host, NSUInteger port, BOOL listenForPeer) {
    char portString[8]; snprintf(portString, sizeof(portString), "%lu", (unsigned long)port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = listenForPeer ? AI_PASSIVE : 0;
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(host.length ? host.UTF8String : NULL, portString, &hints, &addresses) != 0) return -1;
    int descriptor = -1;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        int candidate = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (candidate < 0) continue;
        VKConfigureSocket(candidate);
        if (listenForPeer) {
            int reuse = 1;
            setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
            if (bind(candidate, address->ai_addr, (socklen_t)address->ai_addrlen) == 0 && listen(candidate, 1) == 0) {
                descriptor = accept(candidate, NULL, NULL);
                close(candidate);
                if (descriptor >= 0) VKConfigureSocket(descriptor);
                break;
            }
        } else if (connect(candidate, address->ai_addr, (socklen_t)address->ai_addrlen) == 0) {
            descriptor = candidate;
            break;
        }
        close(candidate);
    }
    freeaddrinfo(addresses);
    return descriptor;
}

static int VKOpenTCPListener(NSString *host, NSUInteger port) {
    char portString[8]; snprintf(portString, sizeof(portString), "%lu", (unsigned long)port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(host.UTF8String, portString, &hints, &addresses) != 0) return -1;
    int descriptor = -1;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        int candidate = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (candidate < 0) continue;
        VKConfigureSocket(candidate);
        int reuse = 1;
        setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        if (bind(candidate, address->ai_addr, (socklen_t)address->ai_addrlen) == 0 && listen(candidate, 16) == 0) { descriptor = candidate; break; }
        close(candidate);
    }
    freeaddrinfo(addresses);
    return descriptor;
}

static int VKAcceptTCPClient(int listener) {
    int descriptor = accept(listener, NULL, NULL);
    if (descriptor >= 0) VKConfigureSocket(descriptor);
    return descriptor;
}

static BOOL VKSendNetworkMessage(VKTCPChannel *channel, NSString *message) {
    NSData *data = [message dataUsingEncoding:NSUTF8StringEncoding];
    if (!data || data.length > VKNetworkMaxMessage) return NO;
    uint32_t length = CFSwapInt32HostToBig((uint32_t)data.length);
    return VKSocketSendAll(channel.descriptor, &length, sizeof(length)) && VKSocketSendAll(channel.descriptor, data.bytes, data.length);
}

static NSString *VKReceiveNetworkMessage(VKTCPChannel *channel) {
    uint32_t encodedLength = 0;
    if (!VKSocketReceiveAll(channel.descriptor, &encodedLength, sizeof(encodedLength))) return nil;
    uint32_t length = CFSwapInt32BigToHost(encodedLength);
    if (length > VKNetworkMaxMessage) return nil;
    NSMutableData *data = [NSMutableData dataWithLength:length];
    if (length && !VKSocketReceiveAll(channel.descriptor, data.mutableBytes, length)) return nil;
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

static NSDictionary *commandTable(void) {
    static NSDictionary *commands;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSArray *definitions = @[
            @[@(VKText), @2, @"text string_text declare_text"],
            @[@(VKSet), @2, @"set assign store"],
            @[@(VKAdd), @2, @"add"],
            @[@(VKSubtract), @2, @"subtract sub minus"],
            @[@(VKMultiply), @2, @"multiply mul times"],
            @[@(VKDivide), @2, @"divide div quotient"],
            @[@(VKModulo), @2, @"modulo mod remainder"],
            @[@(VKPower), @2, @"power pow exponent"],
            @[@(VKConcat), @(-2), @"concat append join"],
            @[@(VKFormat), @2, @"format format_text"],
            @[@(VKUpper), @1, @"upper uppercase capitalize"],
            @[@(VKLower), @1, @"lower lowercase decapitalize"],
            @[@(VKLength), @1, @"length len size"],
            @[@(VKEqual), @2, @"equal equals eq"],
            @[@(VKNotEqual), @2, @"not_equal differs neq"],
            @[@(VKLess), @2, @"less below lt"],
            @[@(VKLessEqual), @2, @"less_equal at_most lte"],
            @[@(VKGreater), @2, @"greater above gt"],
            @[@(VKGreaterEqual), @2, @"greater_equal at_least gte"],
            @[@(VKNot), @1, @"not invert negate_boolean"],
            @[@(VKAnd), @2, @"and both logical_and"],
            @[@(VKOr), @2, @"or either logical_or"],
            @[@(VKNegate), @1, @"negate negative negate_number"],
            @[@(VKAbs), @1, @"abs absolute magnitude"],
            @[@(VKRound), @1, @"round nearest round_number"],
            @[@(VKFloor), @1, @"floor round_down downward"],
            @[@(VKCeil), @1, @"ceil round_up ceiling"],
            @[@(VKSqrt), @1, @"sqrt square_root root"],
            @[@(VKOut), @1, @"out print output"],
            @[@(VKHalt), @0, @"halt stop end"],
            @[@(VKLabel), @1, @"label mark anchor"],
            @[@(VKJump), @1, @"jump goto branch"],
            @[@(VKIf), @2, @"if when branch_if"],
            @[@(VKUnless), @2, @"unless when_not branch_unless"],
            @[@(VKWindow), @3, @"window ui_window make_window"],
            @[@(VKUILabel), @5, @"ui_label ui_text make_label"],
            @[@(VKUIButton), @6, @"ui_button ui_action make_button"],
            @[@(VKUIInput), @5, @"ui_input ui_field make_input"],
            @[@(VKMin), @2, @"min minimum smaller"],
            @[@(VKMax), @2, @"max maximum larger"],
            @[@(VKSin), @1, @"sin sine sine_radians"],
            @[@(VKCos), @1, @"cos cosine cosine_radians"],
            @[@(VKTan), @1, @"tan tangent tangent_radians"],
            @[@(VKAsin), @1, @"asin arcsine inverse_sine"],
            @[@(VKAcos), @1, @"acos arccosine inverse_cosine"],
            @[@(VKAtan), @1, @"atan arctangent inverse_tangent"],
            @[@(VKLog), @1, @"log natural_log ln"],
            @[@(VKLog10), @1, @"log10 common_log decimal_log"],
            @[@(VKExp), @1, @"exp exponential e_power"],
            @[@(VKSign), @1, @"sign signum number_sign"],
            @[@(VKTruncate), @1, @"truncate trunc integer_part"],
            @[@(VKIsNumber), @1, @"is_number numeric is_numeric"],
            @[@(VKIsText), @1, @"is_text textual is_string"],
            @[@(VKEmpty), @1, @"empty is_empty text_empty"],
            @[@(VKTrim), @1, @"trim strip trim_whitespace"],
            @[@(VKContains), @2, @"contains includes text_contains"],
            @[@(VKStartsWith), @2, @"starts_with begins_with has_prefix"],
            @[@(VKEndsWith), @2, @"ends_with finishes_with has_suffix"],
            @[@(VKReplace), @3, @"replace replace_all text_replace"],
            @[@(VKUIColor), @1, @"ui_color ui_colour set_ui_color"],
            @[@(VKUIShortcut), @2, @"ui_shortcut shortcut ui_key"],
            @[@(VKUINote), @3, @"ui_note play_note note"],
            @[@(VKUIKeynote), @4, @"ui_keynote key_note instrument_key"],
            @[@(VKUISound), @1, @"ui_sound play_sound sound_file"],
            @[@(VKUIKeyboard), @2, @"ui_keyboard instrument_keyboard keyboard"],
            @[@(VKUIAutoTurn), @1, @"ui_auto_turn auto_turn ui_rotate"],
            @[@(VKImport), @(-1), @"import"],
            @[@(VKNativeCall), @(-3), @"native_call"],
            @[@(VKUIID), @1, @"ui_id"],
            @[@(VKUIBind), @2, @"ui_bind"],
            @[@(VKUIScene3D), @4, @"ui_scene3d scene3d make_scene3d"],
            @[@(VKUICamera3D), @3, @"ui_camera3d camera3d scene_camera"],
            @[@(VKUILight3D), @4, @"ui_light3d light3d scene_light"],
            @[@(VKUIBox3D), @7, @"ui_box3d box3d cube3d ui_cube"],
            @[@(VKUISphere3D), @5, @"ui_sphere3d sphere3d ui_sphere"],
            @[@(VKUICylinder3D), @6, @"ui_cylinder3d cylinder3d ui_cylinder"],
            @[@(VKUICone3D), @7, @"ui_cone3d cone3d ui_cone"],
            @[@(VKUITorus3D), @6, @"ui_torus3d torus3d ui_torus"],
            @[@(VKUIPlane3D), @6, @"ui_plane3d plane3d ui_plane"],
            @[@(VKUISpin3D), @2, @"ui_spin3d spin3d spin_object"],
            @[@(VKTerminalRun), @1, @"terminal_run run_terminal terminal_command"],
            @[@(VKTerminalEcho), @1, @"terminal_echo echo_terminal"],
            @[@(VKTerminalKeywords), @0, @"terminal_keywords terminal_help"],
            @[@(VKCite), @4, @"cite citation reference source_cite"],
            @[@(VKUIScene2D), @4, @"ui_scene2d scene2d game2d"],
            @[@(VKUIRect2D), @6, @"ui_rect2d rect2d game_rect"],
            @[@(VKUICircle2D), @5, @"ui_circle2d circle2d game_circle"],
            @[@(VKUIVelocity2D), @3, @"ui_velocity2d velocity2d game_velocity"],
            @[@(VKUIKeyMove2D), @4, @"ui_keymove2d keymove2d game_keymove"],
            @[@(VKServerScript), @0, @"server_script serverscript"],
            @[@(VKLocalScript), @0, @"local_script localscript"],
            @[@(VKNetListen), @2, @"net_listen network_listen"],
            @[@(VKNetConnect), @2, @"net_connect connect_ip network_connect"],
            @[@(VKNetSend), @1, @"net_send network_send"],
            @[@(VKNetReceive), @1, @"net_receive network_receive"],
            @[@(VKNetClose), @0, @"net_close network_close"],
            @[@(VKNetListenMulti), @3, @"net_listen_multi network_listen_multi"],
            @[@(VKNetSendTo), @2, @"net_send_to network_send_to"],
            @[@(VKNetReceiveFrom), @2, @"net_receive_from network_receive_from"],
            @[@(VKNetBroadcast), @1, @"net_broadcast network_broadcast"],
            @[@(VKUIPhysics2D), @3, @"ui_physics2d physics2d game_physics"],
            @[@(VKUIGravity2D), @2, @"ui_gravity2d gravity2d game_gravity"],
            @[@(VKUIFrame2D), @0, @"ui_frame2d frame2d game_update"],
            @[@(VKUIEndFrame2D), @0, @"ui_end_frame2d end_frame2d game_end_update"],
            @[@(VKUIMove2D), @3, @"ui_move2d move2d game_move"],
            @[@(VKUIForce2D), @3, @"ui_force2d force2d game_force"],
            @[@(VKUISetVelocity2D), @3, @"ui_set_velocity2d set_velocity2d game_set_velocity"],
            @[@(VKUIPhysics3D), @3, @"ui_physics3d physics3d game_physics3d"],
            @[@(VKUIGravity3D), @3, @"ui_gravity3d gravity3d game_gravity3d"],
            @[@(VKUIFrame3D), @0, @"ui_frame3d frame3d game_update3d"],
            @[@(VKUIEndFrame3D), @0, @"ui_end_frame3d end_frame3d game_end_update3d"],
            @[@(VKUIMove3D), @4, @"ui_move3d move3d game_move3d"],
            @[@(VKUIForce3D), @4, @"ui_force3d force3d game_force3d"],
            @[@(VKUISetVelocity3D), @4, @"ui_set_velocity3d set_velocity3d game_set_velocity3d"],
            @[@(VKUIVelocity3D), @4, @"ui_velocity3d velocity3d game_velocity3d"],
            @[@(VKUIMesh3D), @6, @"ui_mesh3d"],
            @[@(VKEncode), @2, @"encode encode_text text_encode"],
            @[@(VKDecode), @2, @"decode decode_text text_decode"],
            @[@(VKCodecList), @0, @"codec_list list_codecs codecs"],
            @[@(VKAIConfigure), @2, @"ai_config ai_configure ai_setup"],
            @[@(VKTrain), @2, @"train ai_train ai_learn ai_remember train_weights ai_train_weights ai_adapter ai_weights"],
            @[@(VKAIClear), @0, @"ai_clear clear_knowledge ai_forget"],
            @[@(VKAIAsk), @2, @"ai_ask ask_ai ai_query"],
            @[@(VKUIKeyMove3D), @5, @"ui_keymove3d keymove3d game_keymove3d"],
            @[@(VKUIVoxel3D), @4, @"ui_voxel3d"],
            @[@(VKUIVoxelControls3D), @2, @"ui_voxel_controls3d"],
            @[@(VKUIRemove3D), @1, @"ui_remove3d"],
            @[@(VKUIFollow3D), @3, @"ui_follow3d follow3d game_follow3d"],
            @[@(VKUIAnimate3D), @5, @"ui_animate3d animate3d game_animate3d"],
            @[@(VKClamp), @3, @"clamp clamp_number limit_range"],
            @[@(VKNetPeerCount), @1, @"net_peer_count network_peer_count"],
            @[@(VKTrack), @2, @"track track_set game_track"],
            @[@(VKTrackAdd), @2, @"track_add game_track_add"],
            @[@(VKTrackCount), @1, @"track_count game_track_count"],
            @[@(VKTrackMin), @2, @"track_min game_track_min"],
            @[@(VKTrackMax), @2, @"track_max game_track_max"],
            @[@(VKTrackReset), @1, @"track_reset game_track_reset"],
            @[@(VKSave), @1, @"save save_game game_save"],
            @[@(VKLoad), @1, @"load load_game game_load"],
            @[@(VKUIOnClick), @2, @"ui_onclick on_click button_callback on_button_click"],
            @[@(VKList), @1, @"list list_create create_list"],
            @[@(VKListAppend), @2, @"list_append append_item push_item"],
            @[@(VKListGet), @3, @"list_get get_item"],
            @[@(VKListSet), @3, @"list_set set_item"],
            @[@(VKListRemove), @2, @"list_remove remove_item"],
            @[@(VKListSlice), @4, @"list_slice slice_list"],
            @[@(VKIsList), @1, @"is_list"],
            @[@(VKIsMap), @1, @"is_map"],
            @[@(VKMap), @1, @"map map_create create_map"],
            @[@(VKMapSet), @3, @"map_set set_map"],
            @[@(VKMapGet), @3, @"map_get get_map"],
            @[@(VKMapRemove), @2, @"map_remove remove_map"],
            @[@(VKMapHas), @3, @"map_has has_map_key"],
            @[@(VKScope), @0, @"scope"],
            @[@(VKEndScope), @0, @"end_scope"],
            @[@(VKFunction), @(-1), @"function fn"],
            @[@(VKEndFunction), @0, @"end_function end_fn"],
            @[@(VKCall), @(-2), @"call invoke"],
            @[@(VKReturn), @1, @"return"],
            @[@(VKTry), @2, @"try"],
            @[@(VKEndTry), @0, @"end_try"]
        ];
        NSMutableDictionary *table = [NSMutableDictionary dictionary];
        for (NSArray *definition in definitions) {
            for (NSString *alias in [definition[2] componentsSeparatedByString:@" "]) {
                NSArray *prefixes = ([definition[0] unsignedCharValue] == VKAdd || [definition[0] unsignedCharValue] == VKImport) ? @[@""] : @[@"", @"vk_", @"do_", @"op_"];
                for (NSString *prefix in prefixes) table[[prefix stringByAppendingString:alias]] = @[definition[0], definition[1]];
            }
        }
        commands = [table copy];
    });
    return commands;
}

static NSArray<NSString *> *baseKeywords(void) {
    static NSArray *keywords;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ keywords = [[commandTable() allKeys] sortedArrayUsingSelector:@selector(compare:)]; });
    return keywords;
}

static BOOL opcodeIs2DGameInstruction(VKOpcode opcode) {
    return opcode == VKUIScene2D || opcode == VKUIRect2D || opcode == VKUICircle2D ||
    opcode == VKUIVelocity2D || opcode == VKUIKeyMove2D || opcode == VKUIPhysics2D ||
    opcode == VKUIGravity2D || opcode == VKUIFrame2D || opcode == VKUIEndFrame2D ||
    opcode == VKUIMove2D || opcode == VKUIForce2D || opcode == VKUISetVelocity2D;
}

static BOOL opcodeIs3DGameInstruction(VKOpcode opcode) {
    return opcode == VKUIPhysics3D || opcode == VKUIGravity3D || opcode == VKUIFrame3D || opcode == VKUIEndFrame3D ||
        opcode == VKUIMove3D || opcode == VKUIForce3D || opcode == VKUISetVelocity3D || opcode == VKUIVelocity3D || opcode == VKUIMesh3D || opcode == VKUIKeyMove3D ||
        opcode == VKUIVoxel3D || opcode == VKUIVoxelControls3D || opcode == VKUIRemove3D || opcode == VKUIFollow3D || opcode == VKUIAnimate3D;
}

static BOOL opcodeIsUIInstruction(VKOpcode opcode) {
    return (opcode >= VKWindow && opcode <= VKUIInput) ||
        (opcode >= VKUIColor && opcode <= VKUIAutoTurn) || opcode == VKUIID || opcode == VKUIBind || opcode == VKUIOnClick ||
        (opcode >= VKUIScene3D && opcode <= VKUISpin3D) || opcodeIs2DGameInstruction(opcode) || opcodeIs3DGameInstruction(opcode);
}

static BOOL opcodeIsFrameCallbackInstruction(VKOpcode opcode) {
    switch (opcode) {
        case VKText: case VKSet: case VKAdd: case VKSubtract: case VKMultiply: case VKDivide: case VKModulo: case VKPower:
        case VKMin: case VKMax: case VKClamp: case VKEqual: case VKNotEqual: case VKLess: case VKLessEqual: case VKGreater: case VKGreaterEqual:
        case VKNot: case VKAnd: case VKOr: case VKNegate: case VKAbs: case VKRound: case VKFloor: case VKCeil: case VKSqrt:
        case VKSin: case VKCos: case VKTan: case VKAsin: case VKAcos: case VKAtan: case VKLog: case VKLog10: case VKExp:
        case VKSign: case VKTruncate: case VKLabel: case VKJump: case VKIf: case VKUnless:
        case VKUIMove2D: case VKUIForce2D: case VKUISetVelocity2D:
        case VKUIMove3D: case VKUIForce3D: case VKUISetVelocity3D: case VKUIRemove3D:
        case VKTrack: case VKTrackAdd: case VKTrackCount: case VKTrackMin: case VKTrackMax: case VKTrackReset: return YES;
        default: return NO;
    }
}

static NSArray *commandForKeyword(NSString *keyword) {
    return commandTable()[keyword];
}

static NSArray<NSString *> *tokenize(NSString *line, NSString **error) {
    NSMutableArray *tokens = [NSMutableArray array];
    NSUInteger position = 0;
    NSCharacterSet *spaces = [NSCharacterSet whitespaceCharacterSet];
    while (position < line.length) {
        unichar character = [line characterAtIndex:position];
        if ([spaces characterIsMember:character]) { position++; continue; }
        if (character == '#') break;
        NSUInteger start = position;
        if (character == '"') {
            position++;
            BOOL escaped = NO;
            BOOL closed = NO;
            while (position < line.length) {
                character = [line characterAtIndex:position++];
                if (!escaped && character == '"') { closed = YES; break; }
                if (!escaped && character == '\\') escaped = YES;
                else escaped = NO;
            }
            if (!closed) { *error = @"Unterminated string."; return nil; }
        } else {
            while (position < line.length && ![spaces characterIsMember:[line characterAtIndex:position]] && [line characterAtIndex:position] != '#') position++;
        }
        [tokens addObject:[line substringWithRange:NSMakeRange(start, position - start)]];
    }
    return tokens;
}

static void appendString(NSMutableData *data, NSString *string) {
    NSData *encoded = [string dataUsingEncoding:NSUTF8StringEncoding];
    uint32_t length = CFSwapInt32HostToBig((uint32_t)encoded.length);
    [data appendBytes:&length length:4];
    [data appendData:encoded];
}

static BOOL VKArityMatches(NSUInteger operandCount, NSInteger expected) {
    return expected >= 0 ? operandCount == (NSUInteger)expected : operandCount >= (NSUInteger)-expected;
}

static id valueOf(NSString *token, NSDictionary *variables, NSString **error) {
    if ([token hasPrefix:@"$"]) {
        id value = variables[[token substringFromIndex:1]];
        if (!value) *error = [NSString stringWithFormat:@"Unknown variable %@.", token];
        return value;
    }
    if ([token hasPrefix:@"\""]) {
        NSData *json = [[NSString stringWithFormat:@"[%@]", token] dataUsingEncoding:NSUTF8StringEncoding];
        NSArray *array = [NSJSONSerialization JSONObjectWithData:json options:0 error:nil];
        if (!array || ![array.firstObject isKindOfClass:[NSString class]]) *error = @"Invalid quoted string.";
        return array.firstObject;
    }
    NSScanner *scanner = [NSScanner scannerWithString:token];
    double number;
    if ([scanner scanDouble:&number] && scanner.isAtEnd && isfinite(number)) return @(number);
    return token;
}

static BOOL VKValidStateVariableName(NSString *name) {
    if (!name.length || name.length > 256 || [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[name characterAtIndex:0]]) return NO;
    NSCharacterSet *invalid = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"] invertedSet];
    return [name rangeOfCharacterFromSet:invalid].location == NSNotFound;
}

static BOOL VKStringContainsNUL(NSString *value) {
    const char *utf8 = value.UTF8String;
    return !utf8 || strlen(utf8) != [value lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
}

static NSString *VKDisplayValue(id value) {
    if ([value isKindOfClass:NSArray.class] || [value isKindOfClass:NSDictionary.class]) {
        NSData *data = [NSJSONSerialization dataWithJSONObject:value options:NSJSONWritingSortedKeys error:nil];
        NSString *json = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        if (json) return json;
    }
    return [value description] ?: @"";
}

static BOOL VKValidStateValue(id value, NSUInteger depth) {
    if (depth > 128) return NO;
    if ([value isKindOfClass:NSString.class]) return !VKStringContainsNUL(value);
    if ([value isKindOfClass:NSNumber.class]) return isfinite([value doubleValue]);
    if ([value isKindOfClass:NSArray.class]) {
        for (id item in value) if (!VKValidStateValue(item, depth + 1)) return NO;
        return YES;
    }
    if ([value isKindOfClass:NSDictionary.class]) {
        for (id key in value) {
            if (![key isKindOfClass:NSString.class] || VKStringContainsNUL(key) || !VKValidStateValue(value[key], depth + 1)) return NO;
        }
        return YES;
    }
    return NO;
}

static BOOL VKCollectionIndex(id value, NSUInteger limit, BOOL allowEnd, NSUInteger *index, NSString **error) {
    if (![value isKindOfClass:NSNumber.class]) {
        if (error) *error = @"List index must be a nonnegative integer.";
        return NO;
    }
    double number = [value doubleValue];
    if (!isfinite(number) || number < 0 || floor(number) != number) {
        if (error) *error = @"List index must be a nonnegative integer.";
        return NO;
    }
    if (number > (double)limit || (!allowEnd && number == (double)limit)) {
        if (error) *error = @"List index is out of bounds.";
        return NO;
    }
    *index = (NSUInteger)number;
    return YES;
}

static BOOL VKMapKey(id value, NSString **key, NSString **error) {
    if (![value isKindOfClass:NSString.class] || VKStringContainsNUL(value)) {
        if (error) *error = @"Map keys must be text without NUL characters.";
        return NO;
    }
    *key = value;
    return YES;
}

static NSString *VKFormatTemplate(NSString *format, NSDictionary *variables, NSString **error) {
    NSMutableString *result = [NSMutableString string];
    for (NSUInteger index = 0; index < format.length; index++) {
        unichar character = [format characterAtIndex:index];
        if (character == '{') {
            if (index + 1 < format.length && [format characterAtIndex:index + 1] == '{') {
                [result appendString:@"{"];
                index++;
                continue;
            }
            NSRange closing = [format rangeOfString:@"}" options:0 range:NSMakeRange(index + 1, format.length - index - 1)];
            if (closing.location == NSNotFound) {
                if (error) *error = @"format template has an unmatched opening brace.";
                return nil;
            }
            NSString *name = [format substringWithRange:NSMakeRange(index + 1, closing.location - index - 1)];
            if (!VKValidStateVariableName(name)) {
                if (error) *error = @"format placeholder must be a variable name.";
                return nil;
            }
            id value = variables[name];
            if (!value) {
                if (error) *error = [NSString stringWithFormat:@"Unknown variable $%@.", name];
                return nil;
            }
            [result appendString:VKDisplayValue(value)];
            index = closing.location;
        } else if (character == '}') {
            if (index + 1 < format.length && [format characterAtIndex:index + 1] == '}') {
                [result appendString:@"}"];
                index++;
            } else {
                if (error) *error = @"format template has an unmatched closing brace.";
                return nil;
            }
        } else {
            [result appendString:[format substringWithRange:NSMakeRange(index, 1)]];
        }
    }
    return result;
}

static BOOL VKSaveGameState(NSDictionary *variables, NSString *path, NSString **error) {
    if (!path.length) { if (error) *error = @"save needs a nonempty file path."; return NO; }
    for (NSString *name in variables) {
        if (!VKValidStateVariableName(name) || !VKValidStateValue(variables[name], 0)) {
            if (error) *error = @"Game state contains an unsupported variable.";
            return NO;
        }
    }
    NSDictionary *save = @{@"format": @"VKGS", @"version": @1, @"variables": variables};
    NSError *serializationError = nil;
    NSData *data = [NSJSONSerialization dataWithJSONObject:save options:NSJSONWritingSortedKeys error:&serializationError];
    if (!data) { if (error) *error = [NSString stringWithFormat:@"Could not encode game state: %@", serializationError.localizedDescription]; return NO; }
    NSError *writeError = nil;
    if (![data writeToFile:path options:NSDataWritingAtomic error:&writeError]) {
        if (error) *error = [NSString stringWithFormat:@"Could not write game save: %@", writeError.localizedDescription];
        return NO;
    }
    return YES;
}

static BOOL VKLoadGameState(NSMutableDictionary *variables, NSString *path, NSString **error) {
    if (!path.length) { if (error) *error = @"load needs a nonempty file path."; return NO; }
    NSError *readError = nil;
    NSDictionary *attributes = [NSFileManager.defaultManager attributesOfItemAtPath:path error:&readError];
    if (!attributes) { if (error) *error = [NSString stringWithFormat:@"Could not read game save: %@", readError.localizedDescription]; return NO; }
    NSData *data = [NSData dataWithContentsOfFile:path options:0 error:&readError];
    if (!data) { if (error) *error = [NSString stringWithFormat:@"Could not read game save: %@", readError.localizedDescription]; return NO; }
    NSError *parseError = nil;
    id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&parseError];
    NSDictionary *root = [parsed isKindOfClass:NSDictionary.class] ? parsed : nil;
    NSDictionary *savedVariables = [root[@"variables"] isKindOfClass:NSDictionary.class] ? root[@"variables"] : nil;
    if (![root[@"format"] isEqual:@"VKGS"] || ![root[@"version"] isEqual:@1] || !savedVariables) {
        if (error) *error = [NSString stringWithFormat:@"Invalid Vektkove game save%@.", parseError ? [NSString stringWithFormat:@": %@", parseError.localizedDescription] : @""];
        return NO;
    }
    NSMutableDictionary *validated = [NSMutableDictionary dictionaryWithCapacity:savedVariables.count];
    for (id name in savedVariables) {
        id value = savedVariables[name];
        if (![name isKindOfClass:NSString.class] || !VKValidStateVariableName(name) || !VKValidStateValue(value, 0)) {
            if (error) *error = @"Invalid variable in Vektkove game save.";
            return NO;
        }
        validated[name] = value;
    }
    [variables setDictionary:validated];
    return YES;
}

static BOOL VKApplyTracker(VKOpcode opcode, NSMutableDictionary *variables, NSString *name, id value, NSString **error) {
    if (!VKValidStateVariableName(name)) { if (error) *error = @"Invalid game tracker name."; return NO; }
    id current = variables[name];
    if (opcode == VKTrack) {
        variables[name] = value;
        return YES;
    }
    if (opcode == VKTrackReset) {
        variables[name] = @0;
        return YES;
    }
    if (opcode == VKTrackCount || opcode == VKTrackAdd) {
        double amount = opcode == VKTrackCount ? 1 : [value isKindOfClass:NSNumber.class] ? [value doubleValue] : NAN;
        if ((current && ![current isKindOfClass:NSNumber.class]) || !isfinite(amount)) {
            if (error) *error = @"Numeric game trackers require numeric values.";
            return NO;
        }
        double result = (current ? [current doubleValue] : 0) + amount;
        if (!isfinite(result)) { if (error) *error = @"Game tracker value must remain finite."; return NO; }
        variables[name] = @(result);
        return YES;
    }
    if (![value isKindOfClass:NSNumber.class] || (current && ![current isKindOfClass:NSNumber.class])) {
        if (error) *error = @"Numeric game trackers require numeric values.";
        return NO;
    }
    double next = [value doubleValue];
    double result = !current ? next : opcode == VKTrackMin ? fmin([current doubleValue], next) : fmax([current doubleValue], next);
    if (!isfinite(result)) { if (error) *error = @"Game tracker value must remain finite."; return NO; }
    variables[name] = @(result);
    return YES;
}

static NSNumber *VKFunctionOwnerAtIndex(NSDictionary<NSString *, NSDictionary *> *functions, NSUInteger instructionIndex) {
    for (NSDictionary *function in functions.allValues) {
        NSUInteger start = [function[@"start"] unsignedIntegerValue];
        NSUInteger end = [function[@"end"] unsignedIntegerValue];
        if (instructionIndex >= start && instructionIndex <= end) return function[@"start"];
    }
    return nil;
}

static BOOL VKRecoverTryError(NSMutableArray<NSDictionary *> *handlers, NSUInteger callDepth,
        NSUInteger scopeDepth, NSMutableDictionary **variables,
        NSDictionary<NSString *, NSNumber *> *labels, NSUInteger *index,
        NSString *message, NSString **error) {
    NSDictionary *handler = handlers.lastObject;
    if (!handler || [handler[@"callDepth"] unsignedIntegerValue] != callDepth ||
            [handler[@"scopeDepth"] unsignedIntegerValue] != scopeDepth) return NO;
    NSString *name = handler[@"errorName"];
    NSNumber *destination = labels[handler[@"label"]];
    if (!destination || !VKValidStateVariableName(name)) return NO;
    (*variables)[name] = message.length ? message : @"Runtime error.";
    *index = destination.unsignedIntegerValue;
    [handlers removeLastObject];
    if (error) *error = nil;
    return YES;
}

@interface VKEngine (CallbackExecution)
+ (NSString *)run:(NSData *)bytecode ui:(NSMutableArray *)ui variables:(NSMutableDictionary *)variables startLabel:(NSString *)startLabel error:(NSString **)error;
@end

@implementation VKEngine
+ (NSArray<NSString *> *)keywords {
    NSMutableArray *result = [NSMutableArray arrayWithCapacity:self.keywordCount];
    for (NSUInteger index = 0; index < self.keywordCount; index++) [result addObject:[self keywordAtIndex:index]];
    return result;
}

+ (NSUInteger)baseKeywordCount { return baseKeywords().count; }
+ (NSUInteger)keywordCount { return self.baseKeywordCount; }
+ (NSString *)keywordAtIndex:(NSUInteger)index {
    return index < self.baseKeywordCount ? baseKeywords()[index] : nil;
}

+ (NSString *)helpForKeyword:(NSString *)keyword {
    NSArray *command = commandForKeyword(keyword.lowercaseString);
    if (!command) return nil;
    static NSDictionary *descriptions;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        descriptions = @{
            @(VKText): @"name value - Store the value as text.", @(VKSet): @"name value - Store a value in a variable.",
            @(VKAdd): @"name value - Add a number to the variable.", @(VKSubtract): @"name value - Subtract a number from the variable.",
            @(VKMultiply): @"name value - Multiply the variable by a number.", @(VKDivide): @"name value - Divide the variable by a nonzero number.",
            @(VKModulo): @"name value - Store the remainder after division by a nonzero number.", @(VKPower): @"name value - Raise the variable to a power.",
            @(VKConcat): @"name value... - Append each value as text, from left to right.",
            @(VKFormat): @"name template - Replace {name} placeholders with variable values; use {{ and }} for literal braces.",
            @(VKScope): @"none - Begin a local variable scope.",
            @(VKEndScope): @"none - Restore the values from before the matching scope.",
            @(VKFunction): @"name parameter... - Define a reusable function with local variables.",
            @(VKEndFunction): @"none - End the current function definition.",
            @(VKCall): @"result name argument... - Call a function and store its returned value.",
            @(VKReturn): @"value - Return a value from the current function.",
            @(VKUpper): @"name - Convert the value to uppercase text.",
            @(VKLower): @"name - Convert the value to lowercase text.", @(VKLength): @"name - Replace the value with its UTF-16 text length.",
            @(VKEqual): @"name value - Store 1 when the values are equal, otherwise 0.", @(VKNotEqual): @"name value - Store 1 when the values differ, otherwise 0.",
            @(VKLess): @"name value - Store 1 if the number is smaller, otherwise 0.", @(VKLessEqual): @"name value - Store 1 if the number is no greater, otherwise 0.",
            @(VKGreater): @"name value - Store 1 if the number is larger, otherwise 0.", @(VKGreaterEqual): @"name value - Store 1 if the number is no smaller, otherwise 0.",
            @(VKNot): @"name - Invert the numeric boolean.", @(VKAnd): @"name value - Store the logical AND of two numbers.",
            @(VKOr): @"name value - Store the logical OR of two numbers.", @(VKNegate): @"name - Negate the number.",
            @(VKAbs): @"name - Store the absolute value.", @(VKRound): @"name - Round to the nearest integer, halfway away from zero.",
            @(VKFloor): @"name - Round down.", @(VKCeil): @"name - Round up.", @(VKSqrt): @"name - Calculate the square root.",
            @(VKOut): @"value - Write the value to output.", @(VKHalt): @"- Stop execution.",
            @(VKLabel): @"label - Mark a jump destination.", @(VKJump): @"label - Jump to a label.",
            @(VKIf): @"value label - Jump when the value is true.", @(VKUnless): @"value label - Jump when the value is false.",
            @(VKWindow): @"title width height - Create the program window.", @(VKUILabel): @"text x y width height - Add a label to the window.",
            @(VKUIButton): @"text x y width height message - Add a button that displays a message.", @(VKUIInput): @"placeholder x y width height - Add a text input.",
            @(VKMin): @"name value - Store the smaller number.", @(VKMax): @"name value - Store the larger number.",
            @(VKSin): @"name - Store the sine in radians.", @(VKCos): @"name - Store the cosine in radians.", @(VKTan): @"name - Store the tangent in radians.",
            @(VKAsin): @"name - Store the inverse sine in radians.", @(VKAcos): @"name - Store the inverse cosine in radians.", @(VKAtan): @"name - Store the inverse tangent in radians.",
            @(VKLog): @"name - Store the natural logarithm.", @(VKLog10): @"name - Store the base-10 logarithm.", @(VKExp): @"name - Store e raised to the number.",
            @(VKSign): @"name - Store -1, 0, or 1 according to the number's sign.", @(VKTruncate): @"name - Remove the fractional part toward zero.",
            @(VKIsNumber): @"name - Store 1 if the value is numeric, otherwise 0.", @(VKIsText): @"name - Store 1 if the value is text, otherwise 0.",
            @(VKEmpty): @"name - Store 1 if the text representation is empty, otherwise 0.", @(VKTrim): @"name - Remove leading and trailing whitespace.",
            @(VKContains): @"name value - Store 1 if the text contains the value, otherwise 0.", @(VKStartsWith): @"name value - Store 1 if the text starts with the value, otherwise 0.",
            @(VKEndsWith): @"name value - Store 1 if the text ends with the value, otherwise 0.", @(VKReplace): @"name search replacement - Replace all non-empty search text with the replacement.",
            @(VKUIColor): @"\"#RRGGBB\" - Set the color of subsequent UI elements.",
            @(VKUIShortcut): @"key message - Show a message when the key is pressed in the program window.",
            @(VKUINote): @"instrument note seconds - Play a piano or guitar MIDI note when the window opens.",
            @(VKUIKeynote): @"key instrument note seconds - Play a MIDI note when the key is pressed in the program window.",
            @(VKUISound): @"path - Play a local audio file when the window opens.",
            @(VKUIKeyboard): @"instrument base_note - Bind piano or guitar notes to a focused window keyboard.",
            @(VKUIAutoTurn): @"seconds - Rotate the preceding UI control continuously.",
            @(VKImport): @"ui - Enable native UI instructions, or native alias \"path\" - load a shared library.",
            @(VKNativeCall): @"result alias function argument... - Call an imported native library through the JSON ABI.",
            @(VKUIID): @"id - Name the preceding label, input, button, or 3D object.",
            @(VKUIBind): @"id variable - Bind an input or label to a text variable.",
            @(VKUIScene3D): @"x y width height - Add an interactive 3D viewport.",
            @(VKUICamera3D): @"x y z - Position the 3D camera looking at the origin.",
            @(VKUILight3D): @"x y z intensity - Add a white point light.",
            @(VKUIBox3D): @"x y z width height depth color - Add a colored box.",
            @(VKUISphere3D): @"x y z radius color - Add a colored sphere.",
            @(VKUICylinder3D): @"x y z radius height color - Add a colored cylinder.",
            @(VKUICone3D): @"x y z top_radius bottom_radius height color - Add a colored cone.",
            @(VKUITorus3D): @"x y z ring_radius pipe_radius color - Add a colored torus.",
            @(VKUIPlane3D): @"x y z width height color - Add a colored plane.",
            @(VKUISpin3D): @"id seconds - Rotate a named 3D object continuously.",
            @(VKTerminalRun): @"keyword - Run a built-in utility: help, date, or pwd. Does not launch a shell.",
            @(VKTerminalEcho): @"value - Write text to program output without invoking a shell.",
            @(VKTerminalKeywords): @"- List the available terminal utility keywords.",
            @(VKCite): @"author title year url - Format and print an author-date citation.",
            @(VKUIScene2D): @"x y width height - Add a bounded interactive 2D game scene.",
            @(VKUIRect2D): @"id x y width height color - Add a moving rectangle to the 2D scene.",
            @(VKUICircle2D): @"id x y diameter color - Add a moving circle to the 2D scene.",
            @(VKUIVelocity2D): @"id dx dy - Set an object's velocity in scene units per second; it bounces at scene edges.",
            @(VKUIKeyMove2D): @"id key dx dy - Move an object by dx and dy when the key is pressed.",
            @(VKServerScript): @"- Mark this file as the server entry point. Must be the first instruction.",
            @(VKLocalScript): @"- Mark this file as the local/client entry point. Must be the first instruction.",
            @(VKNetListen): @"address port - Bind the specified address and accept one TCP client. Server scripts only.",
            @(VKNetConnect): @"address port - Connect to the explicitly supplied TCP server. Local scripts only.",
            @(VKNetSend): @"value - Send one UTF-8 message (maximum 16 KiB) over the current connection.",
            @(VKNetReceive): @"name - Receive one UTF-8 message (maximum 16 KiB) into a variable.",
            @(VKNetClose): @"- Close the current network connection and all server clients.",
            @(VKNetListenMulti): @"address port clients - Accept 2 to 16 clients. Server scripts only.",
            @(VKNetSendTo): @"client_id value - Send one message to an accepted client.",
            @(VKNetReceiveFrom): @"client_variable message_variable - Receive from any accepted client and store its 1-based id and message.",
            @(VKNetBroadcast): @"value - Send one message to every accepted client.",
            @(VKUIPhysics2D): @"id mass restitution - Configure a body; mass 0 is static and restitution is 0 to 1.",
            @(VKUIGravity2D): @"x y - Set the 2D scene gravity vector.",
            @(VKUIFrame2D): @"- Begin a per-frame script callback block.",
            @(VKUIEndFrame2D): @"- End the per-frame callback block.",
            @(VKUIMove2D): @"id dx dy - Move an object from a frame callback.",
            @(VKUIForce2D): @"id fx fy - Apply force to a dynamic object from a frame callback.",
            @(VKUISetVelocity2D): @"id vx vy - Set an object's velocity from a frame callback.",
            @(VKUIPhysics3D): @"id mass restitution - Configure a 3D body; box and sphere pairs use shape-aware collision.",
            @(VKUIGravity3D): @"x y z - Set the 3D scene gravity vector.",
            @(VKUIFrame3D): @"- Begin a per-frame 3D callback block.",
            @(VKUIEndFrame3D): @"- End the 3D callback block.",
            @(VKUIMove3D): @"id dx dy dz - Move a 3D object from a frame callback.",
            @(VKUIForce3D): @"id fx fy fz - Apply force to a dynamic 3D object.",
            @(VKUISetVelocity3D): @"id vx vy vz - Set 3D object velocity from a frame callback.",
            @(VKUIVelocity3D): @"id vx vy vz - Set initial 3D object velocity.",
            @(VKUIMesh3D): @"path x y z scale color - Import a local 3D mesh.",
            @(VKEncode): @"name format - Encode the variable's text. Formats include base64, hex, base58, url, json, and chains such as zstd+base64.",
            @(VKDecode): @"name format - Decode the variable's text from base64, hex, base64+gzip, base64+zstd, and other formats; the result must be UTF-8 text.",
            @(VKCodecList): @"- List every supported encoding and compression format.",
            @(VKAIConfigure): @"backend model - Select the ollama or openai backend and model.",
            @(VKTrain): @"source value - Add text, file, URL, topic, compiled code, or synthetic examples.",
            @(VKAIClear): @"- Clear the current program's AI knowledge.",
            @(VKAIAsk): @"name question - Ask the configured AI and store its answer in name.",
            @(VKUIKeyMove3D): @"id key dx dy dz - Move a named 3D object when a key is pressed.",
            @(VKUIVoxel3D): @"x y z color - Add a unit block at integer coordinates.",
            @(VKUIVoxelControls3D): @"step color - Enable fly controls and mouse block editing.",
            @(VKUIRemove3D): @"id - Remove a named 3D object, including from a 3D frame callback.",
            @(VKUIFollow3D): @"id target speed - Move a named 3D object toward another object each frame.",
            @(VKUIAnimate3D): @"id dx dy dz seconds - Loop a back-and-forth 3D translation animation.",
            @(VKClamp): @"name minimum maximum - Restrict a numeric variable to an inclusive range.",
            @(VKNetPeerCount): @"name - Store the number of accepted or connected peer slots.",
            @(VKTrack): @"name value - Set a named game statistic or tracker.",
            @(VKTrackAdd): @"name amount - Add to a named numeric game statistic, starting at zero.",
            @(VKTrackCount): @"name - Increment a named event counter, starting at zero.",
            @(VKTrackMin): @"name value - Keep the smallest numeric value seen by this tracker.",
            @(VKTrackMax): @"name value - Keep the largest numeric value seen by this tracker.",
            @(VKTrackReset): @"name - Reset a named tracker to zero.",
            @(VKSave): @"path - Save all game variables and trackers as a JSON save file.",
            @(VKLoad): @"path - Replace game variables and trackers with a validated JSON save file.",
            @(VKUIOnClick): @"button_id label - Run the label when the named button is clicked. The callback can read event_button_id, event_button_text, and ui_bind input variables.",
            @(VKList): @"name - Create or replace an empty ordered list.",
            @(VKListAppend): @"list value - Append a value to the end of an existing list.",
            @(VKListGet): @"name list index - Store a copy of the value at a zero-based list index.",
            @(VKListSet): @"list index value - Replace the value at a zero-based list index.",
            @(VKListRemove): @"list index - Remove the value at a zero-based list index.",
            @(VKListSlice): @"name list start count - Store a copy of count items beginning at the zero-based start index.",
            @(VKIsList): @"name - Replace the value with 1 if it is a list, otherwise 0.",
            @(VKIsMap): @"name - Replace the value with 1 if it is a map, otherwise 0.",
            @(VKMap): @"name - Create or replace an empty key-value map.",
            @(VKMapSet): @"map key value - Set a text key to a value in an existing map.",
            @(VKMapGet): @"name map key - Store a copy of the value for an existing text key.",
            @(VKMapRemove): @"map key - Remove an existing text key from a map.",
            @(VKMapHas): @"name map key - Store 1 if the text key exists, otherwise 0.",
            @(VKTry): @"catch_label error_variable - Run a recoverable collection or save/load operation; on failure store its message and jump to the catch label.",
            @(VKEndTry): @"- End the current recoverable error handler."
        };
    });
    return descriptions[command[0]];
}

+ (NSString *)categoryForKeyword:(NSString *)keyword {
    NSArray *command = commandForKeyword(keyword.lowercaseString);
    if (!command) return nil;
    switch ([command[0] unsignedCharValue]) {
        case VKWindow: case VKUILabel: case VKUIButton: case VKUIInput: case VKUIColor:
        case VKUIShortcut: case VKUINote: case VKUIKeynote: case VKUISound: case VKUIKeyboard: case VKUIAutoTurn:
        case VKImport: case VKUIID: case VKUIBind: case VKUIScene3D: case VKUICamera3D:
        case VKUILight3D: case VKUIBox3D: case VKUISphere3D: case VKUICylinder3D:
        case VKUICone3D: case VKUITorus3D: case VKUIPlane3D: case VKUISpin3D:
        case VKUIScene2D: case VKUIRect2D: case VKUICircle2D: case VKUIVelocity2D: case VKUIKeyMove2D:
        case VKUIPhysics2D: case VKUIGravity2D: case VKUIFrame2D: case VKUIEndFrame2D:
        case VKUIMove2D: case VKUIForce2D: case VKUISetVelocity2D:
        case VKUIPhysics3D: case VKUIGravity3D: case VKUIFrame3D: case VKUIEndFrame3D:
        case VKUIMove3D: case VKUIForce3D: case VKUISetVelocity3D: case VKUIVelocity3D: case VKUIMesh3D: case VKUIKeyMove3D:
        case VKUIVoxel3D: case VKUIVoxelControls3D: case VKUIRemove3D: case VKUIFollow3D: case VKUIAnimate3D:
        case VKUIOnClick: return @"UI";
        case VKIf: case VKUnless: case VKJump: case VKLabel: case VKEqual: case VKNotEqual:
        case VKLess: case VKLessEqual: case VKGreater: case VKGreaterEqual: case VKAnd: case VKOr: case VKNot:
            return @"Logic";
        case VKAdd: case VKSubtract: case VKMultiply: case VKDivide: case VKModulo: case VKPower:
        case VKMin: case VKMax: case VKClamp: case VKSin: case VKCos: case VKTan: case VKAsin: case VKAcos:
        case VKAtan: case VKLog: case VKLog10: case VKExp: case VKSign: case VKTruncate:
        case VKAbs: case VKRound: case VKFloor: case VKCeil: case VKSqrt:
            return @"Math";
        case VKConcat: case VKUpper: case VKLower: case VKLength: case VKEmpty: case VKTrim:
        case VKContains: case VKStartsWith: case VKEndsWith: case VKReplace: case VKText: case VKIsText:
        case VKEncode: case VKDecode: case VKCodecList:
            return @"Text";
        default: return @"Code";
    }
}

+ (NSInteger)dimensionForKeyword:(NSString *)keyword {
    NSArray *command = commandForKeyword(keyword.lowercaseString);
    if (!command) return 0;
    VKOpcode opcode = [command[0] unsignedCharValue];
    if (opcodeIs2DGameInstruction(opcode)) return 2;
    if ((opcode >= VKUIScene3D && opcode <= VKUISpin3D) || opcodeIs3DGameInstruction(opcode)) return 3;
    if (opcode == VKImport || opcode == VKWindow || opcode == VKUIID || opcode == VKUIBind || opcode == VKUIOnClick) return -1;
    return 0;
}

+ (NSData *)compile:(NSString *)source error:(NSString **)error {
    NSMutableData *bytecode = [NSMutableData dataWithBytes:"VK01" length:4];
    NSArray *lines = [source componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    NSMutableArray<NSString *> *problems = [NSMutableArray array];
    BOOL importedUI = NO, sawUI = NO, declaredScriptRole = NO, sawInstruction = NO;
    NSUInteger scopeDepth = 0;
    NSMutableArray<NSDictionary *> *tryBlocks = [NSMutableArray array];
    NSMutableDictionary<NSString *, NSNumber *> *functionArities = [NSMutableDictionary dictionary];
    NSMutableArray<NSArray *> *functionCalls = [NSMutableArray array];
    NSString *activeFunction = nil;
    for (NSUInteger index = 0; index < lines.count; index++) {
        NSString *tokenError = nil;
        NSArray *tokens = tokenize(lines[index], &tokenError);
        if (!tokens) { [problems addObject:[NSString stringWithFormat:@"Line %lu: %@", (unsigned long)index + 1, tokenError]]; continue; }
        if (!tokens.count) continue;
        NSArray *command = commandForKeyword([tokens[0] lowercaseString]);
        if (!command || !VKArityMatches(tokens.count - 1, [command[1] integerValue]) ||
            tokens.count - 1 + (command.count == 3 ? 1 : 0) > UINT8_MAX) {
            [problems addObject:[NSString stringWithFormat:@"Line %lu: Unknown command or wrong number of operands: %@", (unsigned long)index + 1, lines[index]]];
            continue;
        }
        VKOpcode currentOpcode = [command[0] unsignedCharValue];
        if (currentOpcode == VKFunction) {
            if (tryBlocks.count) [problems addObject:[NSString stringWithFormat:@"Line %lu: A function cannot begin inside a try block.", (unsigned long)index + 1]];
            NSString *name = tokens[1];
            if (activeFunction) [problems addObject:[NSString stringWithFormat:@"Line %lu: Functions cannot be nested.", (unsigned long)index + 1]];
            if (scopeDepth) [problems addObject:[NSString stringWithFormat:@"Line %lu: A function cannot begin inside a scope.", (unsigned long)index + 1]];
            if (!VKValidStateVariableName(name)) [problems addObject:[NSString stringWithFormat:@"Line %lu: Invalid function name %@.", (unsigned long)index + 1, name]];
            if (functionArities[name]) [problems addObject:[NSString stringWithFormat:@"Line %lu: Function %@ is already defined.", (unsigned long)index + 1, name]];
            NSMutableSet<NSString *> *parameters = [NSMutableSet set];
            for (NSUInteger parameter = 2; parameter < tokens.count; parameter++) {
                NSString *parameterName = tokens[parameter];
                if (!VKValidStateVariableName(parameterName) || [parameters containsObject:parameterName])
                    [problems addObject:[NSString stringWithFormat:@"Line %lu: Invalid or duplicate function parameter %@.", (unsigned long)index + 1, parameterName]];
                [parameters addObject:parameterName];
            }
            functionArities[name] = @(tokens.count - 2);
            activeFunction = name;
        } else if (currentOpcode == VKEndFunction) {
            if (!activeFunction) [problems addObject:[NSString stringWithFormat:@"Line %lu: end_function has no matching function.", (unsigned long)index + 1]];
            if (scopeDepth) [problems addObject:[NSString stringWithFormat:@"Line %lu: Functions must end outside scopes.", (unsigned long)index + 1]];
            if ([tryBlocks.lastObject[@"function"] isEqual:activeFunction])
                [problems addObject:[NSString stringWithFormat:@"Line %lu: A try block must end before its function.", (unsigned long)index + 1]];
            activeFunction = nil;
        } else if (currentOpcode == VKReturn && !activeFunction) {
            [problems addObject:[NSString stringWithFormat:@"Line %lu: return must be inside a function.", (unsigned long)index + 1]];
        } else if (currentOpcode == VKCall) {
            if (!VKValidStateVariableName(tokens[1])) [problems addObject:[NSString stringWithFormat:@"Line %lu: Invalid function result variable %@.", (unsigned long)index + 1, tokens[1]]];
            [functionCalls addObject:@[tokens[2], @(tokens.count - 3), @(index + 1)]];
        }
        if (currentOpcode == VKTry) {
            if (tokens.count != 3 || !VKValidStateVariableName(tokens[1]) || !VKValidStateVariableName(tokens[2]))
                [problems addObject:[NSString stringWithFormat:@"Line %lu: try needs a catch label and valid error variable.", (unsigned long)index + 1]];
            [tryBlocks addObject:@{
                @"function": activeFunction ?: NSNull.null,
                @"scopeDepth": @(scopeDepth)
            }];
        } else if (currentOpcode == VKEndTry) {
            NSDictionary *block = tryBlocks.lastObject;
            id functionOwner = activeFunction ?: NSNull.null;
            if (!block) [problems addObject:[NSString stringWithFormat:@"Line %lu: end_try has no matching try.", (unsigned long)index + 1]];
            else if (![block[@"function"] isEqual:functionOwner] ||
                    [block[@"scopeDepth"] unsignedIntegerValue] != scopeDepth)
                [problems addObject:[NSString stringWithFormat:@"Line %lu: end_try must match its try function and scope.", (unsigned long)index + 1]];
            else [tryBlocks removeLastObject];
        }
        if (currentOpcode == VKEndScope) {
            if (!scopeDepth) [problems addObject:[NSString stringWithFormat:@"Line %lu: end_scope has no matching scope.", (unsigned long)index + 1]];
            else scopeDepth--;
        }
        if (currentOpcode == VKServerScript || currentOpcode == VKLocalScript) {
            if (declaredScriptRole || sawInstruction) [problems addObject:[NSString stringWithFormat:@"Line %lu: Declare one script role as the first instruction.", (unsigned long)index + 1]];
            declaredScriptRole = YES;
        } else sawInstruction = YES;
        if (currentOpcode == VKImport) {
            if (tokens.count == 4 && [tokens[1] isEqualToString:@"native"]) {
                NSString *path = tokens[3];
                if (!VKValidStateVariableName(tokens[2]) || path.length < 2 ||
                        ![path hasPrefix:@"\""] || ![path hasSuffix:@"\""])
                    [problems addObject:[NSString stringWithFormat:@"Line %lu: expected import native alias \"library-path\".", (unsigned long)index + 1]];
                else currentOpcode = VKNativeImport;
            } else if (tokens.count != 2 || ![tokens[1] isEqualToString:@"ui"])
                [problems addObject:[NSString stringWithFormat:@"Line %lu: expected import ui or import native alias \"library-path\".", (unsigned long)index + 1]];
            else if (importedUI) [problems addObject:[NSString stringWithFormat:@"Line %lu: UI is already imported.", (unsigned long)index + 1]];
            else if (sawUI) [problems addObject:[NSString stringWithFormat:@"Line %lu: import ui must come before UI instructions.", (unsigned long)index + 1]];
            else importedUI = YES;
        } else if (opcodeIsUIInstruction(currentOpcode)) {
            sawUI = YES;
            if (!importedUI) [problems addObject:[NSString stringWithFormat:@"Line %lu: Add import ui before using UI instructions.", (unsigned long)index + 1]];
        }
        if (currentOpcode == VKNativeCall &&
                (!VKValidStateVariableName(tokens[1]) || !VKValidStateVariableName(tokens[2]) ||
                 !VKValidStateVariableName(tokens[3])))
            [problems addObject:[NSString stringWithFormat:@"Line %lu: native_call needs a result variable, import alias, and function name.", (unsigned long)index + 1]];
        NSUInteger operandStart = currentOpcode == VKNativeImport ? 2 : 1;
        uint8_t opcode = currentOpcode, count = (uint8_t)(tokens.count - operandStart + (command.count == 3 ? 1 : 0));
        [bytecode appendBytes:&opcode length:1];
        [bytecode appendBytes:&count length:1];
        for (NSUInteger operand = operandStart; operand < tokens.count; operand++) appendString(bytecode, tokens[operand]);
        if (command.count == 3) appendString(bytecode, command[2]);
        if (currentOpcode == VKScope) {
            if (tryBlocks.count) [problems addObject:[NSString stringWithFormat:@"Line %lu: A try block cannot open a nested scope.", (unsigned long)index + 1]];
            scopeDepth++;
        }
    }
    if (scopeDepth) [problems addObject:@"scope is missing end_scope."];
    if (tryBlocks.count) [problems addObject:@"try is missing end_try."];
    if (activeFunction) [problems addObject:[NSString stringWithFormat:@"Function %@ is missing end_function.", activeFunction]];
    for (NSArray *call in functionCalls) {
        NSNumber *arity = functionArities[call[0]];
        if (!arity) [problems addObject:[NSString stringWithFormat:@"Line %@: Unknown function %@.", call[2], call[0]]];
        else if (arity.unsignedIntegerValue != [call[1] unsignedIntegerValue])
            [problems addObject:[NSString stringWithFormat:@"Line %@: Function %@ expects %@ argument(s), got %@.", call[2], call[0], arity, call[1]]];
    }
    if (problems.count) { if (error) *error = [problems componentsJoinedByString:@"\n"]; return nil; }
    return bytecode;
}

+ (NSData *)compile:(NSString *)source sourcePath:(NSString *)sourcePath error:(NSString **)error {
    if (!sourcePath.length) return [self compile:source error:error];
    NSData *encoded = [source dataUsingEncoding:NSUTF8StringEncoding];
    VkModuleSource expanded = {0};
    char message[1024] = {0};
    if (!encoded || !vk_modules_expand(sourcePath.fileSystemRepresentation, encoded.bytes, encoded.length,
            &expanded, message, sizeof(message))) {
        if (error) *error = [NSString stringWithUTF8String:message] ?: @"Could not expand source imports.";
        return nil;
    }
    NSString *expandedSource = [[NSString alloc] initWithBytes:expanded.source length:expanded.length encoding:NSUTF8StringEncoding];
    NSString *compileError = nil;
    NSData *bytecode = expandedSource ? [self compile:expandedSource error:&compileError] : nil;
    if (!bytecode && error) {
        char *mapped = vk_modules_map_error(&expanded, compileError.UTF8String);
        *error = mapped ? [NSString stringWithUTF8String:mapped] : compileError;
        free(mapped);
    }
    vk_modules_free(&expanded);
    if (!expandedSource && error) *error = @"Expanded source is not valid UTF-8.";
    return bytecode;
}

+ (NSArray<NSString *> *)diagnose:(NSString *)source sourcePath:(NSString *)sourcePath {
    if (!sourcePath.length) return [self diagnose:source];
    NSData *encoded = [source dataUsingEncoding:NSUTF8StringEncoding];
    VkModuleSource expanded = {0};
    char message[1024] = {0};
    if (!encoded || !vk_modules_expand(sourcePath.fileSystemRepresentation, encoded.bytes, encoded.length,
            &expanded, message, sizeof(message))) {
        return @[[NSString stringWithFormat:@"Error: %s", message[0] ? message : "Could not expand source imports."]];
    }
    NSString *expandedSource = [[NSString alloc] initWithBytes:expanded.source length:expanded.length encoding:NSUTF8StringEncoding];
    NSMutableArray<NSString *> *diagnostics = expandedSource ? [[self diagnose:expandedSource] mutableCopy] : [NSMutableArray array];
    for (NSUInteger index = 0; index < diagnostics.count; index++) {
        char *mapped = vk_modules_map_error(&expanded, diagnostics[index].UTF8String);
        if (mapped) {
            diagnostics[index] = [NSString stringWithUTF8String:mapped] ?: diagnostics[index];
            free(mapped);
        }
    }
    vk_modules_free(&expanded);
    return diagnostics;
}

static BOOL opcodeIs3DPrimitive(VKOpcode opcode) {
    return (opcode >= VKUIBox3D && opcode <= VKUIPlane3D) || opcode == VKUIMesh3D;
}

static BOOL opcodeHasNoName(VKOpcode opcode) {
    return opcode == VKOut || opcode == VKHalt || opcode == VKLabel || opcode == VKJump || opcode == VKIf || opcode == VKUnless ||
        (opcode >= VKWindow && opcode <= VKUIInput) || (opcode >= VKUIColor && opcode <= VKUIAutoTurn) ||
        opcode == VKImport || opcode == VKUIID || opcode == VKUIBind || opcode == VKUIOnClick || (opcode >= VKUIScene3D && opcode <= VKUISpin3D) || opcodeIs2DGameInstruction(opcode) ||
        opcode == VKTerminalRun || opcode == VKTerminalEcho || opcode == VKTerminalKeywords || opcode == VKCite || opcode == VKCodecList ||
        opcode == VKScope || opcode == VKEndScope || opcode == VKFunction || opcode == VKEndFunction || opcode == VKReturn ||
        opcode == VKTry || opcode == VKEndTry ||
        opcode == VKAIConfigure || opcode == VKTrain || opcode == VKAIClear ||
        opcode == VKServerScript || opcode == VKLocalScript || (opcode >= VKNetListen && opcode <= VKNetBroadcast) ||
        opcode == VKUIGravity2D || opcode == VKUIFrame2D || opcode == VKUIEndFrame2D ||
        opcode == VKUIPhysics2D || opcode == VKUIMove2D || opcode == VKUIForce2D || opcode == VKUISetVelocity2D ||
        opcode == VKUIGravity3D || opcode == VKUIFrame3D || opcode == VKUIEndFrame3D || opcodeIs3DGameInstruction(opcode) ||
        (opcode >= VKTrack && opcode <= VKTrackReset) || opcode == VKSave || opcode == VKLoad;
}

+ (NSArray<NSString *> *)diagnose:(NSString *)source {
    NSArray *lines = [source componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    NSMutableArray<NSString *> *result = [NSMutableArray array];
    NSMutableDictionary<NSString *, NSNumber *> *labels = [NSMutableDictionary dictionary], *definitions = [NSMutableDictionary dictionary];
    NSMutableSet<NSString *> *reads = [NSMutableSet set], *usedLabels = [NSMutableSet set];
    definitions[@"event_button_id"] = @0;
    definitions[@"event_button_text"] = @0;
    [reads addObjectsFromArray:@[@"event_button_id", @"event_button_text"]];
    NSMutableDictionary<NSString *, NSNumber *> *uiIDTypes = [NSMutableDictionary dictionary];
    NSMutableArray *parsed = [NSMutableArray array];
    for (NSUInteger index = 0; index < lines.count; index++) {
        NSString *tokenError = nil;
        NSArray *tokens = tokenize(lines[index], &tokenError);
        NSString *position = [NSString stringWithFormat:@"line %lu", (unsigned long)index + 1];
        if (!tokens) { [result addObject:[NSString stringWithFormat:@"Error %@: %@", position, tokenError]]; continue; }
        if (!tokens.count) continue;
        NSArray *command = commandForKeyword([tokens[0] lowercaseString]);
        if (!command) { [result addObject:[NSString stringWithFormat:@"Error %@: Unknown command: %@", position, tokens[0]]]; continue; }
        NSInteger expected = [command[1] integerValue];
        if (!VKArityMatches(tokens.count - 1, expected)) {
            if (expected < 0)
                [result addObject:[NSString stringWithFormat:@"Error %@: %@ needs at least %ld operands but has %lu.", position, tokens[0], (long)-expected, (unsigned long)tokens.count - 1]];
            else
                [result addObject:[NSString stringWithFormat:@"Error %@: %@ needs %ld operand%@ but has %lu.", position, tokens[0], (long)expected, expected == 1 ? @"" : @"s", (unsigned long)tokens.count - 1]];
            continue;
        }
        [parsed addObject:@[@(index + 1), command[0], tokens]];
    }
    BOOL sawWindow = NO, importedUI = NO, sawUI = NO, sawScene3D = NO, sawScene2D = NO, afterEnd = NO, reportedDead = NO;
    BOOL declaredScriptRole = NO, sawInstruction = NO;
    VKOpcode scriptRole = 0;
    NSMutableSet<NSString *> *uiIDs = [NSMutableSet set];
    NSMutableSet<NSString *> *callbackIDs = [NSMutableSet set];
    VKOpcode previousUI = 0;
    for (NSArray *entry in parsed) {
        NSUInteger number = [entry[0] unsignedIntegerValue];
        VKOpcode opcode = [entry[1] unsignedCharValue];
        NSArray *tokens = entry[2];
        NSString *position = [NSString stringWithFormat:@"line %lu", (unsigned long)number];
        if (opcode == VKServerScript || opcode == VKLocalScript) {
            if (declaredScriptRole || sawInstruction) [result addObject:[NSString stringWithFormat:@"Error %@: Declare one script role as the first instruction.", position]];
            else scriptRole = opcode;
            declaredScriptRole = YES;
            continue;
        }
        sawInstruction = YES;
        if (scriptRole == VKServerScript && opcodeIsUIInstruction(opcode)) [result addObject:[NSString stringWithFormat:@"Error %@: Server scripts cannot create UI.", position]];
        if ((opcode >= VKNetListen && opcode <= VKNetBroadcast) || opcode == VKNetPeerCount) {
            if (!scriptRole) [result addObject:[NSString stringWithFormat:@"Error %@: Declare server_script or local_script before networking.", position]];
            if (opcode == VKNetListen && scriptRole != VKServerScript) [result addObject:[NSString stringWithFormat:@"Error %@: net_listen requires server_script.", position]];
            if (opcode == VKNetConnect && scriptRole != VKLocalScript) [result addObject:[NSString stringWithFormat:@"Error %@: net_connect requires local_script.", position]];
            if (opcode == VKNetListenMulti && scriptRole != VKServerScript) [result addObject:[NSString stringWithFormat:@"Error %@: net_listen_multi requires server_script.", position]];
            if ((opcode == VKNetSendTo || opcode == VKNetReceiveFrom || opcode == VKNetBroadcast) && scriptRole != VKServerScript) [result addObject:[NSString stringWithFormat:@"Error %@: Multi-client networking requires server_script.", position]];
        }
        if (opcode == VKImport) {
            if (tokens.count == 4 && [tokens[1] isEqualToString:@"native"]) {
                NSString *path = tokens[3];
                if (!VKValidStateVariableName(tokens[2]) || path.length < 2 ||
                        ![path hasPrefix:@"\""] || ![path hasSuffix:@"\""])
                    [result addObject:[NSString stringWithFormat:@"Error %@: expected import native alias \"library-path\".", position]];
            } else if (tokens.count != 2 || ![tokens[1] isEqualToString:@"ui"])
                [result addObject:[NSString stringWithFormat:@"Error %@: expected import ui or import native alias \"library-path\".", position]];
            else if (importedUI) [result addObject:[NSString stringWithFormat:@"Error %@: UI is already imported.", position]];
            else if (sawUI) [result addObject:[NSString stringWithFormat:@"Error %@: import ui must come before UI instructions.", position]];
            else importedUI = YES;
            continue;
        }
        BOOL uiInstruction = opcodeIsUIInstruction(opcode);
        if (uiInstruction) {
            sawUI = YES;
            if (!importedUI) [result addObject:[NSString stringWithFormat:@"Error %@: Add import ui before using UI instructions.", position]];
        }
        if (opcode == VKUIScene3D) {
            if (sawScene3D) [result addObject:[NSString stringWithFormat:@"Error %@: A window can only have one 3D viewport.", position]];
            sawScene3D = YES;
        } else if (((opcode >= VKUICamera3D && opcode <= VKUISpin3D) || opcodeIs3DGameInstruction(opcode)) && !sawScene3D) {
            [result addObject:[NSString stringWithFormat:@"Error %@: Add ui_scene3d before 3D scene instructions.", position]];
        }
        if (opcode == VKUIScene2D) {
            if (sawScene2D) [result addObject:[NSString stringWithFormat:@"Error %@: A window can only have one 2D game scene.", position]];
            sawScene2D = YES;
        } else if (opcodeIs2DGameInstruction(opcode) && !sawScene2D) {
            [result addObject:[NSString stringWithFormat:@"Error %@: Add ui_scene2d before 2D game instructions.", position]];
        }
        if (opcode == VKUIID) {
            NSString *identifier = tokens[1];
            if (!(previousUI == VKUILabel || previousUI == VKUIButton || previousUI == VKUIInput || opcodeIs3DPrimitive(previousUI)))
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_id must follow a control or 3D object.", position]];
            if ([uiIDs containsObject:identifier]) [result addObject:[NSString stringWithFormat:@"Error %@: UI id %@ is already defined.", position, identifier]];
            else { [uiIDs addObject:identifier]; uiIDTypes[identifier] = @(previousUI); }
            previousUI = opcode;
            continue;
        }
        if (opcode == VKUIBind) {
            [reads addObject:tokens[2]];
            if (![uiIDs containsObject:tokens[1]])
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_bind refers to unknown UI id %@.", position, tokens[1]]];
            else {
                VKOpcode target = [uiIDTypes[tokens[1]] unsignedCharValue];
                if (target != VKUILabel && target != VKUIInput)
                    [result addObject:[NSString stringWithFormat:@"Error %@: ui_bind requires a label or input id.", position]];
            }
            previousUI = opcode;
        }
        if (opcode == VKUIOnClick) {
            [usedLabels addObject:tokens[2]];
            if (![uiIDs containsObject:tokens[1]])
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_onclick refers to unknown UI id %@.", position, tokens[1]]];
            else if ([uiIDTypes[tokens[1]] unsignedCharValue] != VKUIButton)
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_onclick requires a button id.", position]];
            else if ([callbackIDs containsObject:tokens[1]])
                [result addObject:[NSString stringWithFormat:@"Error %@: Button %@ already has a callback.", position, tokens[1]]];
            else
                [callbackIDs addObject:tokens[1]];
        }
        if (opcode == VKLabel) {
            NSString *name = tokens[1];
            if (labels[name]) [result addObject:[NSString stringWithFormat:@"Error %@: Label %@ is already defined on line %@.", position, name, labels[name]]];
            else labels[name] = @(number);
            afterEnd = NO; reportedDead = NO;
            continue;
        }
        if (opcode == VKTry) {
            [usedLabels addObject:tokens[1]];
            definitions[tokens[2]] = @(number);
        }
        if (afterEnd && !reportedDead) { [result addObject:[NSString stringWithFormat:@"Warning %@: Unreachable code after halt or jump.", position]]; reportedDead = YES; }
        BOOL noName = opcodeHasNoName(opcode);
        if (opcode >= VKTrack && opcode <= VKTrackReset) {
            definitions[tokens[1]] = @(number);
        }
        if (!noName) {
            NSString *name = tokens[1];
            BOOL declaresName = opcode == VKText || opcode == VKSet || opcode == VKFormat || opcode == VKAIAsk || opcode == VKNetPeerCount || opcode == VKCall ||
                opcode == VKList || opcode == VKMap || opcode == VKListGet || opcode == VKListSlice || opcode == VKMapGet || opcode == VKMapHas;
            if (declaresName && !definitions[name]) definitions[name] = @(number);
            if (!declaresName) [reads addObject:name];
        }
        for (NSUInteger operand = noName ? 1 : 2; operand < tokens.count; operand++) {
            if ([tokens[operand] hasPrefix:@"$"]) [reads addObject:[tokens[operand] substringFromIndex:1]];
        }
        if (opcode == VKJump) [usedLabels addObject:tokens[1]];
        if (opcode == VKIf || opcode == VKUnless) [usedLabels addObject:tokens[2]];
        if (opcode == VKHalt || opcode == VKJump) afterEnd = YES;
        if (opcode == VKWindow) {
            if (sawWindow) [result addObject:[NSString stringWithFormat:@"Error %@: A program can only have one window.", position]];
            sawWindow = YES;
        } else if (opcodeIsUIInstruction(opcode) && !sawWindow) {
            [result addObject:[NSString stringWithFormat:@"Error %@: Create a window before this UI command.", position]];
        }
        if (opcode == VKUIAutoTurn && !(previousUI == VKUILabel || previousUI == VKUIButton || previousUI == VKUIInput))
            [result addObject:[NSString stringWithFormat:@"Error %@: auto_turn must follow a label, button, or input.", position]];
        if ((opcode >= VKUILabel && opcode <= VKUIInput) || (opcode >= VKUIShortcut && opcode <= VKUIKeyboard) ||
            (opcode >= VKUIScene3D && opcode <= VKUISpin3D) || opcode == VKUIMesh3D || opcode == VKUIScene2D || opcode == VKUIRect2D || opcode == VKUICircle2D) previousUI = opcode;
        NSString *firstToken = tokens.count > 1 ? tokens[1] : @"";
        if (opcode == VKUIColor && [firstToken hasPrefix:@"\""] && firstToken.length >= 2) {
            NSString *color = [firstToken substringWithRange:NSMakeRange(1, firstToken.length - 2)];
            NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
            if ([hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] != 1)
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_color expects a #RRGGBB color.", position]];
        }
    }
    BOOL insideFrameCallback = NO;
    NSSet<NSString *> *frameVariables = [NSSet setWithArray:@[@"delta_time", @"collision", @"collision_count", @"collision_a", @"collision_b", @"collision_entered", @"collision_exited"]];
    for (NSArray *entry in parsed) {
        VKOpcode opcode = [entry[1] unsignedCharValue];
        NSArray *tokens = entry[2];
        NSString *position = [NSString stringWithFormat:@"line %@", entry[0]];
        if (opcode == VKUIFrame2D || opcode == VKUIFrame3D) insideFrameCallback = YES;
        else if (opcode == VKUIEndFrame2D || opcode == VKUIEndFrame3D) insideFrameCallback = NO;
        if (opcode == VKJump || opcode == VKIf || opcode == VKUnless || opcode == VKUIOnClick || opcode == VKTry) {
            NSString *target = tokens[opcode == VKJump || opcode == VKTry ? 1 : 2];
            if (!labels[target]) [result addObject:[NSString stringWithFormat:@"Error %@: Unknown label %@.", position, target]];
        }
        if (opcode == VKUISpin3D) {
            NSString *identifier = tokens[1];
            if (![uiIDs containsObject:identifier] || !opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]))
                [result addObject:[NSString stringWithFormat:@"Error %@: ui_spin3d needs an ID assigned to a 3D object.", position]];
        }
        BOOL noName = opcodeHasNoName(opcode);
        if (opcode == VKUIBind && !definitions[tokens[2]])
            [result addObject:[NSString stringWithFormat:@"Error %@: Variable $%@ is used but never defined with text or set.", position, tokens[2]]];
        if (!noName && opcode != VKText && opcode != VKSet && opcode != VKAIAsk && opcode != VKNetPeerCount && !definitions[tokens[1]])
            [result addObject:[NSString stringWithFormat:@"Error %@: Variable $%@ is used but never defined with text or set.", position, tokens[1]]];
        for (NSUInteger operand = noName ? 1 : 2; operand < tokens.count; operand++) {
            NSString *variable = [tokens[operand] hasPrefix:@"$"] ? [tokens[operand] substringFromIndex:1] : nil;
            if (variable && !definitions[variable] && !(insideFrameCallback && [frameVariables containsObject:variable]))
                [result addObject:[NSString stringWithFormat:@"Error %@: Variable %@ is never defined.", position, tokens[operand]]];
        }
        if (opcode == VKFormat && [tokens[2] hasPrefix:@"\""]) {
            NSString *formatError = nil;
            NSString *format = valueOf(tokens[2], @{}, &formatError);
            if (!formatError && [format isKindOfClass:NSString.class]) {
                NSRegularExpression *placeholderPattern = [NSRegularExpression regularExpressionWithPattern:@"(?<!\\{)\\{([A-Za-z_][A-Za-z0-9_]*)\\}(?!\\})" options:0 error:nil];
                for (NSTextCheckingResult *match in [placeholderPattern matchesInString:format options:0 range:NSMakeRange(0, format.length)]) {
                    NSString *variable = [format substringWithRange:[match rangeAtIndex:1]];
                    [reads addObject:variable];
                    if (!definitions[variable])
                        [result addObject:[NSString stringWithFormat:@"Error %@: Variable $%@ is used but never defined.", position, variable]];
                }
            }
        }
    }
    for (NSString *name in labels) if (![usedLabels containsObject:name]) [result addObject:[NSString stringWithFormat:@"Warning line %@: Label %@ is never used.", labels[name], name]];
    for (NSString *name in definitions) if (![reads containsObject:name]) [result addObject:[NSString stringWithFormat:@"Warning line %@: Variable $%@ is set but never used.", definitions[name], name]];
    return [result sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
        NSInteger first = [[a componentsSeparatedByString:@"line "].lastObject integerValue], second = [[b componentsSeparatedByString:@"line "].lastObject integerValue];
        return first < second ? NSOrderedAscending : first > second ? NSOrderedDescending : [a compare:b];
    }];
}

+ (NSString *)run:(NSData *)bytecode error:(NSString **)error {
    return [self run:bytecode ui:[NSMutableArray array] error:error];
}

+ (NSString *)run:(NSData *)bytecode ui:(NSMutableArray *)ui error:(NSString **)error {
    return [self run:bytecode ui:ui variables:[NSMutableDictionary dictionary] error:error];
}

+ (NSString *)run:(NSData *)bytecode ui:(NSMutableArray *)ui variables:(NSMutableDictionary *)variables error:(NSString **)error {
    return [self run:bytecode ui:ui variables:variables startLabel:nil error:error];
}

+ (NSString *)runCallback:(NSData *)bytecode label:(NSString *)label variables:(NSMutableDictionary *)variables error:(NSString **)error {
    if (!label.length || !variables) { if (error) *error = @"A callback needs a label and program variables."; return nil; }
    NSMutableDictionary *workingVariables = [variables mutableCopy];
    NSString *output = [self run:bytecode ui:[NSMutableArray array] variables:workingVariables startLabel:label error:error];
    if (output) [variables setDictionary:workingVariables];
    return output;
}

+ (NSString *)run:(NSData *)bytecode ui:(NSMutableArray *)ui variables:(NSMutableDictionary *)variables startLabel:(NSString *)startLabel error:(NSString **)error {
    const uint8_t *bytes = bytecode.bytes;
    if (bytecode.length < 4 || memcmp(bytes, "VK01", 4)) { if (error) *error = @"Invalid Vektkove bytecode."; return nil; }
    NSUInteger position = 4;
    NSMutableArray *instructions = [NSMutableArray array];
    NSMutableDictionary *labels = [NSMutableDictionary dictionary];
    NSMutableDictionary *arity = [NSMutableDictionary dictionary];
    for (NSArray *command in commandTable().allValues) arity[command[0]] = command[1];
    arity[@(VKNativeImport)] = @2;
    while (position < bytecode.length) {
        if (position + 2 > bytecode.length) { if (error) *error = @"Truncated instruction."; return nil; }
        uint8_t opcode = bytes[position++], count = bytes[position++];
        NSMutableArray *operands = [NSMutableArray array];
        for (NSUInteger index = 0; index < count; index++) {
            if (position + 4 > bytecode.length) { if (error) *error = @"Truncated operand."; return nil; }
            uint32_t length; memcpy(&length, bytes + position, 4); position += 4; length = CFSwapInt32BigToHost(length);
            if (length > bytecode.length - position) { if (error) *error = @"Truncated operand."; return nil; }
            NSString *operand = [[NSString alloc] initWithBytes:bytes + position length:length encoding:NSUTF8StringEncoding];
            if (!operand) { if (error) *error = @"Invalid operand encoding."; return nil; }
            [operands addObject:operand]; position += length;
        }
        NSNumber *expected = arity[@(opcode)];
        if (!expected || !VKArityMatches(count, expected.integerValue)) { if (error) *error = @"Invalid instruction."; return nil; }
        if (opcode == VKLabel) {
            if (labels[operands[0]]) { if (error) *error = @"Duplicate label."; return nil; }
            labels[operands[0]] = @(instructions.count);
        }
        [instructions addObject:@[@(opcode), operands]];
    }
    NSMutableDictionary<NSString *, NSMutableDictionary *> *functions = [NSMutableDictionary dictionary];
    NSString *activeFunction = nil;
    for (NSUInteger index = 0; index < instructions.count; index++) {
        VKOpcode opcode = [instructions[index][0] unsignedCharValue];
        NSArray *operands = instructions[index][1];
        if (opcode == VKFunction) {
            NSString *name = operands[0];
            if (activeFunction || !VKValidStateVariableName(name) || functions[name]) {
                if (error) *error = @"Invalid, nested, or duplicate function definition.";
                return nil;
            }
            NSMutableSet<NSString *> *parameters = [NSMutableSet set];
            for (NSUInteger parameter = 1; parameter < operands.count; parameter++) {
                NSString *parameterName = operands[parameter];
                if (!VKValidStateVariableName(parameterName) || [parameters containsObject:parameterName]) {
                    if (error) *error = [NSString stringWithFormat:@"Invalid or duplicate function parameter %@.", parameterName];
                    return nil;
                }
                [parameters addObject:parameterName];
            }
            functions[name] = [@{@"start": @(index), @"end": @(NSNotFound), @"arity": @(operands.count - 1)} mutableCopy];
            activeFunction = name;
        } else if (opcode == VKEndFunction) {
            if (!activeFunction) { if (error) *error = @"end_function has no matching function."; return nil; }
            functions[activeFunction][@"end"] = @(index);
            activeFunction = nil;
        } else if (opcode == VKReturn && !activeFunction) {
            if (error) *error = @"return must be inside a function.";
            return nil;
        }
    }
    if (activeFunction) {
        if (error) *error = [NSString stringWithFormat:@"Function %@ is missing end_function.", activeFunction];
        return nil;
    }
    for (NSArray *instruction in instructions) {
        if ([instruction[0] unsignedCharValue] != VKCall) continue;
        NSArray *operands = instruction[1];
        NSDictionary *function = functions[operands[1]];
        if (!function) {
            if (error) *error = [NSString stringWithFormat:@"Unknown function %@.", operands[1]];
            return nil;
        }
        NSUInteger actual = operands.count - 2;
        NSUInteger expected = [function[@"arity"] unsignedIntegerValue];
        if (actual != expected) {
            if (error) *error = [NSString stringWithFormat:@"Function %@ expects %lu argument(s), got %lu.",
                                 operands[1], (unsigned long)expected, (unsigned long)actual];
            return nil;
        }
    }
    NSMutableSet<NSString *> *nativeAliases = [NSMutableSet set];
    NSMutableDictionary<NSString *, NSString *> *nativePaths = [NSMutableDictionary dictionary];
    for (NSArray *instruction in instructions) {
        if ([instruction[0] unsignedCharValue] != VKNativeImport) continue;
        NSArray *operands = instruction[1];
        NSString *alias = operands[0];
        NSString *pathError = nil;
        id path = valueOf(operands[1], @{}, &pathError);
        if (!VKValidStateVariableName(alias) || ![path isKindOfClass:NSString.class] ||
                VKStringContainsNUL(path) || pathError) {
            if (error) *error = pathError ?: @"Invalid native import declaration.";
            return nil;
        }
        if ([nativeAliases containsObject:alias]) {
            if (error) *error = [NSString stringWithFormat:@"Duplicate native library alias %@.", alias];
            return nil;
        }
        [nativeAliases addObject:alias];
        nativePaths[alias] = path;
    }
    for (NSArray *instruction in instructions) {
        if ([instruction[0] unsignedCharValue] != VKNativeCall) continue;
        NSArray *operands = instruction[1];
        if (operands.count < 3 || !VKValidStateVariableName(operands[0]) ||
                !VKValidStateVariableName(operands[1]) || !VKValidStateVariableName(operands[2])) {
            if (error) *error = @"Invalid native_call instruction.";
            return nil;
        }
        if (![nativeAliases containsObject:operands[1]]) {
            if (error) *error = [NSString stringWithFormat:@"Unknown native library alias %@.", operands[1]];
            return nil;
        }
    }
    NSMutableArray<NSNumber *> *scopeDepths = [NSMutableArray arrayWithCapacity:instructions.count];
    NSUInteger lexicalScopeDepth = 0;
    NSMutableArray<NSNumber *> *tryDepths = [NSMutableArray arrayWithCapacity:instructions.count];
    NSUInteger lexicalTryDepth = 0;
    for (NSArray *instruction in instructions) {
        VKOpcode opcode = [instruction[0] unsignedCharValue];
        [scopeDepths addObject:@(lexicalScopeDepth)];
        [tryDepths addObject:@(lexicalTryDepth)];
        if (opcode == VKEndTry && !lexicalTryDepth) {
            if (error) *error = @"end_try has no matching try.";
            return nil;
        }
        if (opcode == VKScope) lexicalScopeDepth++;
        if (opcode == VKEndScope) {
            if (!lexicalScopeDepth) { if (error) *error = @"end_scope has no matching scope."; return nil; }
            lexicalScopeDepth--;
        }
        if (opcode == VKTry) lexicalTryDepth++;
        if (opcode == VKEndTry) lexicalTryDepth--;
    }
    if (lexicalScopeDepth) { if (error) *error = @"scope is missing end_scope."; return nil; }
    if (lexicalTryDepth) { if (error) *error = @"try is missing end_try."; return nil; }
    for (NSDictionary *function in functions.allValues) {
        NSUInteger start = [function[@"start"] unsignedIntegerValue];
        NSUInteger end = [function[@"end"] unsignedIntegerValue];
        if ([scopeDepths[start] unsignedIntegerValue] || [scopeDepths[end] unsignedIntegerValue]) {
            if (error) *error = @"Functions must begin and end outside scopes.";
            return nil;
        }
    }
    for (NSUInteger instructionIndex = 0; instructionIndex < instructions.count; instructionIndex++) {
        VKOpcode opcode = [instructions[instructionIndex][0] unsignedCharValue];
        if (opcode != VKJump && opcode != VKIf && opcode != VKUnless &&
            opcode != VKUIOnClick && opcode != VKTry) continue;
        NSArray *operands = instructions[instructionIndex][1];
        NSString *target = operands[opcode == VKJump || opcode == VKTry ? 0 : 1];
        NSNumber *destination = labels[target];
        if (!destination && opcode == VKTry) {
            if (error) *error = [NSString stringWithFormat:@"Unknown try catch label %@.", target];
            return nil;
        }
        if (destination) {
            NSUInteger targetDepth = [scopeDepths[destination.unsignedIntegerValue] unsignedIntegerValue];
            NSUInteger sourceDepth = [scopeDepths[instructionIndex] unsignedIntegerValue];
            NSUInteger targetTryDepth = [tryDepths[destination.unsignedIntegerValue] unsignedIntegerValue];
            NSUInteger sourceTryDepth = [tryDepths[instructionIndex] unsignedIntegerValue];
            NSNumber *sourceFunction = VKFunctionOwnerAtIndex(functions, instructionIndex);
            NSNumber *targetFunction = VKFunctionOwnerAtIndex(functions, destination.unsignedIntegerValue);
            if ((opcode == VKUIOnClick && targetDepth != 0) ||
                    (opcode != VKUIOnClick && targetDepth != sourceDepth) ||
                    targetTryDepth != sourceTryDepth ||
                    !((!sourceFunction && !targetFunction) || [sourceFunction isEqual:targetFunction])) {
                if (error) *error = @"Control-flow target crosses a scope boundary or try block.";
                return nil;
            }
        }
    }
    if (!variables) variables = [NSMutableDictionary dictionary];
    if (!variables[@"event_button_id"]) variables[@"event_button_id"] = @"";
    if (!variables[@"event_button_text"]) variables[@"event_button_text"] = @"";
    VKAIState *aiState = [[VKAIState alloc] init];
    NSMutableSet<NSString *> *uiIDs = [NSMutableSet set];
    NSMutableSet<NSString *> *callbackIDs = [NSMutableSet set];
    NSMutableDictionary<NSString *, NSNumber *> *uiIDTypes = [NSMutableDictionary dictionary];
    NSMutableString *output = [NSMutableString string];
    NSString *uiColor = @"#DCE7F5";
    BOOL importedUI = NO;
    VKOpcode previousUI = 0;
    VKOpcode scriptRole = 0;
    VKTCPChannel *networkChannel = nil;
    NSMutableArray<VKTCPChannel *> *networkClients = [NSMutableArray array];
    BOOL sawScene3D = NO, sawCamera3D = NO, sawScene2D = NO, sawFrame2D = NO, sawGravity2D = NO, sawFrame3D = NO, sawGravity3D = NO;
    NSMutableSet<NSString *> *scene2DIDs = [NSMutableSet set];
    NSMutableDictionary *programVariables = variables;
    NSUInteger startIndex = 0;
    BOOL callbackMode = startLabel != nil;
    if (startLabel) {
        NSNumber *destination = labels[startLabel];
        if (!destination) { if (error) *error = [NSString stringWithFormat:@"Unknown callback label %@.", startLabel]; return nil; }
        startIndex = destination.unsignedIntegerValue;
        if ([scopeDepths[startIndex] unsignedIntegerValue] != 0) { if (error) *error = @"Callback label cannot begin inside a scope."; return nil; }
        if (VKFunctionOwnerAtIndex(functions, startIndex)) { if (error) *error = @"Callback label cannot begin inside a function."; return nil; }
    }
    NSMutableArray<NSDictionary *> *scopeStack = [NSMutableArray array];
    NSMutableArray<NSDictionary *> *callStack = [NSMutableArray array];
    NSMutableArray<NSDictionary *> *tryHandlers = [NSMutableArray array];
#define VK_HANDLE_COLLECTION_FAILURE() { \
    NSString *failureMessage = error ? *error : nil; \
    if (VKRecoverTryError(tryHandlers, callStack.count, scopeStack.count, &variables, labels, &index, failureMessage, error)) continue; \
    return nil; \
}
    for (NSUInteger index = startIndex; index < instructions.count; index++) {
        VKOpcode opcode = [instructions[index][0] unsignedCharValue];
        NSArray *operands = instructions[index][1];
        if (opcode == VKFunction) {
            NSDictionary *function = functions[operands[0]];
            if (!function) { if (error) *error = @"Invalid function definition."; return nil; }
            index = [function[@"end"] unsignedIntegerValue];
            continue;
        }
        if (opcode == VKCall) {
            if (callStack.count >= 1024) { if (error) *error = @"Maximum function call depth exceeded."; return nil; }
            if (!VKValidStateVariableName(operands[0])) { if (error) *error = @"Invalid function result variable."; return nil; }
            NSDictionary *function = functions[operands[1]];
            if (!function) { if (error) *error = [NSString stringWithFormat:@"Unknown function %@.", operands[1]]; return nil; }
            NSMutableArray *arguments = [NSMutableArray arrayWithCapacity:operands.count - 2];
            for (NSUInteger argument = 2; argument < operands.count; argument++) {
                NSString *runtimeError = nil;
                id value = valueOf(operands[argument], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [arguments addObject:value];
            }
            NSUInteger start = [function[@"start"] unsignedIntegerValue];
            NSArray *parameters = instructions[start][1];
            [callStack addObject:@{
                @"returnIndex": @(index),
                @"resultName": operands[0],
                @"variables": variables,
                @"scopeStack": scopeStack
            }];
            variables = [NSMutableDictionary dictionary];
            scopeStack = [NSMutableArray array];
            for (NSUInteger argument = 0; argument < arguments.count; argument++)
                variables[parameters[argument + 1]] = arguments[argument];
            index = start;
            continue;
        }
        if (opcode == VKReturn || opcode == VKEndFunction) {
            if (!callStack.count) { if (error) *error = @"Function return has no active call."; return nil; }
            id returned = @"";
            if (opcode == VKReturn) {
                NSString *runtimeError = nil;
                returned = valueOf(operands[0], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
            }
            NSDictionary *frame = callStack.lastObject;
            [callStack removeLastObject];
            variables = frame[@"variables"];
            scopeStack = frame[@"scopeStack"];
            variables[frame[@"resultName"]] = returned;
            index = [frame[@"returnIndex"] unsignedIntegerValue];
            continue;
        }
        if (opcode == VKScope) {
            [scopeStack addObject:[variables copy]];
            continue;
        }
        if (opcode == VKEndScope) {
            if (!scopeStack.count) { if (error) *error = @"end_scope has no matching scope."; return nil; }
            [variables setDictionary:scopeStack.lastObject];
            [scopeStack removeLastObject];
            continue;
        }
        if (opcode == VKTry) {
            if (!VKValidStateVariableName(operands[0]) || !VKValidStateVariableName(operands[1])) {
                if (error) *error = @"try needs a catch label and valid error variable.";
                return nil;
            }
            [tryHandlers addObject:@{
                @"label": operands[0],
                @"errorName": operands[1],
                @"callDepth": @(callStack.count),
                @"scopeDepth": @(scopeStack.count)
            }];
            continue;
        }
        if (opcode == VKEndTry) {
            NSDictionary *handler = tryHandlers.lastObject;
            if (!handler || [handler[@"callDepth"] unsignedIntegerValue] != callStack.count ||
                    [handler[@"scopeDepth"] unsignedIntegerValue] != scopeStack.count) {
                if (error) *error = @"end_try has no matching try in this scope.";
                return nil;
            }
            [tryHandlers removeLastObject];
            continue;
        }
        if (opcode == VKImport) {
            if (operands.count != 1 || ![operands[0] isEqualToString:@"ui"] || importedUI || ui.count) {
                if (error) *error = @"Place one 'import ui' before all UI instructions.";
                return nil;
            }
            importedUI = YES;
            continue;
        }
        if (opcode == VKNativeImport) {
            char nativeError[4096] = {0};
            NSString *libraryPath = nativePaths[operands[0]];
            if (!vk_native_load(libraryPath.fileSystemRepresentation, nativeError, sizeof(nativeError))) {
                if (error) *error = [NSString stringWithUTF8String:nativeError[0] ? nativeError : "Could not load native library."] ?: @"Native library load failed.";
                return nil;
            }
            continue;
        }
        if (opcode == VKNativeCall) {
            NSMutableArray *arguments = [NSMutableArray arrayWithCapacity:operands.count - 3];
            NSString *runtimeError = nil;
            for (NSUInteger argument = 3; argument < operands.count; argument++) {
                id value = valueOf(operands[argument], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (!VKValidStateValue(value, 0)) { if (error) *error = @"Native arguments must be JSON values."; return nil; }
                [arguments addObject:value];
            }
            NSError *jsonError = nil;
            NSData *argumentData = [NSJSONSerialization dataWithJSONObject:arguments options:NSJSONWritingFragmentsAllowed error:&jsonError];
            NSString *argumentJSON = argumentData ? [[NSString alloc] initWithData:argumentData encoding:NSUTF8StringEncoding] : nil;
            if (!argumentJSON) { if (error) *error = jsonError.localizedDescription ?: @"Could not encode native arguments as JSON."; return nil; }
            const NSUInteger resultCapacity = 1024 * 1024;
            char *resultJSON = calloc(resultCapacity, 1);
            char nativeError[4096] = {0};
            NSString *functionName = operands[2];
            BOOL called = resultJSON && vk_native_call(nativePaths[operands[1]].fileSystemRepresentation,
                    functionName.UTF8String, argumentJSON.UTF8String, resultJSON, resultCapacity,
                    nativeError, sizeof(nativeError));
            if (!called) {
                if (error) *error = [NSString stringWithUTF8String:nativeError[0] ? nativeError : "Could not allocate native result buffer."] ?: @"Native call failed.";
                free(resultJSON);
                return nil;
            }
            NSData *resultData = [NSData dataWithBytes:resultJSON length:strlen(resultJSON)];
            id result = [NSJSONSerialization JSONObjectWithData:resultData options:NSJSONReadingFragmentsAllowed error:&jsonError];
            free(resultJSON);
            if (!result || !VKValidStateValue(result, 0)) {
                if (error) *error = [NSString stringWithFormat:@"Native function %@ returned invalid or unsupported JSON%@.",
                        functionName, jsonError ? [NSString stringWithFormat:@": %@", jsonError.localizedDescription] : @""];
                return nil;
            }
            variables[operands[0]] = result;
            continue;
        }
        BOOL uiInstruction = opcodeIsUIInstruction(opcode);
        if (callbackMode && uiInstruction) { if (error) *error = @"UI commands cannot run inside a button callback."; return nil; }
        if (uiInstruction && !importedUI) { if (error) *error = @"Add 'import ui' before using UI instructions."; return nil; }
        if (opcode == VKServerScript || opcode == VKLocalScript) {
            if (scriptRole || index != 0) { if (error) *error = @"Declare one script role as the first instruction."; return nil; }
            scriptRole = opcode;
            continue;
        }
        if (scriptRole == VKServerScript && uiInstruction) { if (error) *error = @"Server scripts cannot create UI."; return nil; }
        if ((opcode >= VKNetListen && opcode <= VKNetBroadcast) || opcode == VKNetPeerCount) {
            if (!scriptRole) { if (error) *error = @"Declare server_script or local_script before networking."; return nil; }
            if (opcode == VKNetPeerCount) {
                NSString *name = operands[0];
                NSCharacterSet *invalidName = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"] invertedSet];
                if (!name.length || [name rangeOfCharacterFromSet:invalidName].location != NSNotFound || [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[name characterAtIndex:0]]) { if (error) *error = @"Invalid variable name for net_peer_count."; return nil; }
                variables[name] = @(networkClients.count + (networkChannel && networkChannel.descriptor >= 0 ? 1 : 0));
                continue;
            }
            if (opcode == VKNetListen && scriptRole != VKServerScript) { if (error) *error = @"net_listen requires server_script."; return nil; }
            if (opcode == VKNetConnect && scriptRole != VKLocalScript) { if (error) *error = @"net_connect requires local_script."; return nil; }
            if (opcode == VKNetListenMulti && scriptRole != VKServerScript) { if (error) *error = @"net_listen_multi requires server_script."; return nil; }
            if ((opcode == VKNetSendTo || opcode == VKNetReceiveFrom || opcode == VKNetBroadcast) && scriptRole != VKServerScript) { if (error) *error = @"Multi-client networking requires server_script."; return nil; }
            if (opcode == VKNetListenMulti) {
                NSString *runtimeError = nil;
                id hostValue = valueOf(operands[0], variables, &runtimeError);
                id portValue = valueOf(operands[1], variables, &runtimeError);
                id countValue = valueOf(operands[2], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (![hostValue isKindOfClass:NSString.class] || ![hostValue length] || [hostValue length] > 255 ||
                    ![portValue isKindOfClass:NSNumber.class] || [(NSNumber *)portValue doubleValue] < 1 || [(NSNumber *)portValue doubleValue] > 65535 || floor([(NSNumber *)portValue doubleValue]) != [(NSNumber *)portValue doubleValue] ||
                    ![countValue isKindOfClass:NSNumber.class] || [(NSNumber *)countValue doubleValue] < 2 || [(NSNumber *)countValue doubleValue] > 16 || floor([(NSNumber *)countValue doubleValue]) != [(NSNumber *)countValue doubleValue]) {
                    if (error) *error = @"net_listen_multi needs an address, port 1 to 65535, and client count 2 to 16.";
                    return nil;
                }
                int listener = VKOpenTCPListener(hostValue, [portValue unsignedIntegerValue]);
                if (listener < 0) { if (error) *error = [NSString stringWithFormat:@"Could not listen on %@:%@.", hostValue, portValue]; return nil; }
                NSMutableArray<VKTCPChannel *> *accepted = [NSMutableArray arrayWithCapacity:[countValue unsignedIntegerValue]];
                for (NSUInteger clientIndex = 0; clientIndex < [countValue unsignedIntegerValue]; clientIndex++) {
                    int descriptor = VKAcceptTCPClient(listener);
                    if (descriptor < 0) {
                        close(listener);
                        for (VKTCPChannel *client in accepted) [client closeChannel];
                        if (error) *error = @"Could not accept every requested TCP client.";
                        return nil;
                    }
                    [accepted addObject:[[VKTCPChannel alloc] initWithDescriptor:descriptor]];
                }
                close(listener);
                [networkChannel closeChannel];
                networkChannel = nil;
                for (VKTCPChannel *client in networkClients) [client closeChannel];
                networkClients = accepted;
                continue;
            }
            if (opcode == VKNetListen || opcode == VKNetConnect) {
                NSString *runtimeError = nil;
                id hostValue = valueOf(operands[0], variables, &runtimeError);
                id portValue = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (![hostValue isKindOfClass:NSString.class] || ![hostValue length] || [hostValue length] > 255 ||
                    ![portValue isKindOfClass:NSNumber.class] || [portValue doubleValue] < 1 || [portValue doubleValue] > 65535 || floor([portValue doubleValue]) != [portValue doubleValue]) {
                    if (error) *error = @"Network address must be nonempty text and port must be an integer from 1 to 65535.";
                    return nil;
                }
                int descriptor = VKOpenTCPConnection(hostValue, [portValue unsignedIntegerValue], opcode == VKNetListen);
                if (descriptor < 0) { if (error) *error = [NSString stringWithFormat:@"Could not %@ %@:%@.", opcode == VKNetListen ? @"accept a peer on" : @"connect to", hostValue, portValue]; return nil; }
                [networkChannel closeChannel];
                for (VKTCPChannel *client in networkClients) [client closeChannel];
                [networkClients removeAllObjects];
                networkChannel = [[VKTCPChannel alloc] initWithDescriptor:descriptor];
                continue;
            }
            if (opcode == VKNetSend) {
                if (!networkChannel || networkChannel.descriptor < 0) { if (error) *error = @"net_send requires an open connection."; return nil; }
                NSString *runtimeError = nil;
                id message = valueOf(operands[0], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (!VKSendNetworkMessage(networkChannel, [message description])) { if (error) *error = @"Could not send message; messages are limited to 16 KiB."; return nil; }
                continue;
            }
            if (opcode == VKNetReceive) {
                if (!networkChannel || networkChannel.descriptor < 0) { if (error) *error = @"net_receive requires an open connection."; return nil; }
                NSString *name = operands[0];
                NSCharacterSet *invalidName = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"] invertedSet];
                if (!name.length || [name rangeOfCharacterFromSet:invalidName].location != NSNotFound || [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[name characterAtIndex:0]]) { if (error) *error = @"Invalid variable name for net_receive."; return nil; }
                NSString *message = VKReceiveNetworkMessage(networkChannel);
                if (!message) { if (error) *error = @"Could not receive a valid UTF-8 message within 16 KiB."; return nil; }
                variables[name] = message;
                continue;
            }
            if (opcode == VKNetSendTo) {
                NSString *runtimeError = nil;
                id clientValue = valueOf(operands[0], variables, &runtimeError);
                id messageValue = valueOf(operands[1], variables, &runtimeError);
                NSUInteger clientID = [clientValue respondsToSelector:@selector(unsignedIntegerValue)] ? [clientValue unsignedIntegerValue] : 0;
                if (runtimeError || ![clientValue isKindOfClass:NSNumber.class] || clientID < 1 || clientID > networkClients.count) { if (error) *error = runtimeError ?: @"net_send_to client id must identify an accepted client."; return nil; }
                if (!VKSendNetworkMessage(networkClients[clientID - 1], [messageValue description])) { if (error) *error = @"Could not send message; messages are limited to 16 KiB."; return nil; }
                continue;
            }
            if (opcode == VKNetReceiveFrom) {
                NSString *clientName = operands[0], *messageName = operands[1];
                NSCharacterSet *invalidName = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"] invertedSet];
                if (!networkClients.count || !clientName.length || !messageName.length ||
                    [clientName rangeOfCharacterFromSet:invalidName].location != NSNotFound || [messageName rangeOfCharacterFromSet:invalidName].location != NSNotFound ||
                    [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[clientName characterAtIndex:0]] || [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[messageName characterAtIndex:0]]) {
                    if (error) *error = @"net_receive_from needs an open multi-client server and two valid variable names.";
                    return nil;
                }
                fd_set readable;
                FD_ZERO(&readable);
                int maximumDescriptor = -1;
                for (VKTCPChannel *client in networkClients) { FD_SET(client.descriptor, &readable); maximumDescriptor = MAX(maximumDescriptor, client.descriptor); }
                struct timeval timeout = {60, 0};
                int ready = select(maximumDescriptor + 1, &readable, NULL, NULL, &timeout);
                if (ready <= 0) { if (error) *error = @"Timed out waiting for a client message."; return nil; }
                for (NSUInteger clientIndex = 0; clientIndex < networkClients.count; clientIndex++) {
                    VKTCPChannel *client = networkClients[clientIndex];
                    if (!FD_ISSET(client.descriptor, &readable)) continue;
                    NSString *message = VKReceiveNetworkMessage(client);
                    if (!message) { if (error) *error = @"Could not receive a valid UTF-8 message within 16 KiB."; return nil; }
                    variables[clientName] = @(clientIndex + 1);
                    variables[messageName] = message;
                    break;
                }
                continue;
            }
            if (opcode == VKNetBroadcast) {
                NSString *runtimeError = nil;
                id message = valueOf(operands[0], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (!networkClients.count) { if (error) *error = @"net_broadcast requires accepted clients."; return nil; }
                for (VKTCPChannel *client in networkClients) if (!VKSendNetworkMessage(client, [message description])) { if (error) *error = @"Could not broadcast message; messages are limited to 16 KiB."; return nil; }
                continue;
            }
            [networkChannel closeChannel];
            networkChannel = nil;
            for (VKTCPChannel *client in networkClients) [client closeChannel];
            [networkClients removeAllObjects];
            continue;
        }
        if (opcode == VKHalt) {
            for (NSDictionary *snapshot in scopeStack.reverseObjectEnumerator) [variables setDictionary:snapshot];
            [scopeStack removeAllObjects];
            if (callStack.count) {
                NSDictionary *rootFrame = callStack.firstObject;
                for (NSDictionary *snapshot in [rootFrame[@"scopeStack"] reverseObjectEnumerator])
                    [programVariables setDictionary:snapshot];
                variables = programVariables;
            }
            [callStack removeAllObjects];
            break;
        }
        if (opcode == VKLabel) continue;
        if (opcode == VKJump || opcode == VKIf || opcode == VKUnless) {
            NSString *runtimeError = nil;
            id condition = opcode == VKJump ? @YES : valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            BOOL truth = [condition isKindOfClass:NSNumber.class] ? [condition doubleValue] != 0 :
                ([condition isKindOfClass:NSArray.class] || [condition isKindOfClass:NSDictionary.class])
                    ? [condition count] != 0 : [[condition description] length] != 0;
            NSString *target = operands[opcode == VKJump ? 0 : 1];
            NSNumber *destination = labels[target];
            if (!destination) { if (error) *error = [NSString stringWithFormat:@"Unknown label %@.", target]; return nil; }
            if ((opcode == VKJump) || (opcode == VKIf && truth) || (opcode == VKUnless && !truth)) index = destination.unsignedIntegerValue;
            continue;
        }
        if (opcode == VKUIID) {
            NSString *runtimeError = nil;
            id identifier = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            VKOpcode control = ui.count ? [ui.lastObject[0] unsignedCharValue] : 0;
            if (![identifier isKindOfClass:NSString.class] || ![identifier length] ||
                    !(control == VKUILabel || control == VKUIButton || control == VKUIInput || opcodeIs3DPrimitive(control)) || [uiIDs containsObject:identifier]) {
                if (error) *error = @"ui_id needs a unique nonempty id after a control or 3D object.";
                return nil;
            }
            [uiIDs addObject:identifier];
            uiIDTypes[identifier] = @(previousUI);
            [ui addObject:@[@(opcode), @[identifier]]];
            continue;
        }
        if (opcode == VKUIBind) {
            NSString *runtimeError = nil;
            id identifier = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            NSString *name = operands[1];
            id value = variables[name];
            VKOpcode target = [uiIDTypes[identifier] unsignedCharValue];
            if (![identifier isKindOfClass:NSString.class] || ![uiIDs containsObject:identifier] || !value || (target != VKUILabel && target != VKUIInput)) {
                if (error) *error = @"ui_bind needs an existing UI id and defined variable name.";
                return nil;
            }
            [ui addObject:@[@(opcode), @[identifier, name, [value description]]]];
            continue;
        }
        if (opcode == VKUIOnClick) {
            NSString *runtimeError = nil;
            id identifier = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (![identifier isKindOfClass:NSString.class] || ![uiIDs containsObject:identifier]) {
                if (error) *error = @"ui_onclick needs an existing button id.";
                return nil;
            }
            if ([uiIDTypes[identifier] unsignedCharValue] != VKUIButton) {
                if (error) *error = @"ui_onclick requires a button id.";
                return nil;
            }
            if ([callbackIDs containsObject:identifier]) {
                if (error) *error = [NSString stringWithFormat:@"Button %@ already has a callback.", identifier];
                return nil;
            }
            if (!labels[operands[1]]) {
                if (error) *error = [NSString stringWithFormat:@"Unknown callback label %@.", operands[1]];
                return nil;
            }
            [callbackIDs addObject:identifier];
            [ui addObject:@[@(opcode), @[identifier, operands[1]]]];
            continue;
        }
        if (opcode >= VKUIScene3D && opcode <= VKUISpin3D) {
            if (!ui.count) { if (error) *error = @"Create a window before adding a 3D scene."; return nil; }
            NSString *runtimeError = nil;
            if (opcode == VKUIScene3D) {
                if (sawScene3D) { if (error) *error = @"A window can only have one 3D viewport."; return nil; }
                NSMutableArray *values = [NSMutableArray array];
                for (NSString *operand in operands) {
                    id value = valueOf(operand, variables, &runtimeError);
                    if (runtimeError) { if (error) *error = runtimeError; return nil; }
                    [values addObject:value];
                }
                for (NSUInteger index = 0; index < values.count; index++) {
                    NSNumber *number = values[index];
                    if (![number isKindOfClass:NSNumber.class] || number.doubleValue < 0 || number.doubleValue > 10000) {
                        if (error) *error = @"3D viewport positions and sizes must be numbers from 0 to 10000.";
                        return nil;
                    }
                }
                if ([values[2] doubleValue] < 1 || [values[3] doubleValue] < 1) { if (error) *error = @"3D viewport dimensions must be positive."; return nil; }
                [ui addObject:@[@(opcode), values]];
                sawScene3D = YES;
                previousUI = opcode;
                continue;
            }
            if (!sawScene3D) { if (error) *error = @"Add ui_scene3d before 3D scene instructions."; return nil; }
            if (opcode == VKUISpin3D) {
                id identifier = valueOf(operands[0], variables, &runtimeError);
                id durationValue = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                NSNumber *duration = [durationValue isKindOfClass:NSNumber.class] ? durationValue : nil;
                if (![identifier isKindOfClass:NSString.class] || !opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]) ||
                        ![duration isKindOfClass:NSNumber.class] || duration.doubleValue < 0.1 || duration.doubleValue > 3600) {
                    if (error) *error = @"ui_spin3d needs a 3D object id and duration from 0.1 to 3600 seconds.";
                    return nil;
                }
                [ui addObject:@[@(opcode), @[identifier, duration]]];
                previousUI = opcode;
                continue;
            }
            NSMutableArray *values = [NSMutableArray array];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            if (opcode == VKUICamera3D && sawCamera3D) { if (error) *error = @"A 3D scene can only have one camera."; return nil; }
            if (opcode == VKUICamera3D && [values[0] doubleValue] == 0 && [values[1] doubleValue] == 0 && [values[2] doubleValue] == 0) { if (error) *error = @"3D camera cannot be placed at the origin."; return nil; }
            NSUInteger numericCount = values.count - ((opcode == VKUICamera3D || opcode == VKUILight3D) ? 0 : 1);
            for (NSUInteger index = 0; index < numericCount; index++) {
                id value = values[index];
                if (![value isKindOfClass:NSNumber.class] || [value doubleValue] < -10000 || [value doubleValue] > 10000) {
                    if (error) *error = @"3D coordinates and dimensions must be numbers from -10000 to 10000.";
                    return nil;
                }
            }
            if (opcode == VKUILight3D && [values[3] doubleValue] < 0) { if (error) *error = @"3D light intensity must be nonnegative."; return nil; }
            if (opcode == VKUIBox3D && ([values[3] doubleValue] <= 0 || [values[4] doubleValue] <= 0 || [values[5] doubleValue] <= 0)) { if (error) *error = @"3D box dimensions must be positive."; return nil; }
            if (opcode == VKUISphere3D && [values[3] doubleValue] <= 0) { if (error) *error = @"3D sphere radius must be positive."; return nil; }
            if (opcode == VKUICylinder3D && ([values[3] doubleValue] <= 0 || [values[4] doubleValue] <= 0)) { if (error) *error = @"3D cylinder dimensions must be positive."; return nil; }
            if (opcode == VKUICone3D && ([values[3] doubleValue] < 0 || [values[4] doubleValue] <= 0 || [values[5] doubleValue] <= 0 || ([values[3] doubleValue] == 0 && [values[4] doubleValue] == 0))) { if (error) *error = @"3D cone dimensions are invalid."; return nil; }
            if (opcode == VKUITorus3D && ([values[3] doubleValue] <= 0 || [values[4] doubleValue] <= 0)) { if (error) *error = @"3D torus radii must be positive."; return nil; }
            if (opcode == VKUIPlane3D && ([values[3] doubleValue] <= 0 || [values[4] doubleValue] <= 0)) { if (error) *error = @"3D plane dimensions must be positive."; return nil; }
            if (opcode >= VKUIBox3D && opcode <= VKUIPlane3D) {
                NSString *color = [values.lastObject isKindOfClass:NSString.class] ? values.lastObject : nil;
                NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
                if (!color || [hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] != 1) { if (error) *error = @"3D primitive color must use #RRGGBB."; return nil; }
            }
            [ui addObject:@[@(opcode), values]];
            if (opcode == VKUICamera3D) sawCamera3D = YES;
            if (opcodeIs3DPrimitive(opcode)) previousUI = opcode;
            continue;
        }
        if (opcode == VKUIFrame2D || opcode == VKUIFrame3D) {
            BOOL frame3D = opcode == VKUIFrame3D;
            if (frame3D ? (!sawScene3D || sawFrame3D) : (!sawScene2D || sawFrame2D)) {
                if (error) *error = frame3D ? @"ui_frame3d needs a 3D scene and may be used once." : @"ui_frame2d needs a 2D scene and may be used once.";
                return nil;
            }
            NSUInteger end = index + 1;
            VKOpcode endOpcode = frame3D ? VKUIEndFrame3D : VKUIEndFrame2D;
            while (end < instructions.count && [instructions[end][0] unsignedCharValue] != endOpcode) end++;
            if (end == instructions.count) { if (error) *error = frame3D ? @"ui_frame3d is missing ui_end_frame3d." : @"ui_frame2d is missing ui_end_frame2d."; return nil; }
            NSArray *callback = [instructions subarrayWithRange:NSMakeRange(index + 1, end - index - 1)];
            for (NSArray *instruction in callback) {
                VKOpcode callbackOpcode = [instruction[0] unsignedCharValue];
                if (!opcodeIsFrameCallbackInstruction(callbackOpcode)) {
                    if (error) *error = @"Frame callbacks allow variable, branch, and 2D action instructions only.";
                    return nil;
                }
                if (callbackOpcode == VKUIMove2D || callbackOpcode == VKUIForce2D || callbackOpcode == VKUISetVelocity2D ||
                    callbackOpcode == VKUIMove3D || callbackOpcode == VKUIForce3D || callbackOpcode == VKUISetVelocity3D || callbackOpcode == VKUIRemove3D) {
                    BOOL action3D = callbackOpcode == VKUIMove3D || callbackOpcode == VKUIForce3D || callbackOpcode == VKUISetVelocity3D || callbackOpcode == VKUIRemove3D;
                    if (action3D != frame3D) { if (error) *error = @"Frame callback actions must match the scene dimension."; return nil; }
                    NSString *callbackError = nil;
                    NSArray *callbackOperands = instruction[1];
                    NSString *identifierToken = callbackOperands[0];
                    id identifier = [identifierToken hasPrefix:@"$"] ? nil : valueOf(identifierToken, variables, &callbackError);
                    BOOL knownObject = [identifierToken hasPrefix:@"$"] || ([identifier isKindOfClass:NSString.class] && (action3D ? opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]) : [scene2DIDs containsObject:identifier]));
                    BOOL validNumbers = YES;
                    for (NSUInteger operand = 1; operand < callbackOperands.count; operand++) {
                        NSString *token = callbackOperands[operand];
                        if (![token hasPrefix:@"$"] && ![valueOf(token, variables, &callbackError) isKindOfClass:NSNumber.class]) validNumbers = NO;
                    }
                    if (callbackError || !knownObject || !validNumbers) {
                        if (error) *error = action3D ? @"3D callback action needs an existing 3D object id and numeric values." : @"Frame callback action needs an existing 2D object id and numeric values.";
                        return nil;
                    }
                }
            }
            [ui addObject:@[@(VKUIFrameData), @[@(frame3D ? VKUIScene3D : VKUIScene2D), callback, variables]]];
            if (frame3D) sawFrame3D = YES;
            else sawFrame2D = YES;
            index = end;
            continue;
        }
        if (opcode == VKUIEndFrame2D) { if (error) *error = @"ui_end_frame2d must close ui_frame2d."; return nil; }
        if (opcode == VKUIEndFrame3D) { if (error) *error = @"ui_end_frame3d must close ui_frame3d."; return nil; }
        if (opcodeIs3DGameInstruction(opcode)) {
            if (!sawScene3D) { if (error) *error = @"Add ui_scene3d before 3D physics instructions."; return nil; }
            NSString *runtimeError = nil;
            NSMutableArray *values = [NSMutableArray array];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            if (opcode == VKUIMesh3D) {
                NSString *path = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                NSString *color = [values[5] isKindOfClass:NSString.class] ? values[5] : nil;
                NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
                if (!path.length || !color || [hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] != 1) { if (error) *error = @"ui_mesh3d needs a model path and #RRGGBB color."; return nil; }
                for (NSUInteger component = 1; component <= 4; component++) {
                    if (![values[component] isKindOfClass:NSNumber.class] || fabs([values[component] doubleValue]) > 10000 || (component == 4 && [values[component] doubleValue] <= 0)) { if (error) *error = @"ui_mesh3d needs numeric coordinates and a positive scale up to 10000."; return nil; }
                }
                previousUI = opcode;
            } else if (opcode == VKUIGravity3D) {
                if (sawGravity3D || values.count != 3) { if (error) *error = @"A 3D scene can only have one gravity vector."; return nil; }
                for (id component in values) if (![component isKindOfClass:NSNumber.class] || fabs([component doubleValue]) > 10000) { if (error) *error = @"3D gravity values must be numbers from -10000 to 10000."; return nil; }
                sawGravity3D = YES;
            } else if (opcode == VKUIPhysics3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                VKOpcode type = identifier ? [uiIDTypes[identifier] unsignedCharValue] : 0;
                if (!identifier.length || !opcodeIs3DPrimitive(type) || ![values[1] isKindOfClass:NSNumber.class] || [values[1] doubleValue] < 0 || [values[1] doubleValue] > 10000 || ![values[2] isKindOfClass:NSNumber.class] || [values[2] doubleValue] < 0 || [values[2] doubleValue] > 1) {
                    if (error) *error = @"ui_physics3d needs an object id, mass from 0 to 10000, and restitution from 0 to 1.";
                    return nil;
                }
            } else if (opcode == VKUIVoxel3D || opcode == VKUIVoxelControls3D) {
                NSUInteger numericCount = opcode == VKUIVoxel3D ? 3 : 1;
                BOOL valid = YES;
                for (NSUInteger component = 0; component < numericCount && valid; component++) {
                    id value = values[component];
                    valid = [value isKindOfClass:NSNumber.class] && fabs([value doubleValue]) <= 10000;
                    if (opcode == VKUIVoxel3D && valid) valid = floor([value doubleValue]) == [value doubleValue];
                }
                if (opcode == VKUIVoxelControls3D && valid) valid = [values[0] doubleValue] > 0 && [values[0] doubleValue] <= 10;
                NSString *color = [values.lastObject isKindOfClass:NSString.class] ? values.lastObject : nil;
                NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
                valid = valid && color && [hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] == 1;
                if (!valid) { if (error) *error = opcode == VKUIVoxel3D ? @"ui_voxel3d needs integer coordinates and a #RRGGBB color." : @"ui_voxel_controls3d needs a step from 0 to 10 and a #RRGGBB color."; return nil; }
            } else if (opcode == VKUIRemove3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                if (!identifier.length || !opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue])) { if (error) *error = @"ui_remove3d needs an existing 3D object id."; return nil; }
            } else if (opcode == VKUIFollow3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                NSString *target = [values[1] isKindOfClass:NSString.class] ? values[1] : nil;
                BOOL valid = identifier.length && target.length && ![identifier isEqualToString:target] && opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]) && opcodeIs3DPrimitive([uiIDTypes[target] unsignedCharValue]) && [values[2] isKindOfClass:NSNumber.class] && [values[2] doubleValue] >= 0 && [values[2] doubleValue] <= 10000;
                if (!valid) { if (error) *error = @"ui_follow3d needs two different 3D object ids and speed from 0 to 10000."; return nil; }
            } else if (opcode == VKUIAnimate3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                BOOL valid = identifier.length && opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]);
                for (NSUInteger component = 1; component <= 3 && valid; component++) valid = [values[component] isKindOfClass:NSNumber.class] && fabs([values[component] doubleValue]) <= 10000;
                valid = valid && [values[4] isKindOfClass:NSNumber.class] && [values[4] doubleValue] >= 0.1 && [values[4] doubleValue] <= 3600;
                if (!valid) { if (error) *error = @"ui_animate3d needs a 3D object id, three offsets, and duration from 0.1 to 3600 seconds."; return nil; }
            } else if (opcode == VKUIKeyMove3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                NSString *key = [values[1] isKindOfClass:NSString.class] ? values[1] : nil;
                BOOL valid = identifier.length && opcodeIs3DPrimitive([uiIDTypes[identifier] unsignedCharValue]) && key.length && key.length <= 16;
                for (NSUInteger component = 2; component < 5 && valid; component++) valid = [values[component] isKindOfClass:NSNumber.class] && fabs([values[component] doubleValue]) <= 10000;
                if (!valid) { if (error) *error = @"ui_keymove3d needs a 3D object id, key, and three numeric movement values."; return nil; }
                values[1] = key.lowercaseString;
            } else if (opcode == VKUIVelocity3D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                VKOpcode type = identifier ? [uiIDTypes[identifier] unsignedCharValue] : 0;
                if (!identifier.length || !opcodeIs3DPrimitive(type) || ![values[1] isKindOfClass:NSNumber.class] || ![values[2] isKindOfClass:NSNumber.class] || ![values[3] isKindOfClass:NSNumber.class] || fabs([values[1] doubleValue]) > 10000 || fabs([values[2] doubleValue]) > 10000 || fabs([values[3] doubleValue]) > 10000) {
                    if (error) *error = @"ui_velocity3d needs a 3D object id and three velocity components from -10000 to 10000.";
                    return nil;
                }
            } else {
                if (error) *error = @"3D callback actions must be inside ui_frame3d.";
                return nil;
            }
            [ui addObject:@[@(opcode), values]];
            continue;
        }
        if (opcodeIs2DGameInstruction(opcode)) {
            if (!ui.count) { if (error) *error = @"Create a window before adding a 2D game scene."; return nil; }
            NSString *runtimeError = nil;
            NSMutableArray *values = [NSMutableArray array];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            if (opcode == VKUIScene2D) {
                if (sawScene2D) { if (error) *error = @"A window can only have one 2D game scene."; return nil; }
                for (id value in values) if (![value isKindOfClass:NSNumber.class] || [value doubleValue] < 0 || [value doubleValue] > 10000) {
                    if (error) *error = @"2D viewport positions and sizes must be numbers from 0 to 10000.";
                    return nil;
                }
                if ([values[2] doubleValue] < 1 || [values[3] doubleValue] < 1) { if (error) *error = @"2D viewport dimensions must be positive."; return nil; }
                sawScene2D = YES;
            } else if (opcode == VKUIRect2D || opcode == VKUICircle2D) {
                if (!sawScene2D) { if (error) *error = @"Add ui_scene2d before 2D game objects."; return nil; }
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                if (!identifier.length || [scene2DIDs containsObject:identifier]) { if (error) *error = @"2D object ids must be unique nonempty text."; return nil; }
                NSUInteger numericCount = opcode == VKUIRect2D ? 4 : 3;
                for (NSUInteger index = 1; index <= numericCount; index++) if (![values[index] isKindOfClass:NSNumber.class] || [values[index] doubleValue] < 0 || [values[index] doubleValue] > 10000) {
                    if (error) *error = @"2D object coordinates and sizes must be numbers from 0 to 10000.";
                    return nil;
                }
                if ([values[3] doubleValue] < 1 || (opcode == VKUIRect2D && [values[4] doubleValue] < 1)) { if (error) *error = @"2D object dimensions must be positive."; return nil; }
                NSString *color = [values.lastObject isKindOfClass:NSString.class] ? values.lastObject : nil;
                NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
                if (!color || [hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] != 1) { if (error) *error = @"2D object color must use #RRGGBB."; return nil; }
                [scene2DIDs addObject:identifier];
            } else if (opcode == VKUIGravity2D) {
                if (!sawScene2D || sawGravity2D || ![values[0] isKindOfClass:NSNumber.class] || ![values[1] isKindOfClass:NSNumber.class] || fabs([values[0] doubleValue]) > 10000 || fabs([values[1] doubleValue]) > 10000) {
                    if (error) *error = @"ui_gravity2d needs one scene and numeric gravity values from -10000 to 10000.";
                    return nil;
                }
                sawGravity2D = YES;
            } else if (opcode == VKUIPhysics2D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                NSNumber *mass = values[1], *restitution = values[2];
                if (!sawScene2D || !identifier.length || ![scene2DIDs containsObject:identifier] ||
                    ![mass isKindOfClass:NSNumber.class] || mass.doubleValue < 0 || mass.doubleValue > 10000 ||
                    ![restitution isKindOfClass:NSNumber.class] || restitution.doubleValue < 0 || restitution.doubleValue > 1) {
                    if (error) *error = @"ui_physics2d needs an object id, mass from 0 to 10000, and restitution from 0 to 1.";
                    return nil;
                }
            } else if (opcode == VKUIVelocity2D || opcode == VKUIKeyMove2D) {
                NSString *identifier = [values[0] isKindOfClass:NSString.class] ? values[0] : nil;
                if (!sawScene2D || !identifier.length || ![scene2DIDs containsObject:identifier]) { if (error) *error = @"2D motion instructions need an existing object id."; return nil; }
                NSUInteger numericStart = opcode == VKUIVelocity2D ? 1 : 2;
                if (opcode == VKUIKeyMove2D && (![values[1] isKindOfClass:NSString.class] || ![values[1] length] || [values[1] length] > 16)) { if (error) *error = @"2D movement keys must be text of 1 to 16 characters."; return nil; }
                for (NSUInteger index = numericStart; index < values.count; index++) if (![values[index] isKindOfClass:NSNumber.class] || fabs([values[index] doubleValue]) > 10000) { if (error) *error = @"2D movement values must be numbers from -10000 to 10000."; return nil; }
                if (opcode == VKUIKeyMove2D) values[1] = [values[1] lowercaseString];
            } else {
                if (error) *error = @"2D callback actions must be inside ui_frame2d.";
                return nil;
            }
            [ui addObject:@[@(opcode), values]];
            if (opcode == VKUIScene2D || opcode == VKUIRect2D || opcode == VKUICircle2D) previousUI = opcode;
            continue;
        }
        NSString *runtimeError = nil;
        if (opcode >= VKUIShortcut && opcode <= VKUIAutoTurn) {
            if (!ui.count) { if (error) *error = @"Create a window before adding an action."; return nil; }
            NSMutableArray *values = [NSMutableArray array];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            if (opcode == VKUIShortcut || opcode == VKUIKeynote) {
                if (![values[0] isKindOfClass:NSString.class] || ![values[0] length] || [values[0] length] > 40) { if (error) *error = @"The shortcut key must be text of 1 to 40 characters."; return nil; }
            }
            if (opcode == VKUIShortcut && ![values[1] isKindOfClass:NSString.class]) { if (error) *error = @"The shortcut message must be text."; return nil; }
            if (opcode == VKUISound && (![values[0] isKindOfClass:NSString.class] || ![values[0] length])) { if (error) *error = @"The sound path must be nonempty text."; return nil; }
            if (opcode == VKUIKeyboard) {
                NSString *instrument = [values[0] isKindOfClass:NSString.class] ? [values[0] lowercaseString] : @"";
                NSNumber *base = values[1];
                if (![@[@"piano", @"guitar"] containsObject:instrument] || ![base isKindOfClass:NSNumber.class] || base.doubleValue < 0 || base.doubleValue > 111 || floor(base.doubleValue) != base.doubleValue) {
                    if (error) *error = @"Use piano or guitar and a base MIDI note from 0 to 111.";
                    return nil;
                }
                values[0] = instrument;
            }
            if (opcode == VKUIAutoTurn) {
                if (previousUI != VKUILabel && previousUI != VKUIButton && previousUI != VKUIInput) { if (error) *error = @"auto_turn must follow a UI control."; return nil; }
                NSNumber *seconds = values[0];
                if (![seconds isKindOfClass:NSNumber.class] || seconds.doubleValue < 0.1 || seconds.doubleValue > 3600) { if (error) *error = @"auto_turn duration must be from 0.1 to 3600 seconds."; return nil; }
            }
            if (opcode == VKUINote || opcode == VKUIKeynote) {
                NSUInteger start = opcode == VKUIKeynote ? 1 : 0;
                NSString *instrument = [values[start] isKindOfClass:NSString.class] ? [values[start] lowercaseString] : @"";
                NSNumber *note = values[start + 1], *duration = values[start + 2];
                if (![@[@"piano", @"guitar"] containsObject:instrument] || ![note isKindOfClass:NSNumber.class] ||
                        note.doubleValue < 0 || note.doubleValue > 127 || floor(note.doubleValue) != note.doubleValue ||
                        ![duration isKindOfClass:NSNumber.class] || duration.doubleValue < 0.05 || duration.doubleValue > 10) {
                    if (error) *error = @"Use piano or guitar, MIDI note 0 to 127, and duration 0.05 to 10 seconds.";
                    return nil;
                }
                values[start] = instrument;
            }
            [ui addObject:@[@(opcode), values]];
            previousUI = opcode;
            continue;
        }
        if (opcode == VKUIColor) {
            if (!ui.count) { if (error) *error = @"Create a window before setting a UI color."; return nil; }
            id value = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            NSString *color = [value isKindOfClass:[NSString class]] ? value : nil;
            NSRegularExpression *hex = [NSRegularExpression regularExpressionWithPattern:@"^#[0-9A-Fa-f]{6}$" options:0 error:nil];
            if (!color || [hex numberOfMatchesInString:color options:0 range:NSMakeRange(0, color.length)] != 1) {
                if (error) *error = @"ui_color expects a #RRGGBB color.";
                return nil;
            }
            uiColor = color;
            continue;
        }
        if (opcode >= VKWindow && opcode <= VKUIInput) {
            if ((opcode == VKWindow && ui.count != 0) || (opcode != VKWindow && ui.count == 0)) { if (error) *error = @"A UI must start with exactly one window instruction."; return nil; }
            NSMutableArray *values = [NSMutableArray array];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            NSUInteger numericEnd = opcode == VKUIButton ? values.count - 1 : values.count;
            for (NSUInteger argument = 1; argument < numericEnd; argument++) {
                if (![values[argument] isKindOfClass:[NSNumber class]] || [values[argument] doubleValue] < 0 || [values[argument] doubleValue] > 10000) { if (error) *error = @"UI positions and sizes must be numbers from 0 to 10000."; return nil; }
            }
            NSUInteger sizeStart = opcode == VKWindow ? 1 : 3;
            if ([values[sizeStart] doubleValue] < 1 || [values[sizeStart + 1] doubleValue] < 1) { if (error) *error = @"UI widths and heights must be positive."; return nil; }
            if (opcode != VKWindow) [values addObject:uiColor];
            [ui addObject:@[@(opcode), values]];
            previousUI = opcode;
            continue;
        }
        if (opcode == VKOut) {
            id value = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            [output appendFormat:@"%@\n", VKDisplayValue(value)];
            continue;
        }
        if (opcode == VKTerminalKeywords || opcode == VKTerminalEcho || opcode == VKTerminalRun) {
            NSString *terminalOutput = nil;
            if (opcode == VKTerminalKeywords) terminalOutput = @"terminal_run help|date|pwd; terminal_echo value; terminal_keywords";
            else {
                id value = valueOf(operands[0], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                if (opcode == VKTerminalEcho) terminalOutput = VKDisplayValue(value);
                else if (![value isKindOfClass:NSString.class]) { if (error) *error = @"terminal_run requires a text keyword. Use help, date, or pwd."; return nil; }
                else {
                    NSString *keyword = [value lowercaseString];
                    if ([keyword isEqualToString:@"help"]) terminalOutput = @"Available terminal_run keywords: date, help, pwd. Use terminal_echo to print text.";
                    else if ([keyword isEqualToString:@"date"]) {
                        NSDateFormatter *formatter = [[NSDateFormatter alloc] init];
                        formatter.locale = [[NSLocale alloc] initWithLocaleIdentifier:@"en_US_POSIX"];
                        formatter.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0];
                        formatter.dateFormat = @"yyyy-MM-dd";
                        terminalOutput = [formatter stringFromDate:[NSDate date]];
                    } else if ([keyword isEqualToString:@"pwd"]) terminalOutput = NSFileManager.defaultManager.currentDirectoryPath;
                    else { if (error) *error = @"Unsupported terminal keyword. Use help, date, or pwd."; return nil; }
                }
            }
            [output appendFormat:@"%@\n", terminalOutput ?: @""];
            continue;
        }
        if (opcode == VKCite) {
            NSMutableArray *values = [NSMutableArray arrayWithCapacity:4];
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
                BOOL yearIsText = [values[2] isKindOfClass:NSString.class];
                BOOL yearIsNumber = [values[2] isKindOfClass:NSNumber.class];
                if (![values[0] isKindOfClass:NSString.class] || ![values[0] length] ||
                    ![values[1] isKindOfClass:NSString.class] || ![values[1] length] ||
                    (!yearIsText && !yearIsNumber) || ![[values[2] description] length] ||
                    ![values[3] isKindOfClass:NSString.class] || ![values[3] length]) {
                if (error) *error = @"cite expects nonempty author, title, year, and URL fields.";
                return nil;
            }
            [output appendFormat:@"%@. (%@). %@. %@\n", values[0], values[2], values[1], values[3]];
            continue;
        }
        if (opcode == VKCodecList) {
            [output appendFormat:@"%s\n", vkc_format_list()];
            continue;
        }
        if (opcode == VKAIClear) {
            vk_ai_clear(&aiState->context);
            continue;
        }
        if (opcode == VKAIConfigure || opcode == VKTrain) {
            id first = valueOf(operands[0], variables, &runtimeError);
            id second = valueOf(operands[1], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (![first isKindOfClass:NSString.class] || ![second isKindOfClass:NSString.class]) {
                if (error) *error = @"AI command operands must be text.";
                return nil;
            }
            char message[1024] = {0};
            int ok;
            if (opcode == VKTrain && [first isEqualToString:@"synthetic"]) {
                VKAIContext generated; vk_ai_init(&generated);
                ok = 1;
                for (unsigned index = 0; index < 3 && ok; index++) {
                    char source[256];
                    ok = vk_ai_synthetic_source([second UTF8String], index, source, sizeof(source), message, sizeof(message));
                    NSString *compileError = nil;
                    NSData *trainingCode = ok ? [VKEngine compile:[NSString stringWithUTF8String:source] error:&compileError] : nil;
                    if (ok && !trainingCode) { snprintf(message, sizeof(message), "%s", compileError.UTF8String); ok = 0; }
                    char *tree = ok ? vk_ai_code_tree(trainingCode.bytes, trainingCode.length, source, message, sizeof(message)) : NULL;
                    if (ok) ok = tree && vk_ai_add_text(&generated, "synthetic", tree, message, sizeof(message));
                    free(tree);
                }
                if (ok) ok = vk_ai_add_text(&aiState->context, "synthetic", generated.knowledge, message, sizeof(message));
                vk_ai_destroy(&generated);
            } else if (opcode == VKTrain && ([first isEqualToString:@"code"] || ([first isEqualToString:@"file"] && [[second pathExtension] isEqualToString:@"vk"]))) {
                char *fileSource = [first isEqualToString:@"file"] ? vk_ai_read_file([second UTF8String], message, sizeof(message)) : NULL;
                if ([first isEqualToString:@"file"] && !fileSource) { if (error) *error = [NSString stringWithUTF8String:message]; return nil; }
                NSString *source = fileSource ? [NSString stringWithUTF8String:fileSource] : second;
                NSString *compileError = nil;
                NSData *trainingCode = [VKEngine compile:source error:&compileError];
                if (!trainingCode) { free(fileSource); if (error) *error = @"Training code failed syntax checking."; return nil; }
                char *tree = vk_ai_code_tree(trainingCode.bytes, trainingCode.length, source.UTF8String, message, sizeof(message));
                free(fileSource);
                ok = tree && vk_ai_add_text(&aiState->context, "code", tree, message, sizeof(message));
                free(tree);
            } else ok = opcode == VKAIConfigure
                ? vk_ai_configure(&aiState->context, [first UTF8String], [second UTF8String], message, sizeof(message))
                : vk_ai_train(&aiState->context, [first UTF8String], [second UTF8String], message, sizeof(message));
            if (!ok) { if (error) *error = [NSString stringWithUTF8String:message]; return nil; }
            continue;
        }
        if (opcode == VKSave || opcode == VKLoad) {
            id path = valueOf(operands[0], variables, &runtimeError);
            if (runtimeError || ![path isKindOfClass:NSString.class]) {
                if (error) *error = runtimeError ?: @"Game save paths must be text.";
                VK_HANDLE_COLLECTION_FAILURE();
            }
            BOOL ok = opcode == VKSave ? VKSaveGameState(variables, path, error) : VKLoadGameState(variables, path, error);
            if (!ok) VK_HANDLE_COLLECTION_FAILURE();
            continue;
        }
        if (opcode >= VKTrack && opcode <= VKTrackReset) {
            id trackedValue = operands.count > 1 ? valueOf(operands[1], variables, &runtimeError) : nil;
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (!VKApplyTracker(opcode, variables, operands[0], trackedValue, error)) return nil;
            continue;
        }
        if (opcode == VKList || opcode == VKMap) {
            NSString *name = operands[0];
            if (!VKValidStateVariableName(name)) { if (error) *error = @"Invalid variable name."; return nil; }
            variables[name] = opcode == VKList ? @[] : @{};
            continue;
        }
        if (opcode == VKListAppend || opcode == VKListGet || opcode == VKListSet ||
            opcode == VKListRemove || opcode == VKListSlice || opcode == VKMapSet ||
            opcode == VKMapGet || opcode == VKMapRemove || opcode == VKMapHas) {
            NSUInteger collectionIndex = 0, start = 0, sliceCount = 0;
            id collection = nil, itemValue = nil, indexValue = nil;
            NSString *mapKey = nil;
            if (opcode == VKListAppend || opcode == VKListSet || opcode == VKMapSet) {
                NSString *name = operands[0];
                if (!VKValidStateVariableName(name)) { if (error) *error = @"Invalid variable name."; VK_HANDLE_COLLECTION_FAILURE(); }
                collection = variables[name];
                if (opcode == VKMapSet && ![collection isKindOfClass:NSDictionary.class]) { if (error) *error = @"map_set requires a map."; VK_HANDLE_COLLECTION_FAILURE(); }
                if ((opcode == VKListAppend || opcode == VKListSet) && ![collection isKindOfClass:NSArray.class]) { if (error) *error = opcode == VKListAppend ? @"list_append requires a list." : @"list_set requires a list."; VK_HANDLE_COLLECTION_FAILURE(); }
                if (opcode == VKListAppend) {
                    itemValue = valueOf(operands[1], variables, &runtimeError);
                    if (runtimeError) { if (error) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                    NSMutableArray *updated = [collection mutableCopy];
                    [updated addObject:itemValue];
                    variables[name] = [updated copy];
                    continue;
                }
                if (opcode == VKMapSet) {
                    id keyValue = valueOf(operands[1], variables, &runtimeError);
                    if (runtimeError || !VKMapKey(keyValue, &mapKey, error)) { if (error && runtimeError) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                    itemValue = valueOf(operands[2], variables, &runtimeError);
                    if (runtimeError) { if (error) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                    NSMutableDictionary *updated = [collection mutableCopy];
                    updated[mapKey] = itemValue;
                    variables[name] = [updated copy];
                    continue;
                }
                indexValue = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError || !VKCollectionIndex(indexValue, [collection count], NO, &collectionIndex, error)) { if (error && runtimeError) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                itemValue = valueOf(operands[2], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                NSMutableArray *updated = [collection mutableCopy];
                updated[collectionIndex] = itemValue;
                variables[name] = [updated copy];
                continue;
            }
            if (opcode == VKListGet || opcode == VKListSlice || opcode == VKMapGet || opcode == VKMapHas) {
                NSString *destination = operands[0];
                if (!VKValidStateVariableName(destination)) { if (error) *error = @"Invalid variable name."; VK_HANDLE_COLLECTION_FAILURE(); }
                collection = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                if (opcode == VKMapGet || opcode == VKMapHas) {
                    if (![collection isKindOfClass:NSDictionary.class]) { if (error) *error = opcode == VKMapGet ? @"map_get requires a map." : @"map_has requires a map."; VK_HANDLE_COLLECTION_FAILURE(); }
                    id keyValue = valueOf(operands[2], variables, &runtimeError);
                    if (runtimeError || !VKMapKey(keyValue, &mapKey, error)) { if (error && runtimeError) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                    id found = collection[mapKey];
                    if (opcode == VKMapHas) variables[destination] = @(found != nil);
                    else if (!found) { if (error) *error = @"Map key does not exist."; VK_HANDLE_COLLECTION_FAILURE(); }
                    else variables[destination] = found;
                    continue;
                }
                if (![collection isKindOfClass:NSArray.class]) { if (error) *error = opcode == VKListGet ? @"list_get requires a list." : @"list_slice requires a list."; VK_HANDLE_COLLECTION_FAILURE(); }
                indexValue = valueOf(operands[2], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                if (opcode == VKListGet) {
                    if (!VKCollectionIndex(indexValue, [collection count], NO, &collectionIndex, error)) VK_HANDLE_COLLECTION_FAILURE();
                    variables[destination] = collection[collectionIndex];
                } else {
                    if (!VKCollectionIndex(indexValue, [collection count], YES, &start, error)) VK_HANDLE_COLLECTION_FAILURE();
                    id countValue = valueOf(operands[3], variables, &runtimeError);
                    if (runtimeError || !VKCollectionIndex(countValue, [collection count] - start, YES, &sliceCount, error)) {
                        if (error && runtimeError) *error = runtimeError;
                        VK_HANDLE_COLLECTION_FAILURE();
                    }
                    variables[destination] = [collection subarrayWithRange:NSMakeRange(start, sliceCount)];
                }
                continue;
            }
            if (opcode == VKListRemove) {
                NSString *name = operands[0];
                if (!VKValidStateVariableName(name)) { if (error) *error = @"Invalid variable name."; VK_HANDLE_COLLECTION_FAILURE(); }
                collection = variables[name];
                if (![collection isKindOfClass:NSArray.class]) { if (error) *error = @"list_remove requires a list."; VK_HANDLE_COLLECTION_FAILURE(); }
                indexValue = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError || !VKCollectionIndex(indexValue, [collection count], NO, &collectionIndex, error)) { if (error && runtimeError) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                NSMutableArray *updated = [collection mutableCopy];
                [updated removeObjectAtIndex:collectionIndex];
                variables[name] = [updated copy];
                continue;
            }
            if (opcode == VKMapRemove) {
                NSString *name = operands[0];
                if (!VKValidStateVariableName(name)) { if (error) *error = @"Invalid variable name."; VK_HANDLE_COLLECTION_FAILURE(); }
                collection = variables[name];
                if (![collection isKindOfClass:NSDictionary.class]) { if (error) *error = @"map_remove requires a map."; VK_HANDLE_COLLECTION_FAILURE(); }
                id keyValue = valueOf(operands[1], variables, &runtimeError);
                if (runtimeError || !VKMapKey(keyValue, &mapKey, error)) { if (error && runtimeError) *error = runtimeError; VK_HANDLE_COLLECTION_FAILURE(); }
                if (!collection[mapKey]) { if (error) *error = @"Map key does not exist."; VK_HANDLE_COLLECTION_FAILURE(); }
                NSMutableDictionary *updated = [collection mutableCopy];
                [updated removeObjectForKey:mapKey];
                variables[name] = [updated copy];
                continue;
            }
        }
        NSString *name = operands[0];
        NSCharacterSet *invalidName = [[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"] invertedSet];
        if (!name.length || [name rangeOfCharacterFromSet:invalidName].location != NSNotFound || [[NSCharacterSet decimalDigitCharacterSet] characterIsMember:[name characterAtIndex:0]]) { if (error) *error = @"Invalid variable name."; return nil; }
        id original = variables[name];
        id value = operands.count > 1 ? valueOf(operands[1], variables, &runtimeError) : nil;
        if (runtimeError) { if (error) *error = runtimeError; return nil; }
        if (opcode == VKText) { variables[name] = VKDisplayValue(value); continue; }
        if (opcode == VKSet) { variables[name] = value; continue; }
        if (opcode == VKFormat) {
            if (![value isKindOfClass:NSString.class]) { if (error) *error = @"format template must be text."; return nil; }
            NSString *formatted = VKFormatTemplate(value, variables, error);
            if (!formatted) return nil;
            variables[name] = formatted;
            continue;
        }
        if (opcode == VKAIAsk) {
            if (![value isKindOfClass:NSString.class]) { if (error) *error = @"ai_ask requires a text question."; return nil; }
            char message[1024] = {0};
            char *answer = vk_ai_ask(&aiState->context, [value UTF8String], message, sizeof(message));
            if (!answer) { if (error) *error = [NSString stringWithUTF8String:message]; return nil; }
            NSString *text = [NSString stringWithUTF8String:answer];
            free(answer);
            if (!text) { if (error) *error = @"AI returned invalid UTF-8 text."; return nil; }
            variables[name] = text;
            continue;
        }
        if (!original) { if (error) *error = [NSString stringWithFormat:@"Unknown variable $%@.", name]; return nil; }
        if (opcode == VKIsList) { variables[name] = @([original isKindOfClass:NSArray.class]); continue; }
        if (opcode == VKIsMap) { variables[name] = @([original isKindOfClass:NSDictionary.class]); continue; }
        if (opcode == VKIsNumber) { variables[name] = @([original isKindOfClass:[NSNumber class]]); continue; }
        if (opcode == VKIsText) { variables[name] = @([original isKindOfClass:[NSString class]]); continue; }
        if (opcode == VKEmpty) {
            NSUInteger count = [original isKindOfClass:NSArray.class] || [original isKindOfClass:NSDictionary.class]
                ? [original count] : [VKDisplayValue(original) length];
            variables[name] = @(count == 0);
            continue;
        }
        if (opcode == VKConcat) {
            NSMutableString *joined = [VKDisplayValue(original) mutableCopy];
            [joined appendString:VKDisplayValue(value)];
            for (NSUInteger operand = 2; operand < operands.count; operand++) {
                id piece = valueOf(operands[operand], variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [joined appendString:VKDisplayValue(piece)];
            }
            variables[name] = joined;
            continue;
        }
        if (opcode == VKEncode || opcode == VKDecode) {
            NSData *input = [VKDisplayValue(original) dataUsingEncoding:NSUTF8StringEncoding];
            vkc_buf transformed = {0};
            char message[1024] = {0};
            if (!vkc_transform(opcode == VKEncode, [VKDisplayValue(value) UTF8String], input.bytes, input.length, 1, &transformed, message, sizeof(message))) {
                if (error) *error = [NSString stringWithUTF8String:message];
                return nil;
            }
            NSString *result = [[NSString alloc] initWithBytes:transformed.p length:transformed.n encoding:NSUTF8StringEncoding];
            free(transformed.p);
            if (!result) { if (error) *error = @"The result is not valid UTF-8 text."; return nil; }
            variables[name] = result;
            continue;
        }
        if (opcode == VKUpper) { variables[name] = [VKDisplayValue(original) uppercaseString]; continue; }
        if (opcode == VKLower) { variables[name] = [VKDisplayValue(original) lowercaseString]; continue; }
        if (opcode == VKLength) {
            NSUInteger length = [original isKindOfClass:NSArray.class] || [original isKindOfClass:NSDictionary.class]
                ? [original count] : [VKDisplayValue(original) length];
            variables[name] = @(length);
            continue;
        }
        if (opcode == VKTrim) { variables[name] = [VKDisplayValue(original) stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]; continue; }
        if (opcode == VKContains) {
            if ([original isKindOfClass:NSArray.class]) variables[name] = @([original containsObject:value]);
            else if ([original isKindOfClass:NSDictionary.class]) variables[name] = @([value isKindOfClass:NSString.class] && original[value] != nil);
            else variables[name] = @([VKDisplayValue(original) containsString:VKDisplayValue(value)]);
            continue;
        }
        if (opcode == VKStartsWith) { variables[name] = @([VKDisplayValue(original) hasPrefix:VKDisplayValue(value)]); continue; }
        if (opcode == VKEndsWith) { variables[name] = @([VKDisplayValue(original) hasSuffix:VKDisplayValue(value)]); continue; }
        if (opcode == VKReplace) {
            id replacement = valueOf(operands[2], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (![VKDisplayValue(value) length]) { if (error) *error = @"replace requires a non-empty search string."; return nil; }
            variables[name] = [VKDisplayValue(original) stringByReplacingOccurrencesOfString:VKDisplayValue(value) withString:VKDisplayValue(replacement)];
            continue;
        }
        if (opcode == VKClamp) {
            id maximum = valueOf(operands[2], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (![original isKindOfClass:NSNumber.class] || ![value isKindOfClass:NSNumber.class] || ![maximum isKindOfClass:NSNumber.class]) { if (error) *error = @"Numeric operation requires numbers."; return nil; }
            if ([value doubleValue] > [maximum doubleValue]) { if (error) *error = @"clamp requires minimum not greater than maximum."; return nil; }
            variables[name] = @(fmax([value doubleValue], fmin([original doubleValue], [maximum doubleValue])));
            continue;
        }
        if (opcode == VKEqual || opcode == VKNotEqual) { variables[name] = @((opcode == VKEqual) == [original isEqual:value]); continue; }
        if (![original isKindOfClass:[NSNumber class]] || (value && ![value isKindOfClass:[NSNumber class]])) { if (error) *error = @"Numeric operation requires numbers."; return nil; }
        double left = [original doubleValue], right = [value doubleValue], result = 0;
        switch (opcode) {
            case VKAdd: result = left + right; break;
            case VKSubtract: result = left - right; break;
            case VKMultiply: result = left * right; break;
            case VKDivide: if (right == 0) { if (error) *error = @"Division by zero."; return nil; } result = left / right; break;
            case VKModulo: if (right == 0) { if (error) *error = @"Division by zero."; return nil; } result = fmod(left, right); break;
            case VKPower: result = pow(left, right); break;
            case VKLess: result = left < right; break;
            case VKLessEqual: result = left <= right; break;
            case VKGreater: result = left > right; break;
            case VKGreaterEqual: result = left >= right; break;
            case VKNot: result = !left; break;
            case VKAnd: result = left && right; break;
            case VKOr: result = left || right; break;
            case VKNegate: result = -left; break;
            case VKAbs: result = fabs(left); break;
            case VKRound: result = round(left); break;
            case VKFloor: result = floor(left); break;
            case VKCeil: result = ceil(left); break;
            case VKSqrt: result = sqrt(left); break;
            case VKMin: result = fmin(left, right); break;
            case VKMax: result = fmax(left, right); break;
            case VKSin: result = sin(left); break;
            case VKCos: result = cos(left); break;
            case VKTan: result = tan(left); break;
            case VKAsin: result = asin(left); break;
            case VKAcos: result = acos(left); break;
            case VKAtan: result = atan(left); break;
            case VKLog: result = log(left); break;
            case VKLog10: result = log10(left); break;
            case VKExp: result = exp(left); break;
            case VKSign: result = (left > 0) - (left < 0); break;
            case VKTruncate: result = trunc(left); break;
            default: if (error) *error = @"Invalid instruction."; return nil;
        }
        if (!isfinite(result)) { if (error) *error = @"The result is not a finite number."; return nil; }
        variables[name] = @(result);
    }
    #undef VK_HANDLE_COLLECTION_FAILURE
    return output;
}

+ (NSArray *)runFrameCallback:(NSArray *)callback variables:(NSMutableDictionary *)variables error:(NSString **)error {
    NSMutableDictionary<NSString *, NSNumber *> *labels = [NSMutableDictionary dictionary];
    for (NSUInteger index = 0; index < callback.count; index++) {
        VKOpcode opcode = [callback[index][0] unsignedCharValue];
        if (opcode == VKLabel) {
            NSString *name = callback[index][1][0];
            if (labels[name]) { if (error) *error = [NSString stringWithFormat:@"Duplicate callback label %@.", name]; return nil; }
            labels[name] = @(index);
        }
    }
    NSMutableArray *actions = [NSMutableArray array];
    for (NSUInteger index = 0; index < callback.count; index++) {
        VKOpcode opcode = [callback[index][0] unsignedCharValue];
        NSArray *operands = callback[index][1];
        if (opcode == VKLabel) continue;
        if (opcode == VKJump || opcode == VKIf || opcode == VKUnless) {
            NSString *runtimeError = nil;
            id condition = opcode == VKJump ? @YES : valueOf(operands[0], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            BOOL truth = [condition isKindOfClass:NSNumber.class] ? [condition doubleValue] != 0 :
                ([condition isKindOfClass:NSArray.class] || [condition isKindOfClass:NSDictionary.class])
                    ? [condition count] != 0 : [[condition description] length] != 0;
            BOOL take = opcode == VKJump || (opcode == VKIf ? truth : !truth);
            if (take) {
                NSString *target = operands[opcode == VKJump ? 0 : 1];
                NSNumber *destination = labels[target];
                if (!destination) { if (error) *error = [NSString stringWithFormat:@"Unknown callback label %@.", target]; return nil; }
                index = destination.unsignedIntegerValue;
            }
            continue;
        }
        if (opcode == VKUIMove2D || opcode == VKUIForce2D || opcode == VKUISetVelocity2D ||
            opcode == VKUIMove3D || opcode == VKUIForce3D || opcode == VKUISetVelocity3D || opcode == VKUIRemove3D) {
            BOOL action3D = opcode == VKUIMove3D || opcode == VKUIForce3D || opcode == VKUISetVelocity3D || opcode == VKUIRemove3D;
            NSUInteger operandCount = opcode == VKUIRemove3D ? 1 : action3D ? 4 : 3;
            NSMutableArray *values = [NSMutableArray arrayWithCapacity:operandCount];
            NSString *runtimeError = nil;
            for (NSString *operand in operands) {
                id value = valueOf(operand, variables, &runtimeError);
                if (runtimeError) { if (error) *error = runtimeError; return nil; }
                [values addObject:value];
            }
            BOOL numeric = values.count == operandCount;
            for (NSUInteger valueIndex = 1; numeric && valueIndex < operandCount; valueIndex++) numeric = [values[valueIndex] isKindOfClass:NSNumber.class];
            if (![values[0] isKindOfClass:NSString.class] || ![values[0] length] || !numeric) {
                if (error) *error = action3D ? @"3D callback actions need an object id and three numeric values." : @"2D callback actions need an object id and two numeric values.";
                return nil;
            }
            [actions addObject:@[@(opcode), values]];
            continue;
        }
        NSString *name = operands[0];
        id original = variables[name];
        NSString *runtimeError = nil;
        id value = operands.count > 1 ? valueOf(operands[1], variables, &runtimeError) : nil;
        if (runtimeError) { if (error) *error = runtimeError; return nil; }
        if (opcode >= VKTrack && opcode <= VKTrackReset) {
            if (!VKApplyTracker(opcode, variables, operands[0], value, error)) return nil;
            continue;
        }
        if (opcode == VKText) { variables[name] = [value description]; continue; }
        if (opcode == VKSet) { variables[name] = value; continue; }
        if (!original) { if (error) *error = [NSString stringWithFormat:@"Unknown variable $%@.", name]; return nil; }
        if (opcode == VKClamp) {
            id maximum = valueOf(operands[2], variables, &runtimeError);
            if (runtimeError) { if (error) *error = runtimeError; return nil; }
            if (![original isKindOfClass:NSNumber.class] || ![value isKindOfClass:NSNumber.class] || ![maximum isKindOfClass:NSNumber.class]) { if (error) *error = @"Numeric callback operations require numbers."; return nil; }
            if ([value doubleValue] > [maximum doubleValue]) { if (error) *error = @"clamp requires minimum not greater than maximum."; return nil; }
            variables[name] = @(fmax([value doubleValue], fmin([original doubleValue], [maximum doubleValue])));
            continue;
        }
        if (opcode == VKEqual || opcode == VKNotEqual) { variables[name] = @((opcode == VKEqual) == [original isEqual:value]); continue; }
        if (![original isKindOfClass:NSNumber.class] || (value && ![value isKindOfClass:NSNumber.class])) {
            if (error) *error = @"Numeric callback operations require numbers.";
            return nil;
        }
        double left = [original doubleValue], right = [value doubleValue], result = 0;
        switch (opcode) {
            case VKAdd: result = left + right; break;
            case VKSubtract: result = left - right; break;
            case VKMultiply: result = left * right; break;
            case VKDivide: if (!right) { if (error) *error = @"Division by zero in frame callback."; return nil; } result = left / right; break;
            case VKModulo: if (!right) { if (error) *error = @"Division by zero in frame callback."; return nil; } result = fmod(left, right); break;
            case VKPower: result = pow(left, right); break;
            case VKMin: result = fmin(left, right); break;
            case VKMax: result = fmax(left, right); break;
            case VKLess: result = left < right; break;
            case VKLessEqual: result = left <= right; break;
            case VKGreater: result = left > right; break;
            case VKGreaterEqual: result = left >= right; break;
            case VKNot: result = !left; break;
            case VKAnd: result = left && right; break;
            case VKOr: result = left || right; break;
            case VKNegate: result = -left; break;
            case VKAbs: result = fabs(left); break;
            case VKRound: result = round(left); break;
            case VKFloor: result = floor(left); break;
            case VKCeil: result = ceil(left); break;
            case VKSqrt: result = sqrt(left); break;
            case VKSin: result = sin(left); break;
            case VKCos: result = cos(left); break;
            case VKTan: result = tan(left); break;
            case VKAsin: result = asin(left); break;
            case VKAcos: result = acos(left); break;
            case VKAtan: result = atan(left); break;
            case VKLog: result = log(left); break;
            case VKLog10: result = log10(left); break;
            case VKExp: result = exp(left); break;
            case VKSign: result = (left > 0) - (left < 0); break;
            case VKTruncate: result = trunc(left); break;
            default: if (error) *error = @"Unsupported frame callback instruction."; return nil;
        }
        if (!isfinite(result)) { if (error) *error = @"Frame callback produced a non-finite result."; return nil; }
        variables[name] = @(result);
    }
    return actions;
}
@end