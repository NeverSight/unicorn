/*
 * x87 transcendental functions for F2XM1, FYL2X, FYL2XP1, FPATAN, FSIN,
 * FCOS, FSINCOS and FPTAN.
 *
 * Original implementation, NeverD contributors, 2026-12-21. Licensed under
 * the same terms as fpu_helper.c, which includes this file.
 *
 * Each function computes its result to about 120 bits as an unrounded value
 * with a 128-bit significand, which the caller rounds once to the 64-bit
 * x87 significand by FCW.RC. The result is therefore correctly rounded
 * unless the exact value lies within about 2^-50 of a rounding boundary.
 * The processor rounds most results correctly and is otherwise one unit in
 * the last place away, always within a fraction of a unit of a boundary.
 *
 * FSIN, FCOS, FSINCOS and FPTAN reduce their argument by multiples of the
 * processor's 66-bit approximation of pi / 2, so for large arguments they
 * follow the processor rather than the exact functions.
 */

#ifndef X87_TRANSCENDENTAL_H
#define X87_TRANSCENDENTAL_H

#include "fpu/softfloat-macros.h"
#include "qemu/host-utils.h"

typedef struct X87Wide {
    uint64_t hi, lo; /* significand; bit 63 of hi is set unless zero */
    int exp;         /* value = (hi:lo) * 2^(exp - 127) */
    bool neg;
} X87Wide;

#define X87W(h, l, e) { (h), (l), (e), false }

/* Generated with 130-digit decimal arithmetic. */
static const X87Wide x87w_ln2 = X87W(0xb17217f7d1cf79abULL, 0xc9e3b39803f2f6afULL, -1);
static const X87Wide x87w_inv_ln2 = X87W(0xb8aa3b295c17f0bbULL, 0xbe87fed0691d3e89ULL, 0);
static const X87Wide x87w_inv_half_p66 = X87W(0xa2f9836e4e44152aULL, 0x00062bc40da276bfULL, -1);
/* atan(k / 8) for k = 1 to 8. */
static const X87Wide x87w_atan_eighths[8] = {
    X87W(0xfeadd4d5617b6e32ULL, 0xc897989f3e888ef8ULL, -4),
    X87W(0xfadbafc96406eb15ULL, 0x6dc79ef5f7a217e6ULL, -3),
    X87W(0xb7b0ca0f26f78473ULL, 0x8aa32122dcfe4483ULL, -2),
    X87W(0xed63382b0dda7b45ULL, 0x6fe445ecbc3a8d03ULL, -2),
    X87W(0x8f005d5ef7f59f9bULL, 0x5c835e1665c43748ULL, -1),
    X87W(0xa4bc7d1934f70924ULL, 0x19a87f2a457dac9fULL, -1),
    X87W(0xb8053e2bc2319e73ULL, 0xcb2da55210a4443dULL, -1),
    X87W(0xc90fdaa22168c234ULL, 0xc4c6628b80dc1cd1ULL, -1),
};
/* A fraction in [0, 2) with 127 bits after the point. */
typedef struct X87Fix {
    uint64_t hi, lo;
} X87Fix;

