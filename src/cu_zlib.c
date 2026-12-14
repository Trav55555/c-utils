#include <stdlib.h>
#include "cu.h"

/* Adler-32 sums are kept modulo the largest prime below 2^16. RUN is the
 * most bytes the sums can take before b would pass 32 bits (zlib's NMAX),
 * so they are reduced once per run, not once per byte. */
#define ADLER_MOD 65521UL
#define ADLER_RUN 5552
/* A stored block holds at most this many bytes. */
#define STORED_MAX 65535UL
/* The longest code in any deflate Huffman code. */
#define MAX_BITS 15
/* Output starts with this much room and doubles, up to the caller's cap. */
#define FIRST_ROOM 4096

unsigned long cu_adler32(unsigned long adler, CuStr data)
{
    const unsigned char *p;
    unsigned long a;
    unsigned long b;
    size_t i;
    size_t n;

    if ((data.ptr == NULL && data.len != 0) || adler > 0xFFFFFFFFUL ||
        (adler & 0xFFFF) >= ADLER_MOD || adler >> 16 >= ADLER_MOD)
        abort();
    p = (const unsigned char *)data.ptr;
    a = adler & 0xFFFF;
    b = adler >> 16;
    i = 0;
    while (i < data.len) {
        n = data.len - i;
        if (n > ADLER_RUN)
            n = ADLER_RUN;
        for (; n > 0; n--, i++) {
            a += p[i];
            b += a;
        }
        a %= ADLER_MOD;
        b %= ADLER_MOD;
    }
    return b << 16 | a;
}

void cu_sb_zlib(CuBuilder *b, CuStr data)
{
    size_t at;
    size_t n;

    if (b == NULL || (data.ptr == NULL && data.len != 0))
        abort();
    /* 0x78: deflate with a 32 KiB window. 0x01: no preset dictionary, the
     * "fastest" level, and check bits that make 0x7801 a multiple of 31;
     * zlib writes the same two bytes at level 0. */
    cu_sb_u8(b, 0x78);
    cu_sb_u8(b, 0x01);
    at = 0;
    do {
        n = data.len - at;
        if (n > STORED_MAX)
            n = STORED_MAX;
        /* BFINAL on the last block, BTYPE 00 (stored), then the length and
         * its complement on the byte boundary that follows. */
        cu_sb_u8(b, at + n == data.len ? 1 : 0);
        cu_sb_u16le(b, (unsigned long)n);
        cu_sb_u16le(b, (unsigned long)n ^ 0xFFFF);
        cu_sb_str(b, cu_str_n(data.ptr + at, n));
        at += n;
    } while (at < data.len);
    cu_sb_u32be(b, cu_adler32(1, data));
}

/* The input, read a bit at a time from the low bit of each byte up. Fewer
 * than 8 bits are ever held between reads, so dropping them reaches the
 * next byte boundary. */
typedef struct Bits {
    const unsigned char *p;
    size_t len;
    size_t at; /* next byte to load */
    unsigned long held;
    int n; /* bits in held */
} Bits;

/* The next count (0 to 16) bits as a number, first bit lowest. Returns 0
 * when the input ends first. */
static int take(Bits *s, int count, unsigned long *v)
{
    while (s->n < count) {
        if (s->at == s->len)
            return 0;
        s->held |= (unsigned long)s->p[s->at++] << s->n;
        s->n += 8;
    }
    *v = s->held & ((1UL << count) - 1);
    s->held >>= count;
    s->n -= count;
    return 1;
}

static void to_byte(Bits *s)
{
    s->held = 0;
    s->n = 0;
}

/* A canonical Huffman code: how many codes have each length, and the
 * symbols ordered by code. */
typedef struct Code {
    int count[MAX_BITS + 1];
    int symbol[288];
} Code;

enum { CODE_BAD, CODE_COMPLETE, CODE_INCOMPLETE };

/* Builds the code for n symbols with lengths len[0..n). An over-subscribed
 * set is bad. An incomplete one leaves bit strings that are no code. */
