#ifndef VKBLOCKS_H
#define VKBLOCKS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

/*
 * Vektkove 2.2 structured syntax. Rewrites block control flow (if/elif/else,
 * while, for, try/catch, break, continue), several statements per line
 * separated by ';', assignments and expressions into flat 2.1 instructions.
 * map[i] is the 1-based source line of output line i. Programs that use none
 * of the new syntax come back unchanged apart from dropped comments/blank lines.
 */
int vk_blocks_desugar(const char *source, size_t length, char **output, size_t *output_length,
        size_t **line_map, size_t *line_count, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