/* 1 / n! for n = 0 to 33, as fractions with 127 bits after the point. */
static const X87Fix x87f_inv_fact[34] = {
    {0x8000000000000000ULL, 0x0000000000000000ULL},
    {0x8000000000000000ULL, 0x0000000000000000ULL},
    {0x4000000000000000ULL, 0x0000000000000000ULL},
    {0x1555555555555555ULL, 0x5555555555555555ULL},
    {0x0555555555555555ULL, 0x5555555555555555ULL},
    {0x0111111111111111ULL, 0x1111111111111111ULL},
    {0x002d82d82d82d82dULL, 0x82d82d82d82d82d8ULL},
    {0x0006806806806806ULL, 0x8068068068068068ULL},
    {0x0000d00d00d00d00ULL, 0xd00d00d00d00d00dULL},
    {0x0000171de3a556c7ULL, 0x338faac1c88e5001ULL},
    {0x0000024fc9f6ef13ULL, 0xeb8e5de02da7d4cdULL},
    {0x00000035cc8acfeaULL, 0x89c71fce8fc97070ULL},
    {0x000000047bb63bfeULL, 0x3625ed5136a61eb4ULL},
    {0x000000005849184eULL, 0xa1b425f28e0cc749ULL},
    {0x00000000064e5d2aULL, 0x301f27482eb7c517ULL},
    {0x00000000006b9fcfULL, 0x9ccee07c476195acULL},
    {0x000000000006b9fcULL, 0xf9ccee07c476195bULL},
    {0x000000000000654bULL, 0x1dc0c2b529ac9814ULL},
    {0x00000000000005a0ULL, 0x9e18ee5f65deec01ULL},
    {0x000000000000004bULL, 0xd26d1a05055c9328ULL},
    {0x0000000000000003ULL, 0xca8574804044a0f5ULL},
    {0x0000000000000000ULL, 0x2e371dedb9eae318ULL},
    {0x0000000000000000ULL, 0x0219c72db6ff0a53ULL},
    {0x0000000000000000ULL, 0x001761b41316381aULL},
    {0x0000000000000000ULL, 0x0000f96780cb97acULL},
    {0x0000000000000000ULL, 0x000009f9e66e8b30ULL},
    {0x0000000000000000ULL, 0x000000623a17f1a9ULL},
    {0x0000000000000000ULL, 0x00000003a356385cULL},
    {0x0000000000000000ULL, 0x000000002143144cULL},
    {0x0000000000000000ULL, 0x0000000001259f99ULL},
    {0x0000000000000000ULL, 0x000000000009c996ULL},
    {0x0000000000000000ULL, 0x00000000000050d3ULL},
    {0x0000000000000000ULL, 0x0000000000000287ULL},
    {0x0000000000000000ULL, 0x0000000000000014ULL},
};
/* 1 / (2k + 1) for k = 0 to 26, likewise. */
static const X87Fix x87f_inv_odd[27] = {
    {0x8000000000000000ULL, 0x0000000000000000ULL},
    {0x2aaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL},
    {0x1999999999999999ULL, 0x999999999999999aULL},
    {0x1249249249249249ULL, 0x2492492492492492ULL},
    {0x0e38e38e38e38e38ULL, 0xe38e38e38e38e38eULL},
    {0x0ba2e8ba2e8ba2e8ULL, 0xba2e8ba2e8ba2e8cULL},
    {0x09d89d89d89d89d8ULL, 0x9d89d89d89d89d8aULL},
    {0x0888888888888888ULL, 0x8888888888888889ULL},
    {0x0787878787878787ULL, 0x8787878787878788ULL},
    {0x06bca1af286bca1aULL, 0xf286bca1af286bcaULL},
    {0x0618618618618618ULL, 0x6186186186186186ULL},
    {0x0590b21642c8590bULL, 0x21642c8590b21643ULL},
    {0x051eb851eb851eb8ULL, 0x51eb851eb851eb85ULL},
    {0x04bda12f684bda12ULL, 0xf684bda12f684bdaULL},
    {0x0469ee58469ee584ULL, 0x69ee58469ee5846aULL},
    {0x0421084210842108ULL, 0x4210842108421084ULL},
    {0x03e0f83e0f83e0f8ULL, 0x3e0f83e0f83e0f84ULL},
    {0x03a83a83a83a83a8ULL, 0x3a83a83a83a83a84ULL},
    {0x03759f22983759f2ULL, 0x2983759f2298375aULL},
    {0x0348348348348348ULL, 0x3483483483483483ULL},
    {0x031f3831f3831f38ULL, 0x31f3831f3831f383ULL},
    {0x02fa0be82fa0be82ULL, 0xfa0be82fa0be82faULL},
    {0x02d82d82d82d82d8ULL, 0x2d82d82d82d82d83ULL},
    {0x02b9310572620ae4ULL, 0xc415c9882b931057ULL},
    {0x029cbc14e5e0a72fULL, 0x05397829cbc14e5eULL},
    {0x0282828282828282ULL, 0x8282828282828283ULL},
    {0x026a439f656f1826ULL, 0xa439f656f1826a44ULL},
};

/* The processor's pi / 2 is 0xC90FDAA22168C234C * 2^-67: pi rounded to 66
 * significant bits, halved. */
#define X87_HALF_P66_HI 0xcULL
#define X87_HALF_P66_LO 0x90fdaa22168c234cULL

/* The 256-bit product of two 128-bit values, from four native 64-bit
 * products where the host has them. */