static int build(Code *c, const unsigned char *len, int n)
{
    int offset[MAX_BITS + 1];
    int left;
    int i;

    for (i = 0; i <= MAX_BITS; i++)
        c->count[i] = 0;
    for (i = 0; i < n; i++)
        c->count[len[i]]++;
    left = 1;
    for (i = 1; i <= MAX_BITS; i++) {
        left = left * 2 - c->count[i];
        if (left < 0)
            return CODE_BAD;
    }
    offset[1] = 0;
    for (i = 1; i < MAX_BITS; i++)
        offset[i + 1] = offset[i] + c->count[i];
    for (i = 0; i < n; i++)
        if (len[i] != 0)
            c->symbol[offset[len[i]]++] = i;
    return left == 0 ? CODE_COMPLETE : CODE_INCOMPLETE;
}

/* zlib's rule for the literal/length and distance codes: an incomplete
 * code is accepted only if it has no codes, or one code of one bit. */
static int usable(const Code *c, int n, int kind)
{
    return kind == CODE_COMPLETE ||
           (kind == CODE_INCOMPLETE && c->count[0] + c->count[1] == n);
}

/* Reads one symbol, its code's bits first to last. Fails on a bit string
 * that is no code and when the input ends. */
static int decode(Bits *s, const Code *c, int *sym)
{
    unsigned long bit;
    int code;
    int first;
    int index;
    int len;

    code = 0;
    first = 0;
    index = 0;
    for (len = 1; len <= MAX_BITS; len++) {
        if (!take(s, 1, &bit))
            return 0;
        code |= (int)bit;
        if (code - first < c->count[len]) {
            *sym = c->symbol[index + code - first];
            return 1;
        }
        index += c->count[len];
        first = (first + c->count[len]) * 2;
        code *= 2;
    }
    return 0;
}

/* The output, which is also the window that back-references copy from. */
/** regions: invariant p in a */
typedef struct Out {
    CuArena *a;
    unsigned char *p;
    size_t len;
    size_t cap;
    size_t max;
} Out;

/* Makes room for n more bytes, so that o->p is never NULL after it
 * succeeds, even for none. Fails past the cap or out of memory. */
static int room(Out *o, size_t n)
{
    unsigned char *p;
    size_t want;
    size_t cap;

    if (n > o->max - o->len)
        return 0;
    want = o->len + n;
    if (want <= o->cap && o->p != NULL)
        return 1;
    cap = o->cap < FIRST_ROOM ? FIRST_ROOM : o->cap;
    while (cap < want)
        cap = cap > o->max / 2 ? o->max : cap * 2;
    if (cap > o->max)
        cap = o->max;
    p = (unsigned char *)cu_arena_grow(o->a, o->p, o->cap, cap);
    if (p == NULL)
        return 0;
    o->p = p;
    o->cap = cap;
    return 1;
}

static const unsigned short len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10,  11,  13,
                                            15, 17, 19, 23, 27, 31, 35, 43,  51,  59,
                                            67, 83, 99, 115, 131, 163, 195, 227, 258};
