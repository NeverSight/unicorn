/*
 * VIS op helpers
 *
 *  Copyright (c) 2003-2005 Fabrice Bellard
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/* Modified by NeverD contributors, 2026-12-23: the partitioned add and
   subtract helpers compute rs1 op rs2, so FPSUB is rs1 - rs2; the
   partitioned compares are signed; ARRAY8 takes the size from R[rs2] bits
   2:0 and extracts the upper X field in bit order; the 8x16 multiplies,
   FPMERGE and FEXPAND follow the VIS definitions, with single-precision
   sources where VIS defines them. */

#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/helper-proto.h"

target_ulong helper_array8(target_ulong pixel_addr, target_ulong cubesize)
{
    /*
     * The blocked byte offset of the fixed-point coordinates in pixel_addr,
     * whose integer parts are X in bits 21:11, Y in bits 43:33 and Z in
     * bits 63:55. The low 3 bits of R[rs2] give log2 of the X and Y sizes;
     * values above 5 are architecturally undefined and implementations
     * treat 6 and 7 as 5, ignoring the rest of R[rs2].
     */
    const unsigned int n = MIN(cubesize & 7, 5);
    const uint64_t x = (pixel_addr >> 11) & 0x7ff;
    const uint64_t y = (pixel_addr >> 33) & 0x7ff;
    const uint64_t z = pixel_addr >> 55;
    const uint64_t upper = (1ULL << n) - 1;

    return ((z >> 5) << (17 + 2 * n)) |
        (((y >> 6) & upper) << (17 + n)) |
        (((x >> 6) & upper) << 17) |
        (((z >> 1) & 15) << 13) |
        (((y >> 2) & 15) << 9) |
        (((x >> 2) & 15) << 5) |
        ((z & 1) << 4) |
        ((y & 3) << 2) |
        (x & 3);
}

#ifdef HOST_WORDS_BIGENDIAN
#define VIS_B64(n) b[7 - (n)]
#define VIS_W64(n) w[3 - (n)]
#define VIS_SW64(n) sw[3 - (n)]
#define VIS_L64(n) l[1 - (n)]
#define VIS_B32(n) b[3 - (n)]
#define VIS_W32(n) w[1 - (n)]
#else
#define VIS_B64(n) b[n]
#define VIS_W64(n) w[n]
#define VIS_SW64(n) sw[n]
#define VIS_L64(n) l[n]
#define VIS_B32(n) b[n]
#define VIS_W32(n) w[n]
#endif

typedef union {
    uint8_t b[8];
    uint16_t w[4];
    int16_t sw[4];
    uint32_t l[2];
    uint64_t ll;
    float64 d;
} VIS64;

typedef union {
    uint8_t b[4];
    uint16_t w[2];
    uint32_t l;
    float32 f;
} VIS32;

uint64_t helper_fpmerge(uint32_t src1, uint32_t src2)
{
    /* Interleave the bytes of rs1 and rs2, rs1 first, from the most
       significant end. */
    uint64_t r = 0;

    for (int i = 3; i >= 0; i--) {
        r = (r << 16) | (((src1 >> (8 * i)) & 0xff) << 8) |
            ((src2 >> (8 * i)) & 0xff);
    }
    return r;
}

/* A byte times a signed 16-bit value, rounded to the upper 16 bits of
   the 24-bit product. */
static inline uint16_t vis_mul8x16(int x, int y)
{
    return (x * y + 0x80) >> 8;
}

static uint64_t vis_mul8x16_each(uint32_t src1, int y)
{
    uint64_t r = 0;

    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)vis_mul8x16((src1 >> (8 * i)) & 0xff, y) << (16 * i);
    }
    return r;
}

uint64_t helper_fmul8x16(uint32_t src1, uint64_t src2)
{
    /* Each unsigned byte of rs1 times the signed 16-bit lane of rs2 in
       the same position. */
    uint64_t r = 0;

    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)vis_mul8x16((src1 >> (8 * i)) & 0xff,
                                   (int16_t)(src2 >> (16 * i))) << (16 * i);
    }
    return r;
}

uint64_t helper_fmul8x16au(uint32_t src1, uint32_t src2)
{
    /* Every byte of rs1 times the upper 16 bits of rs2. */
    return vis_mul8x16_each(src1, (int16_t)(src2 >> 16));
}

uint64_t helper_fmul8x16al(uint32_t src1, uint32_t src2)
{
    /* Every byte of rs1 times the lower 16 bits of rs2. */
    return vis_mul8x16_each(src1, (int16_t)src2);
}

uint64_t helper_fmul8sux16(uint64_t src1, uint64_t src2)
{
    /* The signed upper byte of each 16-bit lane of rs1 times that lane
       of rs2. */
    uint64_t r = 0;

    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)vis_mul8x16((int8_t)(src1 >> (16 * i + 8)),
                                   (int16_t)(src2 >> (16 * i))) << (16 * i);
    }
    return r;
}