static inline void x87w_mul256(uint64_t ah, uint64_t al, uint64_t bh,
                               uint64_t bl, uint64_t *p3, uint64_t *p2,
                               uint64_t *p1, uint64_t *p0)
{
    uint64_t hh0, hh1, hl0, hl1, lh0, lh1, ll0, ll1, t, c;

    mulu64(&hh0, &hh1, ah, bh);
    mulu64(&hl0, &hl1, ah, bl);
    mulu64(&lh0, &lh1, al, bh);
    mulu64(&ll0, &ll1, al, bl);
    *p0 = ll0;
    /* p1 = ll1 + hl0 + lh0, carrying into p2 */
    t = ll1 + hl0;
    c = t < hl0;
    t += lh0;
    c += t < lh0;
    *p1 = t;
    /* p2 = hh0 + hl1 + lh1 + c, carrying into p3 */
    t = hh0 + hl1;
    hh1 += t < hl1;
    t += lh1;
    hh1 += t < lh1;
    t += c;
    hh1 += t < c;
    *p2 = t;
    *p3 = hh1;
}

static inline bool x87w_is_zero(X87Wide a)
{
    return !(a.hi | a.lo);
}

static X87Wide x87w_normalize(X87Wide a)
{
    int shift;

    if (!a.hi) {
        if (!a.lo) {
            return a;
        }
        a.hi = a.lo;
        a.lo = 0;
        a.exp -= 64;
    }
    shift = clz64(a.hi);
    if (shift) {
        a.hi = (a.hi << shift) | (a.lo >> (64 - shift));
        a.lo <<= shift;
        a.exp -= shift;
    }
    return a;
}

/* Exact for every encoding; pseudo-denormals take exponent 1. */
static X87Wide x87w_from_floatx80(floatx80 f)
{
    int e = f.high & 0x7fff;
    X87Wide a = { f.low, 0, (e ? e : 1) - 0x3fff, (f.high >> 15) != 0 };

    return x87w_normalize(a);
}

static X87Wide x87w_from_int(int64_t v)
{
    X87Wide a = { v < 0 ? -(uint64_t)v : (uint64_t)v, 0, 63, v < 0 };

    return x87w_normalize(a);
}

static inline X87Wide x87w_neg(X87Wide a)
{
    a.neg = !a.neg;
    return a;
}

/* Product, truncated to 128 bits with the dropped bits jammed into the
 * last, so that rounding still sees an inexact product as inexact and on
 * the right side. */
static X87Wide x87w_mul(X87Wide a, X87Wide b)
{
    uint64_t p0, p1, p2, p3;
    X87Wide r;

    r.neg = a.neg != b.neg;
    if (x87w_is_zero(a) || x87w_is_zero(b)) {
        r.hi = r.lo = 0;
        r.exp = 0;
        return r;
    }
    x87w_mul256(a.hi, a.lo, b.hi, b.lo, &p3, &p2, &p1, &p0);
    r.exp = a.exp + b.exp + 1;
    if (!(p3 >> 63)) {
        p3 = (p3 << 1) | (p2 >> 63);
        p2 = (p2 << 1) | (p1 >> 63);
        p1 <<= 1;
        r.exp--;
    }
    r.hi = p3;
    r.lo = p2 | ((p1 | p0) != 0);
    return r;
}

/* Sum, with the bits of the smaller operand beyond the larger's last bit
 * jammed into that bit. */
static X87Wide x87w_add(X87Wide a, X87Wide b)
{
    uint64_t bh, bl, h, l;
    int d;

    if (x87w_is_zero(b)) {
        return a;
    }
    if (x87w_is_zero(a)) {
        return b;
    }
    if (a.exp < b.exp ||
        (a.exp == b.exp && lt128(a.hi, a.lo, b.hi, b.lo))) {
        X87Wide t = a;

        a = b;
        b = t;
    }
    d = a.exp - b.exp;
    shift128RightJamming(b.hi, b.lo, d, &bh, &bl);
    if (a.neg == b.neg) {
        add128(a.hi, a.lo, bh, bl, &h, &l);
        if (lt128(h, l, a.hi, a.lo)) {
            l = (l >> 1) | (h << 63);
            h = (h >> 1) | (1ULL << 63);
            a.exp++;
        }
    } else {
        sub128(a.hi, a.lo, bh, bl, &h, &l);
    }
    a.hi = h;
    a.lo = l;
    return x87w_normalize(a);
}

static inline X87Wide x87w_sub(X87Wide a, X87Wide b)
{
    return x87w_add(a, x87w_neg(b));
}