static const unsigned char len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short dist_base[30] = {
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const unsigned char dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                             6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* Decodes one Huffman block's symbols into o, through end of block. */
static int codes(Bits *s, Out *o, const Code *lit, const Code *dist)
{
    unsigned long extra;
    size_t length;
    size_t back;
    int sym;

    for (;;) {
        if (!decode(s, lit, &sym))
            return 0;
        if (sym < 256) {
            if (!room(o, 1))
                return 0;
            o->p[o->len++] = (unsigned char)sym;
            continue;
        }
        if (sym == 256)
            return 1;
        /* Fixed codes have symbols 286 and 287, which mean nothing. */
        sym -= 257;
        if (sym >= 29 || !take(s, len_extra[sym], &extra))
            return 0;
        length = len_base[sym] + (size_t)extra;
        if (!decode(s, dist, &sym) || sym >= 30 || !take(s, dist_extra[sym], &extra))
            return 0;
        back = dist_base[sym] + (size_t)extra;
        if (back > o->len || !room(o, length))
            return 0;
        /* Byte by byte, since the copy may overlap what it writes. */
        for (; length > 0; length--, o->len++)
            o->p[o->len] = o->p[o->len - back];
    }
}

static int stored(Bits *s, Out *o)
{
    size_t n;

    to_byte(s);
    if (s->len - s->at < 4)
        return 0;
    n = (size_t)s->p[s->at] | (size_t)s->p[s->at + 1] << 8;
    if ((s->p[s->at + 2] ^ 0xFF) != s->p[s->at] || (s->p[s->at + 3] ^ 0xFF) != s->p[s->at + 1])
        return 0;
    s->at += 4;
    if (s->len - s->at < n || !room(o, n))
        return 0;
    for (; n > 0; n--)
        o->p[o->len++] = s->p[s->at++];
    return 1;
}

/* The fixed codes, built on a stream's first fixed block and kept for the
 * rest, so a run of tiny fixed blocks costs no more per bit than any other
 * data. */
typedef struct Fixed {
    Code lit;
    Code dist;
    int built;
} Fixed;

static int fixed(Bits *s, Out *o, Fixed *f)
{
    unsigned char len[288];
    int i;

    if (!f->built) {
        for (i = 0; i < 288; i++)
            len[i] = (unsigned char)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
        (void)build(&f->lit, len, 288);
        /* 32 five-bit codes, of which 30 and 31 are never valid distances. */
        for (i = 0; i < 32; i++)
            len[i] = 5;
        (void)build(&f->dist, len, 32);
        f->built = 1;
    }
    return codes(s, o, &f->lit, &f->dist);
}

static int dynamic(Bits *s, Out *o)
{
    static const unsigned char order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                            11, 4,  12, 3, 13, 2, 14, 1, 15};
    unsigned char len[286 + 30];
    unsigned long v;
    Code lencode;
    Code lit;
    Code dist;
    int nlen;
    int ndist;
    int ncode;
    int index;
    int sym;
    int repeat;
    int kind;
    unsigned char fill;

    if (!take(s, 5, &v))
        return 0;
    nlen = (int)v + 257;
    if (!take(s, 5, &v))
        return 0;
    ndist = (int)v + 1;
    if (!take(s, 4, &v))
        return 0;
    ncode = (int)v + 4;
    if (nlen > 286 || ndist > 30)
        return 0;
    for (index = 0; index < 19; index++)
        len[order[index]] = 0;
    for (index = 0; index < ncode; index++) {
        if (!take(s, 3, &v))
            return 0;
        len[order[index]] = (unsigned char)v;
    }
    if (build(&lencode, len, 19) != CODE_COMPLETE)
        return 0;
    index = 0;
    while (index < nlen + ndist) {
        if (!decode(s, &lencode, &sym))
            return 0;
        if (sym < 16) {
            len[index++] = (unsigned char)sym;
            continue;
        }
        /* 16 repeats the previous length 3 to 6 times; 17 and 18 write
         * runs of zeros. A run may cross from one code into the next. */
        if (sym == 16) {
            if (index == 0 || !take(s, 2, &v))
                return 0;
            fill = len[index - 1];
            repeat = 3 + (int)v;
        } else if (sym == 17) {
            if (!take(s, 3, &v))
                return 0;
            fill = 0;
            repeat = 3 + (int)v;
        } else {
            if (!take(s, 7, &v))
                return 0;
            fill = 0;
            repeat = 11 + (int)v;
        }
        if (repeat > nlen + ndist - index)
            return 0;
        for (; repeat > 0; repeat--)
            len[index++] = fill;
    }
    kind = build(&lit, len, nlen);
    if (!usable(&lit, nlen, kind))
        return 0;
    kind = build(&dist, len + nlen, ndist);
    if (!usable(&dist, ndist, kind))
        return 0;
    return codes(s, o, &lit, &dist);
}

/* Inflates deflate blocks from s, through the final one, into o, which
 * starts empty with room for at most max bytes, and leaves s at the next
 * byte boundary. */
static int blocks(Bits *s, Out *o, CuArena *a, size_t max)
{
    unsigned long last;
    unsigned long type;
    Fixed f;
    int ok;

    o->a = a;
    o->p = NULL;
    o->len = 0;
    o->cap = 0;
    o->max = max;
    f.built = 0;
    do {
        if (!take(s, 1, &last) || !take(s, 2, &type))
            return 0;
        if (type == 0)
            ok = stored(s, o);
        else if (type == 1)
            ok = fixed(s, o, &f);
        else if (type == 2)
            ok = dynamic(s, o);
        else
            ok = 0;
        if (!ok)
            return 0;
    } while (!last);
    to_byte(s);
    return 1;
}