uint64_t helper_fmul8ulx16(uint64_t src1, uint64_t src2)
{
    /* The unsigned lower byte of each 16-bit lane of rs1 times that lane
       of rs2, rounded to the upper 16 bits of the 32-bit product. */
    uint64_t r = 0;

    for (int i = 0; i < 4; i++) {
        int x = (src1 >> (16 * i)) & 0xff;
        int y = (int16_t)(src2 >> (16 * i));

        r |= (uint64_t)(uint16_t)((x * y + 0x8000) >> 16) << (16 * i);
    }
    return r;
}

uint64_t helper_fmuld8sux16(uint32_t src1, uint32_t src2)
{
    /* Two 32-bit products: the signed upper byte of each 16-bit lane of
       rs1, times 256, times that lane of rs2. */
    uint64_t r = 0;

    for (int i = 0; i < 2; i++) {
        int32_t x = (int8_t)(src1 >> (16 * i + 8)) * 256;
        int32_t y = (int16_t)(src2 >> (16 * i));

        r |= (uint64_t)(uint32_t)(x * y) << (32 * i);
    }
    return r;
}

uint64_t helper_fmuld8ulx16(uint32_t src1, uint32_t src2)
{
    /* Two 32-bit products: the unsigned lower byte of each 16-bit lane of
       rs1 times that lane of rs2. */
    uint64_t r = 0;

    for (int i = 0; i < 2; i++) {
        int32_t x = (src1 >> (16 * i)) & 0xff;
        int32_t y = (int16_t)(src2 >> (16 * i));

        r |= (uint64_t)(uint32_t)(x * y) << (32 * i);
    }
    return r;
}

uint64_t helper_fexpand(uint32_t src2)
{
    /* Each byte of rs2 becomes a 16-bit lane, shifted left by 4. */
    uint64_t r = 0;

    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)(((src2 >> (8 * i)) & 0xff) << 4) << (16 * i);
    }
    return r;
}

#define VIS_HELPER(name, F)                             \
    uint64_t name##16(uint64_t src1, uint64_t src2)     \
    {                                                   \
        VIS64 s, d;                                     \
                                                        \
        s.ll = src1;                                    \
        d.ll = src2;                                    \
                                                        \
        d.VIS_W64(0) = F(s.VIS_W64(0), d.VIS_W64(0));   \
        d.VIS_W64(1) = F(s.VIS_W64(1), d.VIS_W64(1));   \
        d.VIS_W64(2) = F(s.VIS_W64(2), d.VIS_W64(2));   \
        d.VIS_W64(3) = F(s.VIS_W64(3), d.VIS_W64(3));   \
                                                        \
        return d.ll;                                    \
    }                                                   \
                                                        \
    uint32_t name##16s(uint32_t src1, uint32_t src2)    \
    {                                                   \
        VIS32 s, d;                                     \
                                                        \
        s.l = src1;                                     \
        d.l = src2;                                     \
                                                        \
        d.VIS_W32(0) = F(s.VIS_W32(0), d.VIS_W32(0));   \
        d.VIS_W32(1) = F(s.VIS_W32(1), d.VIS_W32(1));   \
                                                        \
        return d.l;                                     \
    }                                                   \
                                                        \
    uint64_t name##32(uint64_t src1, uint64_t src2)     \
    {                                                   \
        VIS64 s, d;                                     \
                                                        \
        s.ll = src1;                                    \
        d.ll = src2;                                    \
                                                        \
        d.VIS_L64(0) = F(s.VIS_L64(0), d.VIS_L64(0));   \
        d.VIS_L64(1) = F(s.VIS_L64(1), d.VIS_L64(1));   \
                                                        \
        return d.ll;                                    \
    }                                                   \
                                                        \
    uint32_t name##32s(uint32_t src1, uint32_t src2)    \
    {                                                   \
        VIS32 s, d;                                     \
                                                        \
        s.l = src1;                                     \
        d.l = src2;                                     \
                                                        \
        d.l = F(s.l, d.l);                              \
                                                        \
        return d.l;                                     \
    }

#define FADD(a, b) ((a) + (b))
#define FSUB(a, b) ((a) - (b))
VIS_HELPER(helper_fpadd, FADD)
VIS_HELPER(helper_fpsub, FSUB)

