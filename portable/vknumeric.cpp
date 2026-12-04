#include "vknumeric.h"
#include "vkopcodes.h"

#include <cmath>

VkNumericStatus vk_numeric_eval(int opcode, double left, double right, double *result) {
    double answer;
    switch (opcode) {
        case OP_ADD: answer = left + right; break;
        case OP_SUB: answer = left - right; break;
        case OP_MUL: answer = left * right; break;
        case OP_DIV: if (right == 0) return VK_NUMERIC_DIVISION_BY_ZERO; answer = left / right; break;
        case OP_MOD: if (right == 0) return VK_NUMERIC_DIVISION_BY_ZERO; answer = std::fmod(left, right); break;
        case OP_POW: answer = std::pow(left, right); break;
        case OP_LT: answer = left < right; break;
        case OP_LE: answer = left <= right; break;
        case OP_GT: answer = left > right; break;
        case OP_GE: answer = left >= right; break;
        case OP_NOT: answer = !left; break;
        case OP_AND: answer = left && right; break;
        case OP_OR: answer = left || right; break;
        case OP_NEG: answer = -left; break;
        case OP_ABS: answer = std::fabs(left); break;
        case OP_ROUND: answer = std::round(left); break;
        case OP_FLOOR: answer = std::floor(left); break;
        case OP_CEIL: answer = std::ceil(left); break;
        case OP_SQRT: answer = std::sqrt(left); break;
        case OP_MIN: answer = std::fmin(left, right); break;
        case OP_MAX: answer = std::fmax(left, right); break;
        case OP_SIN: answer = std::sin(left); break;
        case OP_COS: answer = std::cos(left); break;
        case OP_TAN: answer = std::tan(left); break;
        case OP_ASIN: answer = std::asin(left); break;
        case OP_ACOS: answer = std::acos(left); break;
        case OP_ATAN: answer = std::atan(left); break;
        case OP_LOG: answer = std::log(left); break;
        case OP_LOG10: answer = std::log10(left); break;
        case OP_EXP: answer = std::exp(left); break;
        case OP_SIGN: answer = (left > 0) - (left < 0); break;
        case OP_TRUNC: answer = std::trunc(left); break;
        default: return VK_NUMERIC_INVALID_OPCODE;
    }
    if (!std::isfinite(answer)) return VK_NUMERIC_NONFINITE;
    *result = answer;
    return VK_NUMERIC_OK;
}
