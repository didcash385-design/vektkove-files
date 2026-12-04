#include "vkcore.h"
#include "vkopcodes.h"

#include <stdint.h>
#include <stdio.h>
#include <new>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct VkCoreProgram {
    std::vector<size_t> scope_depths;
    std::vector<size_t> try_depths;
    std::vector<size_t> targets;
    std::vector<size_t> function_owners;
    std::vector<int> opcodes;
};

VkCoreProgram *vk_core_prepare(const VkInstruction *instructions, size_t count,
        char *error, size_t error_size) {
    if (error_size) error[0] = '\0';
    try {
        std::unordered_map<std::string, size_t> labels;
        std::unordered_map<std::string, size_t> functions;
        std::vector<size_t> scope_ids(count), try_ids(count), try_parents(count + 1);
        std::vector<size_t> scopes(1, 0), tries(1, 0);
        std::unique_ptr<VkCoreProgram> program(new VkCoreProgram);
        program->scope_depths.resize(count);
        program->try_depths.resize(count);
        program->targets.assign(count, SIZE_MAX);
        program->function_owners.assign(count, SIZE_MAX);
        program->opcodes.resize(count);
        size_t scope = 0, try_depth = 0;
        std::vector<size_t> function_stack;
        for (size_t i = 0; i < count; i++) {
            int op = instructions[i].opcode;
            program->opcodes[i] = op;
            program->scope_depths[i] = scope;
            program->try_depths[i] = try_depth;
            scope_ids[i] = scopes.back();
            try_ids[i] = tries.back();
            if (op == OP_FUNCTION) {
                if (function_stack.empty()) {
                    program->function_owners[i] = SIZE_MAX;
                    functions.emplace(instructions[i].operands[0], i);
                } else {
                    program->function_owners[i] = function_stack.back();
                }
                function_stack.push_back(i);
            } else if (op == OP_ENDFUNCTION) {
                if (!function_stack.empty()) {
                    program->function_owners[i] = function_stack.back();
                    program->targets[function_stack.back()] = i;
                    function_stack.pop_back();
                }
            } else {
                program->function_owners[i] = function_stack.empty() ? SIZE_MAX : function_stack.back();
            }
            if (op == OP_LABEL && !labels.emplace(instructions[i].operands[0], i).second) {
                snprintf(error, error_size, "Duplicate label.");
                return NULL;
            }
            if (op == OP_ENDTRY && !try_depth) {
                snprintf(error, error_size, "end_try has no matching try.");
                return NULL;
            }
            if (op == OP_ENDSCOPE && !scope) {
                snprintf(error, error_size, "end_scope has no matching scope.");
                return NULL;
            }
            if (op == OP_SCOPE) { scope++; scopes.push_back(i + 1); }
            if (op == OP_ENDSCOPE) { scope--; scopes.pop_back(); }
            if (op == OP_TRY) {
                try_parents[i + 1] = tries.back();
                try_depth++;
                tries.push_back(i + 1);
            }
            if (op == OP_ENDTRY) { try_depth--; tries.pop_back(); }
        }
        if (scope || try_depth) {
            snprintf(error, error_size, "%s", scope ? "scope is missing end_scope." : "try is missing end_try.");
            return NULL;
        }
        for (size_t i = 0; i < count; i++) {
            int op = instructions[i].opcode;
            if ((op == OP_FUNCTION || op == OP_ENDFUNCTION) && program->scope_depths[i]) {
                snprintf(error, error_size, "Functions must begin and end outside scopes.");
                return NULL;
            }
            if (op == OP_CALL || op == OP_CLOSURE || op == OP_TASKSTART) {
                const char *name = instructions[i].operands[1];
                if (name[0] == '$') name++;
                auto called = functions.find(name);
                if (called != functions.end()) program->targets[i] = called->second;
                continue;
            }
            if (op != OP_JUMP && op != OP_LEAVE && op != OP_IF && op != OP_UNLESS &&
                    op != OP_UIONCLICK && op != OP_TRY) continue;
            const char *name = instructions[i].operands[
                    op == OP_JUMP || op == OP_LEAVE || op == OP_TRY ? 0 : 1];
            auto label = labels.find(name);
            if (label == labels.end()) {
                if (op == OP_TRY) {
                    snprintf(error, error_size, "Unknown try catch label %s.", name);
                    return NULL;
                }
                continue;
            }
            size_t target = label->second;
            program->targets[i] = target;
            size_t target_try = try_ids[i];
            if (op == OP_LEAVE && program->try_depths[target] <= program->try_depths[i]) {
                for (size_t depth = program->try_depths[i]; depth > program->try_depths[target]; depth--)
                    target_try = try_parents[target_try];
            }
            if ((op == OP_UIONCLICK && program->scope_depths[target] != 0) ||
                    (op != OP_UIONCLICK && program->scope_depths[target] != program->scope_depths[i]) ||
                    (op != OP_UIONCLICK && scope_ids[target] != scope_ids[i]) ||
                    (op == OP_LEAVE ? program->try_depths[target] > program->try_depths[i] :
                                      program->try_depths[target] != program->try_depths[i]) ||
                    target_try != try_ids[target] ||
                    program->function_owners[i] != program->function_owners[target]) {
                snprintf(error, error_size, "Control-flow target crosses a scope boundary or try block.");
                return NULL;
            }
        }
        return program.release();
    } catch (const std::bad_alloc &) {
        snprintf(error, error_size, "Out of memory.");
        return NULL;
    }
}

void vk_core_destroy(VkCoreProgram *program) { delete program; }
size_t vk_core_scope_depth(const VkCoreProgram *program, size_t index) { return program->scope_depths[index]; }
size_t vk_core_function_owner(const VkCoreProgram *program, size_t index) { return program->function_owners[index]; }
size_t vk_core_target(const VkCoreProgram *program, size_t index) { return program->targets[index]; }

int vk_core_branch(const VkCoreProgram *program, size_t index, int truth,
        size_t *destination, size_t *exited_tries) {
    size_t target = program->targets[index];
    if (target == SIZE_MAX) return -1;
    int op = program->opcodes[index];
    int take = op == OP_JUMP || op == OP_LEAVE || (op == OP_IF ? truth : !truth);
    *destination = target;
    *exited_tries = take && op == OP_LEAVE ? program->try_depths[index] - program->try_depths[target] : 0;
    return take ? 1 : 0;
}
