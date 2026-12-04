#if defined(__APPLE__) && defined(__clang__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
#define VEKTKOVE_CJSON_THREAD_LOCAL
#include "../third_party/cjson/cJSON.c"
#include "vkcompat.h"