#define VIS_CMPHELPER(name, F)                                    \
    uint64_t name##16(uint64_t src1, uint64_t src2)               \
    {                                                             \
        VIS64 s, d;                                               \
                                                                  \
        s.ll = src1;                                              \
        d.ll = src2;                                              \
                                                                  \
        d.VIS_W64(0) = F((int16_t)s.VIS_W64(0), (int16_t)d.VIS_W64(0)) ? 1 : 0;     \
        d.VIS_W64(0) |= F((int16_t)s.VIS_W64(1), (int16_t)d.VIS_W64(1)) ? 2 : 0;    \
        d.VIS_W64(0) |= F((int16_t)s.VIS_W64(2), (int16_t)d.VIS_W64(2)) ? 4 : 0;    \
        d.VIS_W64(0) |= F((int16_t)s.VIS_W64(3), (int16_t)d.VIS_W64(3)) ? 8 : 0;    \
        d.VIS_W64(1) = d.VIS_W64(2) = d.VIS_W64(3) = 0;           \
                                                                  \
        return d.ll;                                              \
    }                                                             \
                                                                  \
    uint64_t name##32(uint64_t src1, uint64_t src2)               \
    {                                                             \
        VIS64 s, d;                                               \
                                                                  \
        s.ll = src1;                                              \
        d.ll = src2;                                              \
                                                                  \
        d.VIS_L64(0) = F((int32_t)s.VIS_L64(0), (int32_t)d.VIS_L64(0)) ? 1 : 0;     \
        d.VIS_L64(0) |= F((int32_t)s.VIS_L64(1), (int32_t)d.VIS_L64(1)) ? 2 : 0;    \
        d.VIS_L64(1) = 0;                                         \
                                                                  \
        return d.ll;                                              \
    }

#define FCMPGT(a, b) ((a) > (b))
#define FCMPEQ(a, b) ((a) == (b))
#define FCMPLE(a, b) ((a) <= (b))
#define FCMPNE(a, b) ((a) != (b))

VIS_CMPHELPER(helper_fcmpgt, FCMPGT)
VIS_CMPHELPER(helper_fcmpeq, FCMPEQ)
VIS_CMPHELPER(helper_fcmple, FCMPLE)
VIS_CMPHELPER(helper_fcmpne, FCMPNE)

uint64_t helper_pdist(uint64_t sum, uint64_t src1, uint64_t src2)
{
    int i;
    for (i = 0; i < 8; i++) {
        int s1, s2;

        s1 = (src1 >> (56 - (i * 8))) & 0xff;
        s2 = (src2 >> (56 - (i * 8))) & 0xff;

        /* Absolute value of difference. */
        s1 -= s2;
        if (s1 < 0) {
            s1 = -s1;
        }

        sum += s1;
    }

    return sum;
}

uint32_t helper_fpack16(uint64_t gsr, uint64_t rs2)
{
    int scale = (gsr >> 3) & 0xf;
    uint32_t ret = 0;
    int byte;

    for (byte = 0; byte < 4; byte++) {
        uint32_t val;
        int16_t src = rs2 >> (byte * 16);
        int32_t scaled = src << scale;
        int32_t from_fixed = scaled >> 7;

        val = (from_fixed < 0 ?  0 :
               from_fixed > 255 ?  255 : from_fixed);

        ret |= val << (8 * byte);
    }

    return ret;
}

uint64_t helper_fpack32(uint64_t gsr, uint64_t rs1, uint64_t rs2)
{
    int scale = (gsr >> 3) & 0x1f;
    uint64_t ret = 0;
    int word;

    ret = (rs1 << 8) & ~(0x000000ff000000ffULL);
    for (word = 0; word < 2; word++) {
        uint64_t val;
        int32_t src = rs2 >> (word * 32);
        int64_t scaled = (int64_t)src << scale;
        int64_t from_fixed = scaled >> 23;

        val = (from_fixed < 0 ? 0 :
               (from_fixed > 255) ? 255 : from_fixed);

        ret |= val << (32 * word);
    }

    return ret;
}

uint32_t helper_fpackfix(uint64_t gsr, uint64_t rs2)
{
    int scale = (gsr >> 3) & 0x1f;
    uint32_t ret = 0;
    int word;

    for (word = 0; word < 2; word++) {
        uint32_t val;
        int32_t src = rs2 >> (word * 32);
        int64_t scaled = (int64_t)src << scale;
        int64_t from_fixed = scaled >> 16;

        val = (from_fixed < -32768 ? -32768 :
               from_fixed > 32767 ?  32767 : from_fixed);

        ret |= (val & 0xffff) << (word * 16);
    }

    return ret;
}

uint64_t helper_bshuffle(uint64_t gsr, uint64_t src1, uint64_t src2)
{
    union {
        uint64_t ll[2];
        uint8_t b[16];
    } s;
    VIS64 r;
    uint32_t i, mask, host;

    /* Set up S such that we can index across all of the bytes.  */
#ifdef HOST_WORDS_BIGENDIAN
    s.ll[0] = src1;
    s.ll[1] = src2;
    host = 0;
#else
    s.ll[1] = src1;
    s.ll[0] = src2;
    host = 15;
#endif
    mask = gsr >> 32;

    for (i = 0; i < 8; ++i) {
        unsigned e = (mask >> (28 - i*4)) & 0xf;
        r.VIS_B64(i) = s.b[e ^ host];
    }

    return r.ll;
}
