/* -----------------------------------------------------------------------------
 * File       : sgpu_math_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-01
 * Description: Test of the fast 64-bit arithmetic of libsgpu (sgpu_xf.c): the square root (sgpu_xf_isqrt64), the
 *              division (sgpu_xf_udiv64) and sgpu_xf_muldiv. They use the double unit (the A9 has no integer divide),
 *              and must give the same value as the bit by bit reference and a 128-bit division (host only, __int128).
 * -------------------------------------------------------------------------- */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "sgpu_xf.h"

static uint64_t rs = 88172645463325252ull;

static uint64_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return rs;
}

typedef unsigned __int128 u128;

static int64_t ref_muldiv(int64_t a, int64_t b, int64_t c)
{
    if (!c || !a || !b)
        return 0;
    int neg = ((a < 0) != (b < 0)) != (c < 0);
    u128 ua = a < 0 ? -(u128)a : (u128)a, ub = b < 0 ? -(u128)b : (u128)b, cu = c < 0 ? -(u128)c : (u128)c;
    u128 p = ua * ub, q = p / cu, r = p % cu;
    if (r >= cu - r)
        q++;
    if (q > (u128)INT64_MAX)
        return neg ? INT64_MIN : INT64_MAX;
    return neg ? -(int64_t)q : (int64_t)q;
}

int main(int argc, char **argv)
{
    long n = argc > 1 ? atol(argv[1]) : 2000000, bad = 0;
    for (long i = 0; i < n; i++) {
        uint64_t v = rnd() >> (rnd() % 64);
        if (i % 7 == 0) {
            uint64_t s = rnd() % 4294967296u;
            v = s * s + (rnd() % 3) - 1;   /* around exact squares */
        }
        if (i % 11 == 0)
            v = ~0ull - (rnd() % 5);
        if (sgpu_xf_isqrt64(v) != sgpu_xf_isqrt64_ref(v) && bad++ < 5)
            printf("isqrt64 %llu\n", (unsigned long long)v);
    }
    for (long i = 0; i < n; i++) {
        uint64_t d = rnd() >> (1 + rnd() % 63), p = rnd() >> (1 + rnd() % 63), r;
        if (i % 4 == 0)
            p = (uint64_t)1 << 56;
        if (i % 9 == 0)
            p = ((rnd() >> 1) / (d ? d : 1)) * (d ? d : 1) + (rnd() % 3) - 1;
        p &= ~((uint64_t)1 << 63), d &= ~((uint64_t)1 << 63);
        if (!d)
            d = 1;
        uint64_t q = sgpu_xf_udiv64(p, d, &r);
        if ((q != p / d || r != p % d) && bad++ < 5)
            printf("udiv64 %llu %llu\n", (unsigned long long)p, (unsigned long long)d);
    }
    for (long i = 0; i < n; i++) {
        int64_t a = (int64_t)(rnd() >> (rnd() % 64)), b = (int64_t)(rnd() >> (rnd() % 64)),
                c = (int64_t)(rnd() >> (rnd() % 64));
        if (rnd() & 1)
            a = -a;
        if (rnd() & 1)
            b = -b;
        if (rnd() & 1)
            c = -c;
        if (i % 5 == 0)
            b = 65536;
        if (i % 13 == 0)
            c = (int64_t)(rnd() % 100000) + 1;
        if (i % 3 == 0) {   /* the product is near a multiple of c, or near a half of it */
            c = (int64_t)(rnd() >> (2 + rnd() % 62)) + 3;
            b = (int64_t)(rnd() >> (15 + rnd() % 49));
            a = (rnd() & 1 ? c : c / 2) + (int64_t)(rnd() % 5) - 2;
        }
        if (sgpu_xf_muldiv(a, b, c) != ref_muldiv(a, b, c) && bad++ < 5)
            printf("muldiv %lld %lld %lld\n", (long long)a, (long long)b, (long long)c);
    }
    printf("sgpu_math_check: %s (%ld cases each, %ld differences)\n", bad ? "FAIL" : "PASS", n, bad);
    return bad != 0;
}