/* Quotient: a 62-bit estimate of 1 / b refined by one Newton step. */
static X87Wide x87w_div(X87Wide a, X87Wide b)
{
    X87Wide r, e;
    X87Wide one = { 1ULL << 63, 0, 0, false };
    uint64_t rem;

    /* floor(2^126 / b.hi), which lies in (2^62, 2^63] */
    r.hi = udiv_qrnnd(&rem, 1ULL << 62, 0, b.hi);
    r.lo = 0;
    r.exp = -b.exp;
    r.neg = b.neg;
    r = x87w_normalize(r);
    /* r += r * (1 - b * r) */
    e = x87w_sub(one, x87w_mul(b, r));
    r = x87w_add(r, x87w_mul(r, e));
    return x87w_mul(a, r);
}

/* Quotient with 66 correct bits and a sticky bit, by restoring division:
 * rounding it gives the correctly rounded quotient, exact when it is. */
static X87Wide x87w_div_exact(X87Wide a, X87Wide b)
{
    uint64_t r2 = 0, r1 = a.hi, r0 = a.lo, q1 = 0, q0 = 0;
    X87Wide q = { 0, 0, a.exp - b.exp, a.neg != b.neg };

    if (x87w_is_zero(a)) {
        return q;
    }
    if (lt128(r1, r0, b.hi, b.lo)) {
        r2 = r1 >> 63;
        r1 = (r1 << 1) | (r0 >> 63);
        r0 <<= 1;
        q.exp--;
    }
    for (int i = 0; i < 66; i++) {
        bool bit = r2 || !lt128(r1, r0, b.hi, b.lo);

        if (bit) {
            uint64_t borrow = r0 < b.lo;

            r0 -= b.lo;
            r2 -= r1 < b.hi + borrow || (borrow && b.hi == UINT64_MAX);
            r1 -= b.hi + borrow;
        }
        q1 = (q1 << 1) | (q0 >> 63);
        q0 = (q0 << 1) | bit;
        r2 = (r2 << 1) | (r1 >> 63);
        r1 = (r1 << 1) | (r0 >> 63);
        r0 <<= 1;
    }
    /* 66 quotient bits in q1:q0, the first set */
    q.hi = (q1 << 62) | (q0 >> 2);
    q.lo = (q0 << 62) | ((r2 | r1 | r0) != 0);
    return q;
}

/* A quotient that rounds as the exact one does: the Newton quotient, which
 * is good to about 2^-120, unless it lies within 2^-111 of a rounding
 * boundary of the 64-bit significand, where the restoring division
 * decides. */
static X87Wide x87w_div_rounded(X87Wide a, X87Wide b)
{
    const uint64_t margin = 1ULL << 16, half = 1ULL << 63;
    X87Wide q = x87w_div(a, b);

    if (q.lo < margin || q.lo > UINT64_MAX - margin ||
        (q.lo > half - margin && q.lo < half + margin)) {
        return x87w_div_exact(a, b);
    }
    return q;
}

/* (a * b) >> 127 for fractions with 127 bits after the point, with the
 * bits shifted out jammed into the last. */
static inline X87Fix x87f_mul(X87Fix a, X87Fix b)
{
    uint64_t hh0, hh1, hl0, hl1, lh0, lh1, p1, p2, c;
    X87Fix r;

    /* The product of the low halves reaches only the jammed bit, which it
     * sets exactly when both are nonzero. */
    mulu64(&hh0, &hh1, a.hi, b.hi);
    mulu64(&hl0, &hl1, a.hi, b.lo);
    mulu64(&lh0, &lh1, a.lo, b.hi);
    p1 = hl0 + lh0;
    c = p1 < lh0;
    p2 = hh0 + hl1;
    hh1 += p2 < hl1;
    p2 += lh1;
    hh1 += p2 < lh1;
    p2 += c;
    hh1 += p2 < c;
    r.hi = (hh1 << 1) | (p2 >> 63);
    r.lo = (p2 << 1) | (p1 >> 63) | ((p1 << 1) != 0) | (a.lo && b.lo);
    return r;
}

/* Horner evaluation of the sum of c[i * step] * z^i over i < n in fixed
 * point, with the terms of odd i subtracted when alternate is set. z must
 * lie in [0, 1), and the series must decrease, so the partial sums stay
 * in [0, 2). Bits lost along the way are jammed into the last one. */
