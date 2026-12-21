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
/* 1 / n! for n = 0 to 33. */
static const X87Wide x87w_inv_fact[34] = {
    X87W(0x8000000000000000ULL, 0x0000000000000000ULL, 0),
    X87W(0x8000000000000000ULL, 0x0000000000000000ULL, 0),
    X87W(0x8000000000000000ULL, 0x0000000000000000ULL, -1),
    X87W(0xaaaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL, -3),
    X87W(0xaaaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL, -5),
    X87W(0x8888888888888888ULL, 0x8888888888888889ULL, -7),
    X87W(0xb60b60b60b60b60bULL, 0x60b60b60b60b60b6ULL, -10),
    X87W(0xd00d00d00d00d00dULL, 0x00d00d00d00d00d0ULL, -13),
    X87W(0xd00d00d00d00d00dULL, 0x00d00d00d00d00d0ULL, -16),
    X87W(0xb8ef1d2ab6399c7dULL, 0x560e4472800b8ef2ULL, -19),
    X87W(0x93f27dbbc4fae397ULL, 0x780b69f5333c725bULL, -22),
    X87W(0xd7322b3faa271c7fULL, 0x3a3f25c1bee38f10ULL, -26),
    X87W(0x8f76c77fc6c4bdaaULL, 0x26d4c3d67f425f60ULL, -29),
    X87W(0xb092309d43684be5ULL, 0x1c198e91d7b4269eULL, -33),
    X87W(0xc9cba54603e4e905ULL, 0xd6f8a2efd1f27546ULL, -37),
    X87W(0xd73f9f399dc0f88eULL, 0xc32b58774657f48fULL, -41),
    X87W(0xd73f9f399dc0f88eULL, 0xc32b58774657f48fULL, -45),
    X87W(0xca963b81856a5359ULL, 0x3028cbbb8d7ff53cULL, -49),
    X87W(0xb413c31dcbecbbddULL, 0x8024435161554bc3ULL, -53),
    X87W(0x97a4da340a0ab926ULL, 0x50f61dbdcb3a5abfULL, -57),
    X87W(0xf2a15d201011283dULL, 0x4e5695fc785d5dffULL, -62),
    X87W(0xb8dc77b6e7ab8c5fULL, 0x78a37e77372290c2ULL, -66),
    X87W(0x8671cb6dbfc294a2ULL, 0x86485bf99c763abcULL, -70),
    X87W(0xbb0da098b1c0cecbULL, 0xdc3826ebfb13cc27ULL, -75),
    X87W(0xf96780cb97abbe65ULL, 0x25a033e54ec51034ULL, -80),
    X87W(0x9f9e66e8b2fd46a7ULL, 0x22520cbbb7885c4aULL, -84),
    X87W(0xc4742fe35272cd1cULL, 0x790285d3580a4a34ULL, -89),
    X87W(0xe8d58e16e6751905ULL, 0x4d0c78aea13b9a50ULL, -94),
    X87W(0x850c5131a842e9b9ULL, 0xe2e28e1aa546a152ULL, -98),
    X87W(0x92cfcc5a1ac56bd5ULL, 0xf1873bb378948eb3ULL, -103),
    X87W(0x9c9962823eb07306ULL, 0x56f6a614c4e2ba59ULL, -108),
    X87W(0xa1a6973c1fade217ULL, 0x0f7237d35fe1c89eULL, -113),
    X87W(0xa1a6973c1fade217ULL, 0x0f7237d35fe1c89eULL, -118),
    X87W(0x9cc092a6e86a8da9ULL, 0xc166ffd4ba113ea8ULL, -123),
};
/* 1 / (2k + 1) for k = 0 to 26. */
static const X87Wide x87w_inv_odd[27] = {
    X87W(0x8000000000000000ULL, 0x0000000000000000ULL, 0),
    X87W(0xaaaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL, -2),
    X87W(0xccccccccccccccccULL, 0xcccccccccccccccdULL, -3),
    X87W(0x9249249249249249ULL, 0x2492492492492492ULL, -3),
    X87W(0xe38e38e38e38e38eULL, 0x38e38e38e38e38e4ULL, -4),
    X87W(0xba2e8ba2e8ba2e8bULL, 0xa2e8ba2e8ba2e8baULL, -4),
    X87W(0x9d89d89d89d89d89ULL, 0xd89d89d89d89d89eULL, -4),
    X87W(0x8888888888888888ULL, 0x8888888888888889ULL, -4),
    X87W(0xf0f0f0f0f0f0f0f0ULL, 0xf0f0f0f0f0f0f0f1ULL, -5),
    X87W(0xd79435e50d79435eULL, 0x50d79435e50d7943ULL, -5),
    X87W(0xc30c30c30c30c30cULL, 0x30c30c30c30c30c3ULL, -5),
    X87W(0xb21642c8590b2164ULL, 0x2c8590b21642c859ULL, -5),
    X87W(0xa3d70a3d70a3d70aULL, 0x3d70a3d70a3d70a4ULL, -5),
    X87W(0x97b425ed097b425eULL, 0xd097b425ed097b42ULL, -5),
    X87W(0x8d3dcb08d3dcb08dULL, 0x3dcb08d3dcb08d3eULL, -5),
    X87W(0x8421084210842108ULL, 0x4210842108421084ULL, -5),
    X87W(0xf83e0f83e0f83e0fULL, 0x83e0f83e0f83e0f8ULL, -6),
    X87W(0xea0ea0ea0ea0ea0eULL, 0xa0ea0ea0ea0ea0eaULL, -6),
    X87W(0xdd67c8a60dd67c8aULL, 0x60dd67c8a60dd67dULL, -6),
    X87W(0xd20d20d20d20d20dULL, 0x20d20d20d20d20d2ULL, -6),
    X87W(0xc7ce0c7ce0c7ce0cULL, 0x7ce0c7ce0c7ce0c8ULL, -6),
    X87W(0xbe82fa0be82fa0beULL, 0x82fa0be82fa0be83ULL, -6),
    X87W(0xb60b60b60b60b60bULL, 0x60b60b60b60b60b6ULL, -6),
    X87W(0xae4c415c9882b931ULL, 0x0572620ae4c415caULL, -6),
    X87W(0xa72f05397829cbc1ULL, 0x4e5e0a72f0539783ULL, -6),
    X87W(0xa0a0a0a0a0a0a0a0ULL, 0xa0a0a0a0a0a0a0a1ULL, -6),
    X87W(0x9a90e7d95bc609a9ULL, 0x0e7d95bc609a90e8ULL, -6),
};