/** regions: writes *s view(in) */
static void bits_at(Bits *s, CuStr in, size_t at)
{
    s->p = (const unsigned char *)in.ptr;
    s->len = in.len;
    s->at = at;
    s->held = 0;
    s->n = 0;
}

int cu_zlib_inflate(CuArena *a, CuStr in, size_t max_out, CuStr *out, size_t *used)
{
    unsigned long sum;
    Bits s;
    Out o;

    if (a == NULL || out == NULL || used == NULL || (in.ptr == NULL && in.len != 0))
        abort();
    *out = cu_str_empty();
    bits_at(&s, in, 2);
    /* Deflate, a window of at most 32 KiB, the check bits, and no preset
     * dictionary, which git never uses. */
    if (in.len < 2 || (s.p[0] & 0x0F) != 8 || s.p[0] >> 4 > 7 ||
        ((unsigned long)s.p[0] * 256 + s.p[1]) % 31 != 0 || (s.p[1] & 0x20) != 0)
        return 0;
    if (!blocks(&s, &o, a, max_out) || s.len - s.at < 4)
        return 0;
    sum = (unsigned long)s.p[s.at] << 24 | (unsigned long)s.p[s.at + 1] << 16 |
          (unsigned long)s.p[s.at + 2] << 8 | (unsigned long)s.p[s.at + 3];
    *out = cu_str_n((const char *)o.p, o.len);
    if (cu_adler32(1, *out) != sum) {
        *out = cu_str_empty();
        return 0;
    }
    *used = s.at + 4;
    return 1;
}