static X87Wide x87w_series(const X87Fix *c, int n, int step, X87Wide z,
                           bool alternate)
{
    X87Fix zf = { 0, 0 }, s = c[(n - 1) * step];
    X87Wide r;

    if (!x87w_is_zero(z)) {
        /* z = (hi:lo) * 2^(exp - 127) with exp <= -1 */
        shift128RightJamming(z.hi, z.lo, -z.exp, &zf.hi, &zf.lo);
    }
    for (int i = n - 2; i >= 0; i--) {
        X87Fix t = x87f_mul(s, zf), ci = c[i * step];

        if (alternate) {
            sub128(ci.hi, ci.lo, t.hi, t.lo, &s.hi, &s.lo);
        } else {
            add128(ci.hi, ci.lo, t.hi, t.lo, &s.hi, &s.lo);
        }
    }
    r.hi = s.hi;
    r.lo = s.lo;
    r.exp = 0;
    r.neg = false;
    return x87w_normalize(r);
}

/* 2^x - 1 for |x| <= 1, as y * sum y^n / (n + 1)! with y = x ln 2. */
static X87Wide x87w_f2xm1(X87Wide x)
{
    X87Wide y = x87w_mul(x, x87w_ln2), ay = y;

    ay.neg = false;
    return x87w_mul(y, x87w_series(x87f_inv_fact + 1, 27, 1, ay, y.neg));
}

/* 2 atanh(t) / ln 2 = log2((1 + t) / (1 - t)) for |t| <= 0.172. */
static X87Wide x87w_log2_atanh(X87Wide t)
{
    X87Wide s = x87w_series(x87f_inv_odd, 21, 1, x87w_mul(t, t), false);
    X87Wide r = x87w_mul(x87w_mul(t, s), x87w_inv_ln2);

    r.exp++;
    return r;
}

/* log2(x) for x > 0: x = 2^e * m with m in [sqrt(2) / 2, sqrt(2)). */
static X87Wide x87w_log2(X87Wide x)
{
    /* sqrt(2) * 2^127 truncated to its top 64 bits */
    const uint64_t sqrt2_hi = 0xb504f333f9de6484ULL;
    int e = x.exp;
    X87Wide m = x, one = { 1ULL << 63, 0, 0, false }, t;

    m.exp = 0;
    m.neg = false;
    if (m.hi > sqrt2_hi) {
        m.exp = -1;
        e++;
    }
    t = x87w_div(x87w_sub(m, one), x87w_add(m, one));
    return x87w_add(x87w_from_int(e), x87w_log2_atanh(t));
}

/* log2(1 + x) for |x| < 1 - sqrt(2) / 2, as 2 atanh(x / (2 + x)) / ln 2. */
static X87Wide x87w_log2p1(X87Wide x)
{
    X87Wide two = { 1ULL << 63, 0, 1, false };

    return x87w_log2_atanh(x87w_div(x, x87w_add(two, x)));
}

/* atan(t) for 0 <= t <= 1: atan(c) + atan((t - c) / (1 + t c)) with c the
 * nearest multiple of 1/8, then the series for |u| <= 1/16. Below 2^-40 the
 * processor takes t itself. */
static X87Wide x87w_atan(X87Wide t)
{
    X87Wide one = { 1ULL << 63, 0, 0, false }, base = { 0, 0, 0, false };
    X87Wide u = t;
    int k = 0;

    if (x87w_is_zero(t) || t.exp < -40) {
        return t;
    }
    if (!x87w_is_zero(t) && t.exp >= -4) {
        /* k = round(8 t), with 8 t below 9 */
        int shift = 127 - (t.exp + 3) - 1;
        uint64_t twice = shift >= 64 ? t.hi >> (shift - 64)
                                     : (t.hi << (64 - shift)) |
                                           (t.lo >> shift);

        k = (int)((twice + 1) >> 1);
    }
    if (k) {
        X87Wide c = x87w_from_int(k);

        c.exp -= 3;
        base = x87w_atan_eighths[k - 1];
        u = x87w_div(x87w_sub(t, c), x87w_add(one, x87w_mul(t, c)));
    }
    return x87w_add(base,
                    x87w_mul(u, x87w_series(x87f_inv_odd, 14, 1,
                                            x87w_mul(u, u), true)));
}

/* |a| / |b| truncated to 67 significant bits, exactly, for values with
 * 64-bit significands. */