/* The processor's pi / 2 is 0xC90FDAA22168C234C * 2^-67: pi rounded to 66
 * significant bits, halved. */
#define X87_HALF_P66_HI 0xcULL
#define X87_HALF_P66_LO 0x90fdaa22168c234cULL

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
    mul128To256(a.hi, a.lo, b.hi, b.lo, &p3, &p2, &p1, &p0);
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

    r.hi = estimateDiv128To64(1ULL << 62, 0, b.hi);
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

/* Horner evaluation of sum c[i] * z^i over i < n, with c[i] negated when
 * alternate is set and i is odd. */
static X87Wide x87w_series(const X87Wide *c, int n, int step, X87Wide z,
                           bool alternate)
{
    X87Wide s = c[(n - 1) * step];

    if (alternate && ((n - 1) & 1)) {
        s = x87w_neg(s);
    }
    for (int i = n - 2; i >= 0; i--) {
        X87Wide ci = c[i * step];

        if (alternate && (i & 1)) {
            ci = x87w_neg(ci);
        }
        s = x87w_add(x87w_mul(s, z), ci);
    }
    return s;
}

/* 2^x - 1 for |x| <= 1, as y * sum y^n / (n + 1)! with y = x ln 2. */
static X87Wide x87w_f2xm1(X87Wide x)
{
    X87Wide y = x87w_mul(x, x87w_ln2);

    return x87w_mul(y, x87w_series(x87w_inv_fact + 1, 32, 1, y, false));
}

/* 2 atanh(t) / ln 2 = log2((1 + t) / (1 - t)) for |t| <= 0.172. */
static X87Wide x87w_log2_atanh(X87Wide t)
{
    X87Wide s = x87w_series(x87w_inv_odd, 26, 1, x87w_mul(t, t), false);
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
                    x87w_mul(u, x87w_series(x87w_inv_odd, 17, 1,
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
static void x87w_sincos_reduced(X87Wide r, X87Wide *s, X87Wide *c)
{
    X87Wide z = x87w_mul(r, r);

    *s = x87w_mul(r, x87w_series(x87w_inv_fact + 1, 17, 2, z, true));
    *c = x87w_series(x87w_inv_fact, 17, 2, z, true);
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
