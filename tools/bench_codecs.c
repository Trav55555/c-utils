/* Run once with an argument to compare the actual output before timing.
 * Timings include a fresh writer and arena scope for each operation. */
#include "cu.h"
#include <stdlib.h>
#include <time.h>

enum operation { JSON, ENCODE, DECODE, CRC };
static volatile unsigned long sink;

static void measure(const char *label, enum operation op, CuStr s, int check)
{
    CuArena a;
    CuTemp t;
    CuJsonOut o;
    CuBuilder b;
    CuStr out;
    size_t i, count;
    unsigned long sum;
    clock_t start;

    count = check ? 1 : 2097152UL / s.len;
    cu_arena_init(&a);
    start = clock();
    for (i = 0; i < count; i++) {
        if (op == CRC) {
            sum = cu_crc32(0, s);
            sink = sum;
            if (check)
                printf("%s %lu\n", label, sum);
            continue;
        }
        t = cu_temp_begin(&a);
        if (op == JSON) {
            cu_json_out_init(&o, &a);
            cu_json_string(&o, s);
            if (!cu_json_out_finish(&o, &out))
                abort();
        } else if (op == ENCODE) {
            cu_sb_init(&b, &a);
            cu_sb_base64(&b, s);
            if (!cu_sb_finish(&b, &out))
                abort();
        } else if (!cu_base64_decode(&a, s, &out)) {
            abort();
        }
        sink = (unsigned long)out.len;
        if (check) {
            printf("%s %lu\n", label, (unsigned long)out.len);
            if (fwrite(out.ptr, 1, out.len, stdout) != out.len)
                abort();
        }
        cu_temp_end(t);
    }
    if (!check)
        printf("%s %.5f\n", label, 1e9 * (clock() - start) / CLOCKS_PER_SEC / (count * s.len));
    cu_arena_release(&a);
}

int main(int argc, char **argv)
{
    char text[4096];
    size_t i;
    int check;
    CuArena a;
    CuBuilder b;
    CuStr encoded;

    (void)argv;
    check = argc > 1;
    memset(text, 'a', sizeof text);
    measure("ascii8", JSON, cu_str_n(text, 8), check);
    measure("ascii64", JSON, cu_str_n(text, 64), check);
    measure("ascii4096", JSON, cu_str_n(text, sizeof text), check);
    measure("log", JSON, CU_LIT("GET /search?q=dogs HTTP/1.1 200 1178 bytes \"Montr\xc3\xa9" "al\"\n"), check);
    for (i = 31; i < sizeof text; i += 32)
        text[i] = '\n';
    measure("sparse", JSON, cu_str_n(text, sizeof text), check);
    for (i = 0; i < sizeof text; i += 2) {
        text[i] = (char)0xc3;
        text[i + 1] = (char)0xa9;
    }
    measure("utf8", JSON, cu_str_n(text, sizeof text), check);
    memset(text, '\n', sizeof text);
    measure("escapes", JSON, cu_str_n(text, sizeof text), check);
    for (i = 0; i < sizeof text; i++)
        text[i] = (char)((i * 73 + i / 13) % 256);
    cu_arena_init(&a);
    cu_sb_init(&b, &a);
    cu_sb_base64(&b, cu_str_n(text, sizeof text));
    if (!cu_sb_finish(&b, &encoded))
        abort();
    measure("encode8", ENCODE, cu_str_n(text, 8), check);
    measure("encode4096", ENCODE, cu_str_n(text, sizeof text), check);
    measure("decode12", DECODE, cu_str_prefix(encoded, 12), check);
    measure("decode5464", DECODE, encoded, check);
    measure("crc8", CRC, cu_str_n(text, 8), check);
    measure("crc4096", CRC, cu_str_n(text, sizeof text), check);
    cu_arena_release(&a);
    return fflush(stdout) == 0 ? 0 : 1;
}