/* Reflected CRC-32 remainder for each byte (polynomial 0xEDB88320). */
static const unsigned long crc_byte[256] = {
    0x00000000UL, 0x77073096UL, 0xEE0E612CUL, 0x990951BAUL, 0x076DC419UL, 0x706AF48FUL,
    0xE963A535UL, 0x9E6495A3UL, 0x0EDB8832UL, 0x79DCB8A4UL, 0xE0D5E91EUL, 0x97D2D988UL,
    0x09B64C2BUL, 0x7EB17CBDUL, 0xE7B82D07UL, 0x90BF1D91UL, 0x1DB71064UL, 0x6AB020F2UL,
    0xF3B97148UL, 0x84BE41DEUL, 0x1ADAD47DUL, 0x6DDDE4EBUL, 0xF4D4B551UL, 0x83D385C7UL,
    0x136C9856UL, 0x646BA8C0UL, 0xFD62F97AUL, 0x8A65C9ECUL, 0x14015C4FUL, 0x63066CD9UL,
    0xFA0F3D63UL, 0x8D080DF5UL, 0x3B6E20C8UL, 0x4C69105EUL, 0xD56041E4UL, 0xA2677172UL,
    0x3C03E4D1UL, 0x4B04D447UL, 0xD20D85FDUL, 0xA50AB56BUL, 0x35B5A8FAUL, 0x42B2986CUL,
    0xDBBBC9D6UL, 0xACBCF940UL, 0x32D86CE3UL, 0x45DF5C75UL, 0xDCD60DCFUL, 0xABD13D59UL,
    0x26D930ACUL, 0x51DE003AUL, 0xC8D75180UL, 0xBFD06116UL, 0x21B4F4B5UL, 0x56B3C423UL,
    0xCFBA9599UL, 0xB8BDA50FUL, 0x2802B89EUL, 0x5F058808UL, 0xC60CD9B2UL, 0xB10BE924UL,
    0x2F6F7C87UL, 0x58684C11UL, 0xC1611DABUL, 0xB6662D3DUL, 0x76DC4190UL, 0x01DB7106UL,
    0x98D220BCUL, 0xEFD5102AUL, 0x71B18589UL, 0x06B6B51FUL, 0x9FBFE4A5UL, 0xE8B8D433UL,
    0x7807C9A2UL, 0x0F00F934UL, 0x9609A88EUL, 0xE10E9818UL, 0x7F6A0DBBUL, 0x086D3D2DUL,
    0x91646C97UL, 0xE6635C01UL, 0x6B6B51F4UL, 0x1C6C6162UL, 0x856530D8UL, 0xF262004EUL,
    0x6C0695EDUL, 0x1B01A57BUL, 0x8208F4C1UL, 0xF50FC457UL, 0x65B0D9C6UL, 0x12B7E950UL,
    0x8BBEB8EAUL, 0xFCB9887CUL, 0x62DD1DDFUL, 0x15DA2D49UL, 0x8CD37CF3UL, 0xFBD44C65UL,
    0x4DB26158UL, 0x3AB551CEUL, 0xA3BC0074UL, 0xD4BB30E2UL, 0x4ADFA541UL, 0x3DD895D7UL,
    0xA4D1C46DUL, 0xD3D6F4FBUL, 0x4369E96AUL, 0x346ED9FCUL, 0xAD678846UL, 0xDA60B8D0UL,
    0x44042D73UL, 0x33031DE5UL, 0xAA0A4C5FUL, 0xDD0D7CC9UL, 0x5005713CUL, 0x270241AAUL,
    0xBE0B1010UL, 0xC90C2086UL, 0x5768B525UL, 0x206F85B3UL, 0xB966D409UL, 0xCE61E49FUL,
    0x5EDEF90EUL, 0x29D9C998UL, 0xB0D09822UL, 0xC7D7A8B4UL, 0x59B33D17UL, 0x2EB40D81UL,
    0xB7BD5C3BUL, 0xC0BA6CADUL, 0xEDB88320UL, 0x9ABFB3B6UL, 0x03B6E20CUL, 0x74B1D29AUL,
    0xEAD54739UL, 0x9DD277AFUL, 0x04DB2615UL, 0x73DC1683UL, 0xE3630B12UL, 0x94643B84UL,
    0x0D6D6A3EUL, 0x7A6A5AA8UL, 0xE40ECF0BUL, 0x9309FF9DUL, 0x0A00AE27UL, 0x7D079EB1UL,
    0xF00F9344UL, 0x8708A3D2UL, 0x1E01F268UL, 0x6906C2FEUL, 0xF762575DUL, 0x806567CBUL,
    0x196C3671UL, 0x6E6B06E7UL, 0xFED41B76UL, 0x89D32BE0UL, 0x10DA7A5AUL, 0x67DD4ACCUL,
    0xF9B9DF6FUL, 0x8EBEEFF9UL, 0x17B7BE43UL, 0x60B08ED5UL, 0xD6D6A3E8UL, 0xA1D1937EUL,
    0x38D8C2C4UL, 0x4FDFF252UL, 0xD1BB67F1UL, 0xA6BC5767UL, 0x3FB506DDUL, 0x48B2364BUL,
    0xD80D2BDAUL, 0xAF0A1B4CUL, 0x36034AF6UL, 0x41047A60UL, 0xDF60EFC3UL, 0xA867DF55UL,
    0x316E8EEFUL, 0x4669BE79UL, 0xCB61B38CUL, 0xBC66831AUL, 0x256FD2A0UL, 0x5268E236UL,
    0xCC0C7795UL, 0xBB0B4703UL, 0x220216B9UL, 0x5505262FUL, 0xC5BA3BBEUL, 0xB2BD0B28UL,
    0x2BB45A92UL, 0x5CB36A04UL, 0xC2D7FFA7UL, 0xB5D0CF31UL, 0x2CD99E8BUL, 0x5BDEAE1DUL,
    0x9B64C2B0UL, 0xEC63F226UL, 0x756AA39CUL, 0x026D930AUL, 0x9C0906A9UL, 0xEB0E363FUL,
    0x72076785UL, 0x05005713UL, 0x95BF4A82UL, 0xE2B87A14UL, 0x7BB12BAEUL, 0x0CB61B38UL,
    0x92D28E9BUL, 0xE5D5BE0DUL, 0x7CDCEFB7UL, 0x0BDBDF21UL, 0x86D3D2D4UL, 0xF1D4E242UL,
    0x68DDB3F8UL, 0x1FDA836EUL, 0x81BE16CDUL, 0xF6B9265BUL, 0x6FB077E1UL, 0x18B74777UL,
    0x88085AE6UL, 0xFF0F6A70UL, 0x66063BCAUL, 0x11010B5CUL, 0x8F659EFFUL, 0xF862AE69UL,
    0x616BFFD3UL, 0x166CCF45UL, 0xA00AE278UL, 0xD70DD2EEUL, 0x4E048354UL, 0x3903B3C2UL,
    0xA7672661UL, 0xD06016F7UL, 0x4969474DUL, 0x3E6E77DBUL, 0xAED16A4AUL, 0xD9D65ADCUL,
    0x40DF0B66UL, 0x37D83BF0UL, 0xA9BCAE53UL, 0xDEBB9EC5UL, 0x47B2CF7FUL, 0x30B5FFE9UL,
    0xBDBDF21CUL, 0xCABAC28AUL, 0x53B39330UL, 0x24B4A3A6UL, 0xBAD03605UL, 0xCDD70693UL,
    0x54DE5729UL, 0x23D967BFUL, 0xB3667A2EUL, 0xC4614AB8UL, 0x5D681B02UL, 0x2A6F2B94UL,
    0xB40BBE37UL, 0xC30C8EA1UL, 0x5A05DF1BUL, 0x2D02EF8DUL};

