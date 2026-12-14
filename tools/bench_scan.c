/* Deterministic fixtures for paired process timing. Each run consumes
 * all results and emits the last result for comparison across builds. */
#include "cu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    char data[4096];
    unsigned char digest[32];
    unsigned long total;
    unsigned long i;
    CuArena arena;
    CuTemp scope;
    CuJson v;
    CuJsonError err;
    CuStr text;
    CuStr needle;
    size_t at;
    size_t j;
    int sha1;

    if (argc != 2)
        return 2;
    for (j = 0; j < sizeof data; j++)
        data[j] = (char)('a' + j % 23);
    text = cu_str_n(data, sizeof data);
    total = 0;
    if (strncmp(argv[1], "json", 4) == 0) {
        data[0] = data[sizeof data - 1] = '"';
        if (strcmp(argv[1], "json-mixed") == 0)
            text = CU_LIT("\"one\\nlog \\u20ac \303\251 repeated text and \\\"quotes\\\"\"");
        else if (strcmp(argv[1], "json-empty") == 0)
            text = CU_LIT("\"\"");
        else if (strcmp(argv[1], "json-key") == 0)
            text = CU_LIT("\"timestamp\"");
        else if (strcmp(argv[1], "json") != 0)
            return 2;
        cu_arena_init(&arena);
        for (i = 0; i < (text.len < 64 ? 200000UL : 2048UL); i++) {
            scope = cu_temp_begin(&arena);
            if (!cu_json_parse(&arena, text, &v, &err) || v.kind != CU_JSON_STRING)
                abort();
            total += (unsigned long)v.text.len;
            if (i == 0 && v.text.len != 0 && fwrite(v.text.ptr, 1, v.text.len, stdout) != v.text.len)
                abort();
            cu_temp_end(scope);
        }
        cu_arena_release(&arena);
    } else if (strncmp(argv[1], "find", 4) == 0) {
        if (strcmp(argv[1], "find-byte") == 0)
            needle = CU_LIT("c");
        else if (strcmp(argv[1], "find-pair") == 0)
            needle = CU_LIT("az");
        else if (strcmp(argv[1], "find-miss") == 0)
            needle = CU_LIT("xyz");
        else if (strcmp(argv[1], "find") == 0)
            needle = CU_LIT("abcdz");
        else
            return 2;
        for (i = 0; i < (needle.len == 1 ? 2000000UL : 30000UL); i++) {
            at = text.len;
            total += cu_str_find(text, needle, &at) ? (unsigned long)at : 1UL;
        }
    } else if (strcmp(argv[1], "crc") == 0) {
        for (i = 0; i < 4096; i++)
            total = cu_crc32(total, text);
    } else {
        sha1 = strcmp(argv[1], "sha1") == 0;
        if (!sha1 && strcmp(argv[1], "sha256") != 0)
            return 2;
        for (i = 0; i < 2048; i++) {
            if (sha1)
                cu_sha1(text, digest);
            else
                cu_sha256(text, digest);
            total += digest[0];
        }
        for (j = 0; j < (sha1 ? 20U : 32U); j++)
            printf("%02x", (unsigned)digest[j]);
    }
    printf(" %lu\n", total);
    return 0;
}
