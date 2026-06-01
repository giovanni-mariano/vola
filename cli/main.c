/*
 * SPDX-FileCopyrightText: 2026 Giovanni MARIANO
 *
 * SPDX-License-Identifier: MPL-2.0
 */

/*
 * Vola — CLI driver: REPL + file execution
 */
#include "vola.h"
#include "vola_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VOLA_VERSION "0.2.0"
#ifndef VOLA_CLI_NAME
#define VOLA_CLI_NAME "vola"
#endif

static void repl(VolaState *S) {
    char line[4096];
    printf("%s %s - type 'exit' to quit\n", VOLA_CLI_NAME, VOLA_VERSION);
    for (;;) {
        printf(">> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;

        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n') line[len - 1] = '\0';

        if (strcmp(line, "exit") == 0 || strcmp(line, "quit") == 0) break;
        if (line[0] == '\0') continue;

        if (vola_exec(S, line) != 0) {
            const char *err = vola_get_error(S);
            if (err) fprintf(stderr, "error: %s\n", err);
        }
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)) {
        printf("%s %s\n", VOLA_CLI_NAME, VOLA_VERSION);
        return 0;
    }

    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("Usage: %s [options] [script]\n", VOLA_CLI_NAME);
        printf("       %s                    (interactive REPL)\n", VOLA_CLI_NAME);
        printf("       %s script.vola         (run script)\n", VOLA_CLI_NAME);
        printf("       %s --disasm script    (show bytecode)\n", VOLA_CLI_NAME);
        printf("       %s --precompile script (warm the @jit cache, no load)\n", VOLA_CLI_NAME);
        printf("       %s --version          (print version)\n", VOLA_CLI_NAME);
        return 0;
    }

    /* --disasm flag: compile and show bytecode without executing */
    int disasm = 0;
    int precompile = 0;
    int file_arg = 1;
    if (argc > 2 && strcmp(argv[1], "--disasm") == 0) {
        disasm = 1;
        file_arg = 2;
    } else if (argc > 2 && strcmp(argv[1], "--precompile") == 0) {
        precompile = 1;
        file_arg = 2;
    }

    VolaState *S = vola_create(NULL);

    if (argc > file_arg || disasm) {
        if (disasm) {
            /* Read file, parse, compile, disassemble */
            FILE *f = fopen(argv[file_arg], "rb");
            if (!f) { fprintf(stderr, "%s: cannot open '%s'\n", VOLA_CLI_NAME, argv[file_arg]); vola_destroy(S); return 1; }
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            char *buf = malloc(sz + 1);
            size_t nr = fread(buf, 1, sz, f); buf[nr] = '\0'; fclose(f);

            vola_arena_free(&S->arena); vola_arena_init(&S->arena, S);
            VolaNode *ast = vola_parse(S, buf);
            if (!ast || vola_get_error(S)) {
                fprintf(stderr, "%s: %s\n", VOLA_CLI_NAME, vola_get_error(S));
                free(buf); vola_destroy(S); return 1;
            }
            VolaChunk *chunk = vola_compile(S, ast, buf);
            if (!chunk || vola_get_error(S)) {
                fprintf(stderr, "%s: %s\n", VOLA_CLI_NAME, vola_get_error(S));
                free(buf); vola_destroy(S); return 1;
            }
            extern VolaState *disasm_state;
            disasm_state = S;
            vola_chunk_disasm(chunk, argv[file_arg]);
            vola_chunk_free(chunk);
            free(buf);
        } else {
            /* Normal execution */
            if (vola_exec_file(S, argv[file_arg]) != 0) {
                const char *err = vola_get_error(S);
                if (err) fprintf(stderr, "%s: %s\n", VOLA_CLI_NAME, err);
                vola_destroy(S);
                return 1;
            }
            if (precompile) {
                if (vola_jit_precompile(S) != 0) {
                    const char *err = vola_get_error(S);
                    if (err) fprintf(stderr, "%s: %s\n", VOLA_CLI_NAME, err);
                    vola_destroy(S);
                    return 1;
                }
                printf("%s: precompiled %d @jit kernel(s) into the cache\n", VOLA_CLI_NAME, S->jit_count);
            } else if (vola_compile_jit(S) != 0) {
                const char *err = vola_get_error(S);
                if (err) fprintf(stderr, "%s: %s\n", VOLA_CLI_NAME, err);
                vola_destroy(S);
                return 1;
            }
        }
    } else {
        repl(S);
    }

    vola_destroy(S);
    return 0;
}