unsigned long cu_crc32(unsigned long crc, CuStr data)
{
    const unsigned char *p;
    size_t i;

    if ((data.ptr == NULL && data.len != 0) || crc > 0xFFFFFFFFUL)
        abort();
    p = (const unsigned char *)data.ptr;
    crc ^= 0xFFFFFFFFUL;
    for (i = 0; i < data.len; i++) {
        crc ^= p[i];
        crc = (crc >> 8) ^ crc_byte[crc & 255];
    }
    return crc ^ 0xFFFFFFFFUL;
}

static unsigned long le32(const unsigned char *p)
{
    return (unsigned long)p[0] | (unsigned long)p[1] << 8 | (unsigned long)p[2] << 16 |
           (unsigned long)p[3] << 24;
}

/* Moves *at past the NUL that ends a string field, or returns 0. */
static int skip_string(CuStr in, size_t *at)
{
    while (*at < in.len && in.ptr[*at] != '\0')
        ++*at;
    if (*at == in.len)
        return 0;
    ++*at;
    return 1;
}

int cu_gzip_inflate(CuArena *a, CuStr in, size_t max_out, CuStr *out, size_t *used)
{
    const unsigned char *p;
    unsigned long flags;
    size_t at;
    size_t n;
    Bits s;
    Out o;

    if (a == NULL || out == NULL || used == NULL || (in.ptr == NULL && in.len != 0))
        abort();
    *out = cu_str_empty();
    p = (const unsigned char *)in.ptr;
    /* The magic bytes, deflate, and no reserved flags; the time, extra
     * flags and system byte that follow are not read. */
    if (in.len < 10 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8 || (p[3] & 0xE0) != 0)
        return 0;
    flags = p[3];
    at = 10;
    if ((flags & 4) != 0) {
        if (in.len - at < 2)
            return 0;
        n = (size_t)p[at] | (size_t)p[at + 1] << 8;
        at += 2;
        if (in.len - at < n)
            return 0;
        at += n;
    }
    if ((flags & 8) != 0 && !skip_string(in, &at))
        return 0;
    if ((flags & 16) != 0 && !skip_string(in, &at))
        return 0;
    if ((flags & 2) != 0) {
        if (in.len - at < 2 ||
            (cu_crc32(0, cu_str_prefix(in, at)) & 0xFFFF) != ((unsigned long)p[at] | (unsigned long)p[at + 1] << 8))
            return 0;
        at += 2;
    }
    bits_at(&s, in, at);
    if (!blocks(&s, &o, a, max_out) || s.len - s.at < 8)
        return 0;
    *out = cu_str_n((const char *)o.p, o.len);
    if (cu_crc32(0, *out) != le32(s.p + s.at) ||
        ((unsigned long)o.len & 0xFFFFFFFFUL) != le32(s.p + s.at + 4)) {
        *out = cu_str_empty();
        return 0;
    }
    *used = s.at + 8;
    return 1;
}