static X87Wide x87w_quotient67(X87Wide a, X87Wide b)
{
    uint64_t n1 = a.hi, n0 = 0, r, q1, q2;
    X87Wide q = { 0, 0, a.exp - b.exp, false };

    if (a.hi >= b.hi) {
        /* a / b in [1, 2): divide a * 2^63 */
        n1 = a.hi >> 1;
        n0 = a.hi << 63;
    } else {
        q.exp--;
    }
    q1 = udiv_qrnnd(&r, n1, n0, b.hi);
    q2 = udiv_qrnnd(&r, r, 0, b.hi);
    q.hi = q1;
    q.lo = q2 & (7ULL << 61);
    return q;
}

/* atan2(y, x) for finite nonzero operands with 64-bit significands, offset
 * by multiples of pi / 2 taken from pi. The ratio is truncated to 67 bits
 * first, as the processor does. */
static X87Wide x87w_atan2(X87Wide y, X87Wide x, X87Wide pi)
{
    X87Wide pi_2 = pi;
    bool y_neg = y.neg, x_neg = x.neg, swap;
    X87Wide r;

    y.neg = x.neg = false;
    swap = y.exp > x.exp || (y.exp == x.exp && lt128(x.hi, x.lo, y.hi, y.lo));
    pi_2.exp--;
    r = x87w_atan(swap ? x87w_quotient67(x, y) : x87w_quotient67(y, x));
    if (swap) {
        r = x87w_sub(pi_2, r);
    }
    if (x_neg) {
        r = x87w_sub(pi, r);
    }
    r.neg = y_neg;
    return r;
}

/* sin(r) and cos(r) for |r| <= pi / 4. */
static X87Wide x87w_sin_reduced(X87Wide r)
{
    return x87w_mul(r, x87w_series(x87f_inv_fact + 1, 15, 2,
                                   x87w_mul(r, r), true));
}

static X87Wide x87w_cos_reduced(X87Wide r)
{
    return x87w_series(x87f_inv_fact, 15, 2, x87w_mul(r, r), true);
}

/*
 * Reduces x, finite and positive with x < 2^63, by the nearest multiple k
 * of the processor's pi / 2: r = x - k * P66 / 2, computed exactly.
 * Returns k mod 4.
 */
static int x87w_reduce(X87Wide x, X87Wide *r)
{
    uint64_t k = 0, x2 = 0, x1 = 0, x0 = 0, p2, p1, p0, r2, r1, r0;
    int e = x.exp, s;
    bool below;

    if (e < -1) {
        *r = x;
        return 0;
    }
    {
        /* k = round(x / (P66 / 2)), at most one away from the nearest */
        X87Wide w = x87w_mul(x, x87w_inv_half_p66);

        if (w.exp >= 0) {
            k = w.hi >> (63 - w.exp);
        }
        if (w.exp == 63) {
            k += w.lo >> 63;
        } else if (w.exp >= -1) {
            k += (w.hi >> (62 - w.exp)) & 1;
        }
    }
    /* x in units of 2^-67: the 64-bit significand shifted left by e + 4 */
    s = e + 4; /* 3 to 66 */
    if (s > 64) {
        x2 = x.hi >> (128 - s);
        x1 = x.hi << (s - 64);
    } else if (s == 64) {
        x1 = x.hi;
    } else {
        x1 = x.hi >> (64 - s);
        x0 = x.hi << s;
    }
    mul128By64To192(X87_HALF_P66_HI, X87_HALF_P66_LO, k, &p2, &p1, &p0);
    below = lt128(x2, x1, p2, p1) || (eq128(x2, x1, p2, p1) && x0 < p0);
    if (below) {
        sub192(p2, p1, p0, x2, x1, x0, &r2, &r1, &r0);
    } else {
        sub192(x2, x1, x0, p2, p1, p0, &r2, &r1, &r0);
    }
    /* The remainder fits in 68 bits. Past half the divisor, k was one off
     * the nearest multiple. */
    if (lt128(X87_HALF_P66_HI >> 1,
              (X87_HALF_P66_LO >> 1) | (X87_HALF_P66_HI << 63), r1, r0)) {
        sub128(X87_HALF_P66_HI, X87_HALF_P66_LO, r1, r0, &r1, &r0);
        k += below ? -1 : 1;
        below = !below;
    }
    r->hi = r1;
    r->lo = r0;
    r->exp = 60; /* value = remainder * 2^-67 */
    r->neg = below;
    *r = x87w_normalize(*r);
    return (int)(k & 3);
}

#endif
