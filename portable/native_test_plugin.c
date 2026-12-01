#include "vknative_abi.h"
#include "cJSON.h"

#include <stdio.h>
#include <string.h>

static void set_error(char *error, size_t capacity, const char *message) {
    if (capacity) snprintf(error, capacity, "%s", message);
}

int vektkove_call(const char *function_name, const char *arguments_json,
        char *result_json, size_t result_capacity, char *error, size_t error_capacity) {
    cJSON *arguments = cJSON_Parse(arguments_json);
    if (!arguments || !cJSON_IsArray(arguments)) {
        cJSON_Delete(arguments);
        set_error(error, error_capacity, "arguments must be a JSON array");
        return 1;
    }
    if (!strcmp(function_name, "bad_json")) {
        cJSON_Delete(arguments);
        if (result_capacity < sizeof("{bad")) {
            set_error(error, error_capacity, "result buffer is too small");
            return 1;
        }
        memcpy(result_json, "{bad", sizeof("{bad"));
        return 0;
    }
    cJSON *result = NULL;
    if (!strcmp(function_name, "sum")) {
        cJSON *left = cJSON_GetArrayItem(arguments, 0);
        cJSON *right = cJSON_GetArrayItem(arguments, 1);
        if (cJSON_GetArraySize(arguments) != 2 || !cJSON_IsNumber(left) || !cJSON_IsNumber(right)) {
            set_error(error, error_capacity, "sum expects two numbers");
            cJSON_Delete(arguments);
            return 1;
        }
        result = cJSON_CreateNumber(left->valuedouble + right->valuedouble);
    } else if (!strcmp(function_name, "echo")) {
        if (cJSON_GetArraySize(arguments) != 1) {
            set_error(error, error_capacity, "echo expects one value");
            cJSON_Delete(arguments);
            return 1;
        }
        result = cJSON_Duplicate(cJSON_GetArrayItem(arguments, 0), 1);
    } else if (!strcmp(function_name, "fail")) {
        set_error(error, error_capacity, "fixture requested failure");
        cJSON_Delete(arguments);
        return 1;
    } else {
        set_error(error, error_capacity, "unknown fixture function");
        cJSON_Delete(arguments);
        return 1;
    }
    cJSON_Delete(arguments);
    char *encoded = result ? cJSON_PrintUnformatted(result) : NULL;
    cJSON_Delete(result);
    if (!encoded) {
        set_error(error, error_capacity, "could not encode fixture result");
        return 1;
    }
    size_t length = strlen(encoded);
    if (length + 1 > result_capacity) {
        cJSON_free(encoded);
        set_error(error, error_capacity, "result buffer is too small");
        return 1;
    }
    memcpy(result_json, encoded, length + 1);
    cJSON_free(encoded);
    return 0;
}
