#include <stdlib.h>
#include "cu.h"

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void cu_sb_base64(CuBuilder *b, CuStr bytes)
{
    const unsigned char *p;
    unsigned long group;
    size_t i;
    size_t left;
    char block[256];
    CuStr chunk;

    if (b == NULL || (bytes.ptr == NULL && bytes.len != 0))
        abort();
    p = (const unsigned char *)bytes.ptr;
    /* Each group adds exactly four bytes. Flush whole blocks and handle
     * the padded final group without rounding the input size up. */
    chunk.ptr = block;
    chunk.len = 0;
    i = 0;
    while (i < bytes.len) {
        left = bytes.len - i;
        group = (unsigned long)p[i] << 16;
        if (left > 1)
            group |= (unsigned long)p[i + 1] << 8;
        if (left > 2)
            group |= p[i + 2];
        block[chunk.len++] = alphabet[group >> 18 & 0x3F];
        block[chunk.len++] = alphabet[group >> 12 & 0x3F];
        block[chunk.len++] = left > 1 ? alphabet[group >> 6 & 0x3F] : '=';
        block[chunk.len++] = left > 2 ? alphabet[group & 0x3F] : '=';
        i += left < 3 ? left : 3;
        if (chunk.len == sizeof block || i == bytes.len) {
            cu_sb_str(b, chunk);
            chunk.len = 0;
        }
    }
}

/* Inverse of alphabet for ASCII. Padding is handled separately. */
static const signed char sextet[128] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, -1,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1};

int cu_base64_decode(CuArena *a, CuStr text, CuStr *out)
{
    unsigned char *dst;
    unsigned long group;
    size_t pad;
    size_t n;
    size_t i;
    size_t k;
    int v;
    unsigned char c;

    if (a == NULL || out == NULL || (text.ptr == NULL && text.len != 0))
        abort();
    *out = cu_str_empty();
    if (text.len % 4 != 0)
        return 0;
    if (text.len == 0)
        return 1;
    pad = 0;
    if (text.ptr[text.len - 1] == '=')
        pad = text.ptr[text.len - 2] == '=' ? 2 : 1;
    n = text.len / 4 * 3 - pad;
    dst = (unsigned char *)cu_arena_push_bytes(a, n);
    if (dst == NULL)
        return 0;
    k = 0;
    for (i = 0; i < text.len; i += 4) {
        group = 0;
        for (v = 0; v < 4; v++) {
            /* '=' stands only in the last pad places, and counts as zero. */
            if (i + (size_t)v >= text.len - pad) {
                group <<= 6;
                continue;
            }
            c = (unsigned char)text.ptr[i + (size_t)v];
            if (c >= 128 || sextet[c] < 0)
                return 0;
            group = group << 6 | (unsigned long)sextet[c];
        }
        /* Bits that padding leaves over must be zero, so each byte string
         * has exactly one text. */
        if ((pad == 1 && i + 4 == text.len && (group & 0xFF) != 0) ||
            (pad == 2 && i + 4 == text.len && (group & 0xFFFF) != 0))
            return 0;
        dst[k++] = (unsigned char)(group >> 16 & 0xFF);
        if (k < n)
            dst[k++] = (unsigned char)(group >> 8 & 0xFF);
        if (k < n)
            dst[k++] = (unsigned char)(group & 0xFF);
    }
    *out = cu_str_n((const char *)dst, n);
    return 1;
}
