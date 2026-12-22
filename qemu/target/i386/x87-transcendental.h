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

/* 1 / n for n = 1 to 18, as fractions with 127 bits after the point. */
static const X87Fix x87f_inv_int[18] = {
    {0x8000000000000000ULL, 0x0000000000000000ULL},
    {0x4000000000000000ULL, 0x0000000000000000ULL},
    {0x2aaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL},
    {0x2000000000000000ULL, 0x0000000000000000ULL},
    {0x1999999999999999ULL, 0x999999999999999aULL},
    {0x1555555555555555ULL, 0x5555555555555555ULL},
    {0x1249249249249249ULL, 0x2492492492492492ULL},
    {0x1000000000000000ULL, 0x0000000000000000ULL},
    {0x0e38e38e38e38e38ULL, 0xe38e38e38e38e38eULL},
    {0x0cccccccccccccccULL, 0xcccccccccccccccdULL},
    {0x0ba2e8ba2e8ba2e8ULL, 0xba2e8ba2e8ba2e8cULL},
    {0x0aaaaaaaaaaaaaaaULL, 0xaaaaaaaaaaaaaaabULL},
    {0x09d89d89d89d89d8ULL, 0x9d89d89d89d89d8aULL},
    {0x0924924924924924ULL, 0x9249249249249249ULL},
    {0x0888888888888888ULL, 0x8888888888888889ULL},
    {0x0800000000000000ULL, 0x0000000000000000ULL},
    {0x0787878787878787ULL, 0x8787878787878788ULL},
    {0x071c71c71c71c71cULL, 0x71c71c71c71c71c7ULL},
};

/* For each interval [0.5 + j / 128, 0.5 + (j + 1) / 128): r = round(2^10 / c)
 * for its midpoint c, except 1024 for the two intervals next to 1, and
 * -log2(r / 2^10) as a signed fraction with 127 bits after the point.
 * Generated with 140-digit decimal arithmetic. */
static const struct {
    uint16_t r;
    bool neg;
    X87Fix log2;
} x87f_log2_table[128] = {
    {2032, true, {0x7e8d3845df08cd8aULL, 0x4a2e7b5d39ea48f5ULL}},
    {2001, true, {0x7bb6735daba1465fULL, 0x0727e04b6fd90fccULL}},
    {1971, true, {0x78ec532728c57e6dULL, 0x423529f66d7adbc9ULL}},
    {1942, true, {0x762f9854afc9daadULL, 0xe58b0dd633ae59f3ULL}},
    {1913, true, {0x736852763d355491ULL, 0xe6fb22b91dec56b0ULL}},
    {1886, true, {0x70c8579e93045611ULL, 0x240160f7777f0ddaULL}},
    {1859, true, {0x6e1eac32a21a7c65ULL, 0xf4564fa7d42dbc7eULL}},
    {1833, true, {0x6b84d3d0734eaa93ULL, 0x5fc13ebbce22ffeaULL}},
    {1808, true, {0x68fb9fce38607b41ULL, 0xe6346a885a51584dULL}},
    {1783, true, {0x666961a8d63b9993ULL, 0x5477aad220642bcaULL}},
    {1759, true, {0x63e8ba23427f891bULL, 0xfaeaf05ee07dcdc0ULL}},
    {1736, true, {0x617a82c2c9ec9842ULL, 0x1bf3a19287d65e4eULL}},
    {1713, true, {0x5f03fedfbf19e61fULL, 0x102717cdda35f448ULL}},
    {1691, true, {0x5ca0ebfcd111ae3cULL, 0x4c15be9067159ca2ULL}},
    {1670, true, {0x5a52297d5b9b6145ULL, 0xff21379050970cbcULL}},
    {1649, true, {0x57fbed2836fc2660ULL, 0x1471d919aaac31ffULL}},
    {1628, true, {0x559e05ee1ac0b1ecULL, 0x5e9afee0c2e0a015ULL}},
    {1608, true, {0x5355a96ccf3b1129ULL, 0xb7bfe661cfd68f1cULL}},
    {1589, true, {0x5123bf35fcc5ec8eULL, 0xed8d818a2c461963ULL}},
    {1570, true, {0x4eeb1290356c74daULL, 0xb94c691779d96f88ULL}},
    {1551, true, {0x4cab7957baff995bULL, 0x21d06398e40bc2baULL}},
    {1533, true, {0x4a83a0e26d31c467ULL, 0x378e99be70e2021cULL}},
    {1515, true, {0x485543d0bac63d44ULL, 0x07825530284a0625ULL}},
    {1498, true, {0x463fcbda144e5dc1ULL, 0x40427e587bee14d1ULL}},
    {1481, true, {0x44243d2c794511baULL, 0x2ccff6817d3e69b9ULL}},
    {1464, true, {0x420273c9fdc0f549ULL, 0x6cf074560fa8f0b8ULL}},
    {1448, true, {0x3ffaf33507ff3573ULL, 0x98fe685f170c458cULL}},
    {1432, true, {0x3dedace651c440faULL, 0x3c035072082483fdULL}},
    {1417, true, {0x3bfbdf6539e15c36ULL, 0x75f82da7ff72ca0bULL}},
    {1402, true, {0x3a04c5aaa80a37d5ULL, 0x9fd0d0a23c26cedaULL}},
    {1387, true, {0x38084289316bbd21ULL, 0x7afe278ee8988d02ULL}},
    {1372, true, {0x360637dfc0c868ccULL, 0xc02d85761dd87c6bULL}},
    {1358, true, {0x342159a012b568bbULL, 0x43ac99bb127358c1ULL}},
    {1344, true, {0x323775123e2e1169ULL, 0x656a0ad70d38ab0cULL}},
    {1331, true, {0x306bf741317c59f5ULL, 0x78749961ffff421fULL}},
    {1317, true, {0x2e7815258d44c5efULL, 0x7b06495504cf1f29ULL}},
    {1304, true, {0x2ca31fc8cef74dcaULL, 0x44f1db913d310e97ULL}},
    {1291, true, {0x2ac9778e2911fb36ULL, 0x1b88b1c023b483bdULL}},
    {1279, true, {0x290ffe0cfe243779ULL, 0xebab1cbdd7ee754bULL}},
    {1266, true, {0x272d0789539d3364ULL, 0x2a048025510f8621ULL}},
    {1254, true, {0x256acb9666276befULL, 0xf65b54cd32df783aULL}},
    {1242, true, {0x23a43b5a52ac64d1ULL, 0x796de57c93490a0eULL}},
    {1231, true, {0x21ffac80fcf63848ULL, 0x412d58b67f5f637dULL}},
    {1219, true, {0x2030935c9107e87dULL, 0x9f3e49b2cc9bfa4aULL}},
    {1208, true, {0x1e840be74e6a4cc7ULL, 0xc9f3d51defc383f2ULL}},
    {1197, true, {0x1cd398e83e815f5cULL, 0xde492c83956db7e7ULL}},
    {1186, true, {0x1b1f27d7bd7a7f8cULL, 0xc14f52aa31a0465cULL}},
    {1176, true, {0x198edd077e70df02ULL, 0xface8ca9172b7f30ULL}},
    {1165, true, {0x17d29766135ca638ULL, 0x74536651559239c4ULL}},
    {1155, true, {0x163b0d6a3e394562ULL, 0x753e2bf65342cd06ULL}},
    {1145, true, {0x149ff833e157e141ULL, 0xeb0d74bc6b3f8b3eULL}},
    {1135, true, {0x130147d856ba34f1ULL, 0xea80edb6bdb2fbdaULL}},
    {1125, true, {0x115eec00ca7bc995ULL, 0x5712dc05d8aad19eULL}},
    {1116, true, {0x0fe3350785805248ULL, 0x269a31ca846f37fbULL}},
    {1106, true, {0x0e39b19289dea74cULL, 0xb7cb5afe19cf605bULL}},
    {1097, true, {0x0cb76dd64e32b14eULL, 0x6d1308d4bcdf2cdfULL}},
    {1088, true, {0x0b31fb7d64898b3eULL, 0x6629c130a22bad62ULL}},
    {1079, true, {0x09a94cff4a5bd79aULL, 0x18d9222d53b739aaULL}},
    {1070, true, {0x081d547c6e42a624ULL, 0x3d35ea850d5af747ULL}},
    {1061, true, {0x068e03bb3ef063a4ULL, 0x69b138b82aef01d6ULL}},
    {1053, true, {0x052836ad15d03e73ULL, 0xfb833257a1d90431ULL}},
    {1044, true, {0x03926c7750a1f0ccULL, 0xcdd01ee2e9a76161ULL}},
    {1036, true, {0x0226c622f52f6189ULL, 0x76834d92222908d9ULL}},
    {1024, false, {0x0000000000000000ULL, 0x0000000000000000ULL}},
    {1024, false, {0x0000000000000000ULL, 0x0000000000000000ULL}},
    {1012, false, {0x022d443c414148a1ULL, 0x79268271cbde0f4cULL}},
    {1004, false, {0x03a475f892273f13ULL, 0x79b5cf7a8250a9efULL}},
    {997, false, {0x04ef3766e7c03ccdULL, 0x7ce773b4072d1844ULL}},
    {989, false, {0x066c140e36102555ULL, 0xcdc4c39762395d50ULL}},
    {982, false, {0x07bbde49422da758ULL, 0x4dcc96e6c77a5aa2ULL}},
    {975, false, {0x090e0f7aaf836102ULL, 0x4fdd8cba31391355ULL}},
    {967, false, {0x0a938d3c311507b4ULL, 0x2780bfaea9e9b423ULL}},
    {960, false, {0x0beb024b67dda633ULL, 0x9da288fc615a727eULL}},
    {953, false, {0x0d44fad36e4d65f5ULL, 0xebf22275c2d92933ULL}},
    {946, false, {0x0ea180512926a0bbULL, 0x59a5dae441067745ULL}},
    {940, false, {0x0fce4aee0e88b274ULL, 0x99596a8e2e84c8f4ULL}},
    {933, false, {0x112fa6f550f895d8ULL, 0x5f28cf0b611408e7ULL}},
    {926, false, {0x1293ac3dc1a66865ULL, 0xe5867f8bc229b91aULL}},
    {920, false, {0x13c6fb650cde50a1ULL, 0x644ac793db28c412ULL}},
    {913, false, {0x15300d796df3399eULL, 0x2517b8f596600385ULL}},
    {907, false, {0x1667c08270b90508ULL, 0x794e459f43e65659ULL}},
    {901, false, {0x17a18529635925a6ULL, 0x03f53f8a1aafdda8ULL}},
    {895, false, {0x18dd62821404a909ULL, 0x31a4c18f5c7bc569ULL}},
    {889, false, {0x1a1b5fc4e0b464dcULL, 0x206d02d0bc22e2e7ULL}},
    {883, false, {0x1b5b844fb4b3ef16ULL, 0x48fa455bcf138927ULL}},
    {877, false, {0x1c9dd7a70ed15ff8ULL, 0x14d712b32d04097fULL}},
    {871, false, {0x1de26177108d0371ULL, 0x5cd8945f9ead9f3eULL}},
    {865, false, {0x1f29299496a888acULL, 0xe54e4bc141c7f819ULL}},
    {859, false, {0x207237fe5b79e66fULL, 0xeb7bc6d88a15fc7eULL}},
    {854, false, {0x2186315dbfe780ecULL, 0xcdb092dce9aa120dULL}},
    {848, false, {0x22d380a6c7e2b0e4ULL, 0x6a1f00babcdb8b0aULL}},
    {843, false, {0x23eb112e790e8e30ULL, 0xfa5666eb6987513eULL}},
    {838, false, {0x25044b76bcc947d1ULL, 0xd5617ef45f78e0bcULL}},
    {832, false, {0x2657fdc6e1dcd0cbULL, 0x4492f1bc6b3e5771ULL}},
    {827, false, {0x2774f2c7f83f1ddfULL, 0x6013e109f9928564ULL}},
    {822, false, {0x2893a22bdefb0ed8ULL, 0xf6e1525422e85787ULL}},
    {817, false, {0x29b411588c92b494ULL, 0x2e48755d66c1acb2ULL}},
    {812, false, {0x2ad645cd6af1c939ULL, 0x3cd6715512f1784dULL}},
    {807, false, {0x2bfa4523f8679debULL, 0x5e92dc70018d2361ULL}},
    {802, false, {0x2d2015106da1aa0eULL, 0x9e6bca777045b200ULL}},
    {797, false, {0x2e47bb6268d6ca2aULL, 0x87a537040e961a09ULL}},
    {792, false, {0x2f713e059e555a63ULL, 0xe278bad54ec9e6cfULL}},
    {787, false, {0x309ca3028ea891f1ULL, 0x275fbd427a65f1afULL}},
    {783, false, {0x318d866bb172cb63ULL, 0x622a58181312c7b7ULL}},
    {778, false, {0x32bc5f36a3e09c5eULL, 0x4cd9b08e72b3dd46ULL}},
    {773, false, {0x33ed2bdf77a1dd3dULL, 0x30f5deaa74ed068bULL}},
    {769, false, {0x34e26f0f5b2f4970ULL, 0x39cb24bf48fccbf5ULL}},
    {764, false, {0x3616cfe9e8d01feaULL, 0x1ec47c7145831457ULL}},
    {760, false, {0x370ef8af6360dfdfULL, 0xc4ce7959dfb11374ULL}},
    {755, false, {0x38470381175e9d3bULL, 0xa3b43ce374dcc574ULL}},
    {751, false, {0x39422396554b8a87ULL, 0xf1b8ea95639d4dc4ULL}},
    {747, false, {0x3a3e9affd7f0cffbULL, 0x0288da0c3a7ec114ULL}},
    {743, false, {0x3b3c6d6d704b6147ULL, 0xad4dac7e79b520e7ULL}},
    {738, false, {0x3c7ba22aca0fbbb1ULL, 0x4550d76c0b6cc9a9ULL}},
    {734, false, {0x3d7c8f2c1c7810ffULL, 0xc9ca4d0c4beb4d2fULL}},
    {730, false, {0x3e7ee39836c53705ULL, 0x9b83831a00f6f257ULL}},
    {726, false, {0x3f82a362366c8037ULL, 0x350210b9a7655258ULL}},
    {722, false, {0x4087d28dfb2febb8ULL, 0xae4cceb0f621941bULL}},
    {718, false, {0x418e753086757e5eULL, 0x03905a5e825483edULL}},
    {714, false, {0x42968f705d486358ULL, 0x346c33f8509ba792ULL}},
    {710, false, {0x43a02585ed1acfe4ULL, 0x1bb5518bbd54a319ULL}},
    {707, false, {0x446851ee9d194eeeULL, 0xc576a0016c68b33aULL}},
    {703, false, {0x45748b1948ab61ecULL, 0x76079b9862da9559ULL}},
    {699, false, {0x46824c1488ef2bf4ULL, 0x4dfefea84287a5edULL}},
    {695, false, {0x4791995fa5f610f5ULL, 0x0ecd25134fa746f1ULL}},
    {692, false, {0x485e1a2c30df9ea9ULL, 0x77a639bfdd27aeb3ULL}},
    {688, false, {0x497028118efabeb7ULL, 0xd7220e04ebb0e2a4ULL}},
    {684, false, {0x4a83cf0d01c16e3cULL, 0xb71b554e74851c3dULL}},
};

/* e^(k / 32) and e^(k / 32) - 1 for k = -22 to 22, as fractions with 127
 * bits after the point; the second is signed. Generated with 140-digit
 * decimal arithmetic. */
static const struct {
    X87Fix exp, expm1;
    bool neg;
} x87f_exp_table[45] = {
    {{0x405cc8ff640081b0ULL, 0x8c1550c28b4ef1c1ULL},
     {0x3fa337009bff7e4fULL, 0x73eaaf3d74b10e3fULL}, true},
    {{0x4267d07fef9600dfULL, 0x4914fc5f75edc5f4ULL},
     {0x3d982f801069ff20ULL, 0xb6eb03a08a123a0cULL}, true},
    {{0x4483724d264f9eacULL, 0xac52e8bcae357c2aULL},
     {0x3b7c8db2d9b06153ULL, 0x53ad174351ca83d6ULL}, true},
    {{0x46b035524b036f6eULL, 0xb4648d1b963278a6ULL},
     {0x394fcaadb4fc9091ULL, 0x4b9b72e469cd875aULL}, true},
    {{0x48eea4c3055a2bffULL, 0x24f65e01ef2e2acfULL},
     {0x37115b3cfaa5d400ULL, 0xdb09a1fe10d1d531ULL}, true},
    {{0x4b3f503e2f72b7aaULL, 0x939bb77f49750b5eULL},
     {0x34c0afc1d08d4855ULL, 0x6c644880b68af4a2ULL}, true},
    {{0x4da2cbf1be5827f9ULL, 0xeb3ad1aa9866ebb4ULL},
     {0x325d340e41a7d806ULL, 0x14c52e556799144cULL}, true},
    {{0x5019b0bfce449bb9ULL, 0x5bf9384750a6a87eULL},
     {0x2fe64f4031bb6446ULL, 0xa406c7b8af595782ULL}, true},
    {{0x52a49c64dbf42358ULL, 0x913ab68a53e1625eULL},
     {0x2d5b639b240bdca7ULL, 0x6ec54975ac1e9da2ULL}, true},
    {{0x5544319f34964255ULL, 0xcbb057fb20f43855ULL},
     {0x2abbce60cb69bdaaULL, 0x344fa804df0bc7abULL}, true},
    {{0x57f91857a63a3aa9ULL, 0xec6dc02611213ba2ULL},
     {0x2806e7a859c5c556ULL, 0x13923fd9eedec45eULL}, true},
    {{0x5ac3fdcb7ae27389ULL, 0x5029a28fcff8762dULL},
     {0x253c0234851d8c76ULL, 0xafd65d70300789d3ULL}, true},
    {{0x5da594b7c8bdf84dULL, 0x117dd51383bdc2a5ULL},
     {0x225a6b48374207b2ULL, 0xee822aec7c423d5bULL}, true},
    {{0x609e9586225c57a5ULL, 0x3455273f7cfd2984ULL},
     {0x1f616a79dda3a85aULL, 0xcbaad8c08302d67cULL}, true},
    {{0x63afbe7ab2082ba1ULL, 0xa0ae5e4eb1b479ddULL},
     {0x1c5041854df7d45eULL, 0x5f51a1b14e4b8623ULL}, true},
    {{0x66d9d3e3cbcf5eaeULL, 0x40244ed6f6bcd75eULL},
     {0x19262c1c3430a151ULL, 0xbfdbb129094328a2ULL}, true},
    {{0x6a1da04b021def01ULL, 0x64eec82915df2e0fULL},
     {0x15e25fb4fde210feULL, 0x9b1137d6ea20d1f1ULL}, true},
    {{0x6d7bf4a7c930989eULL, 0xafebeb852f6ababfULL},
     {0x12840b5836cf6761ULL, 0x5014147ad0954541ULL}, true},
    {{0x70f5a893b608861eULL, 0x1f58934f97aea57dULL},
     {0x0f0a576c49f779e1ULL, 0xe0a76cb068515a83ULL}, true},
    {{0x748b9a8065f00acdULL, 0x5184250eee9c4e99ULL},
     {0x0b74657f9a0ff532ULL, 0xae7bdaf11163b167ULL}, true},
    {{0x783eafef1c0a8f39ULL, 0x78c7f81824d62ebfULL},
     {0x07c15010e3f570c6ULL, 0x873807e7db29d141ULL}, true},
    {{0x7c0fd5aa22d75e45ULL, 0x2c02afe5dd89cd74ULL},
     {0x03f02a55dd28a1baULL, 0xd3fd501a2276328cULL}, true},
    {{0x8000000000000000ULL, 0x0000000000000000ULL},
     {0x0000000000000000ULL, 0x0000000000000000ULL}, false},
    {{0x84102b00893f64c7ULL, 0x05e841d5d4064bd3ULL},
     {0x04102b00893f64c7ULL, 0x05e841d5d4064bd3ULL}, false},
    {{0x88415abbe9a76beaULL, 0xd8d00cf112e4d4a9ULL},
     {0x08415abbe9a76beaULL, 0xd8d00cf112e4d4a9ULL}, false},
    {{0x8c949b83a7066b44ULL, 0x9e8c66dd40755e15ULL},
     {0x0c949b83a7066b44ULL, 0x9e8c66dd40755e15ULL}, false},
    {{0x910b022db7ae67ceULL, 0x76b441c27035c6a1ULL},
     {0x110b022db7ae67ceULL, 0x76b441c27035c6a1ULL}, false},
    {{0x95a5ac59b963ca80ULL, 0x9bb3e062cebec9a5ULL},
     {0x15a5ac59b963ca80ULL, 0x9bb3e062cebec9a5ULL}, false},
    {{0x9a65c0b85ac1a96aULL, 0x7062465be33249a3ULL},
     {0x1a65c0b85ac1a96aULL, 0x7062465be33249a3ULL}, false},
    {{0x9f4c6f5508ee5d51ULL, 0xbbdee0206028ab6cULL},
     {0x1f4c6f5508ee5d51ULL, 0xbbdee0206028ab6cULL}, false},
    {{0xa45af1e1f40c333bULL, 0x3de1db4dd55f29a7ULL},
     {0x245af1e1f40c333bULL, 0x3de1db4dd55f29a7ULL}, false},
    {{0xa9928c067d67bb65ULL, 0x16cc14c91b4fdb27ULL},
     {0x29928c067d67bb65ULL, 0x16cc14c91b4fdb27ULL}, false},
    {{0xaef48bb022ffa9daULL, 0x89923298baa201e1ULL},
     {0x2ef48bb022ffa9daULL, 0x89923298baa201e1ULL}, false},
    {{0xb4824965fca1967eULL, 0xd7cc08291bd3a598ULL},
     {0x34824965fca1967eULL, 0xd7cc08291bd3a598ULL}, false},
    {{0xba3d289edf7b5311ULL, 0xa3c5b2cd849202e3ULL},
     {0x3a3d289edf7b5311ULL, 0xa3c5b2cd849202e3ULL}, false},
    {{0xc026981a3daa2e5dULL, 0x65cddb8c44a5eceaULL},
     {0x4026981a3daa2e5dULL, 0x65cddb8c44a5eceaULL}, false},
    {{0xc640123bd8007ee1ULL, 0x26da076c298885f8ULL},
     {0x4640123bd8007ee1ULL, 0x26da076c298885f8ULL}, false},
    {{0xcc8b1d6a58ee609bULL, 0x8c7b829a74501497ULL},
     {0x4c8b1d6a58ee609bULL, 0x8c7b829a74501497ULL}, false},
    {{0xd3094c70f034de4bULL, 0x96ff7d5b6f99fcd9ULL},
     {0x53094c70f034de4bULL, 0x96ff7d5b6f99fcd9ULL}, false},
    {{0xd9bc3ee407caf517ULL, 0x6670eb831541ab60ULL},
     {0x59bc3ee407caf517ULL, 0x6670eb831541ab60ULL}, false},
    {{0xe0a5a1892b223221ULL, 0x955289dd211002f6ULL},
     {0x60a5a1892b223221ULL, 0x955289dd211002f6ULL}, false},
    {{0xe7c72ec23ac545bfULL, 0x66c74a26eccc4bb2ULL},
     {0x67c72ec23ac545bfULL, 0x66c74a26eccc4bb2ULL}, false},
    {{0xef22aefc071e02e5ULL, 0x44bd8397b6d52de3ULL},
     {0x6f22aefc071e02e5ULL, 0x44bd8397b6d52de3ULL}, false},
    {{0xf6b9f9206e0a0fc3ULL, 0xabd8e26ffed26645ULL},
     {0x76b9f9206e0a0fc3ULL, 0xabd8e26ffed26645ULL}, false},
    {{0xfe8ef30c17c644e9ULL, 0x61db684632cb9121ULL},
     {0x7e8ef30c17c644e9ULL, 0x61db684632cb9121ULL}, false},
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
 * bits shifted out jammed into the last. The product of the low halves
 * reaches only the jammed bit, which it sets exactly when both are
 * nonzero. */
static inline X87Fix x87f_mul(X87Fix a, X87Fix b)
{
    uint64_t hh0, hh1, hl0, hl1, lh0, lh1, p1, p2, c;
    X87Fix r;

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

/* (a + b) or (a - b) for fractions; the caller keeps the result in
 * [0, 2). */
static inline X87Fix x87f_add(X87Fix a, X87Fix b, bool subtract)
{
    X87Fix r;

    if (subtract) {
        sub128(a.hi, a.lo, b.hi, b.lo, &r.hi, &r.lo);
    } else {
        add128(a.hi, a.lo, b.hi, b.lo, &r.hi, &r.lo);
    }
    return r;
}

/* The powers of a series argument z in [0, 1), as fractions. */
typedef struct X87Powers {
    X87Fix z, z2, z4;
} X87Powers;

static X87Powers x87f_powers(X87Wide z)
{
    X87Powers p = { { 0, 0 }, { 0, 0 }, { 0, 0 } };

    if (!x87w_is_zero(z)) {
        /* z = (hi:lo) * 2^(exp - 127) with exp <= -1 */
        shift128RightJamming(z.hi, z.lo, -z.exp, &p.z.hi, &p.z.lo);
    }
    p.z2 = x87f_mul(p.z, p.z);
    p.z4 = x87f_mul(p.z2, p.z2);
    return p;
}

/*
 * The sum of c[i * step] * z^i over i < n in fixed point, with the terms of
 * odd i subtracted when alternate is set. The series must decrease, so
 * every partial sum stays in [0, 2). Bits lost along the way are jammed
 * into the last one.
 *
 * The terms are split by i mod 4 into four Horner chains in z^4, which the
 * processor runs side by side: a single chain waits on each product. With
 * an alternating series each chain's terms share one sign, so the chains
 * only add: P = (Q0 + z^2 Q2) - z (Q1 + z^2 Q3).
 *
 * Below 2^-64, z leaves the sum within a few units of its first term, and
 * which side of it the sum lies on decides the rounding. A single chain
 * keeps the bits jammed into each product on the side of the term they
 * belong to; the split chains would add them all, so they take over only
 * from 2^-64.
 */
static inline X87Fix x87f_series(const X87Fix *c, int n, int step,
                                 const X87Powers *p, bool alternate)
{
    const int top = (n - 1) / 4;
    X87Fix q[4], a, b;

    if (!p->z.hi) {
        X87Fix s = c[(n - 1) * step];

        for (int i = n - 2; i >= 0; i--) {
            s = x87f_add(c[i * step], x87f_mul(s, p->z), alternate);
        }
        return s;
    }

    for (int j = 0; j < 4; j++) {
        const int i = 4 * top + j;

        q[j] = i < n ? c[i * step] : (X87Fix){ 0, 0 };
    }
    for (int m = top - 1; m >= 0; m--) {
        for (int j = 0; j < 4; j++) {
            q[j] = x87f_add(c[(4 * m + j) * step], x87f_mul(q[j], p->z4),
                            false);
        }
    }
    a = x87f_add(q[0], x87f_mul(q[2], p->z2), false);
    b = x87f_add(q[1], x87f_mul(q[3], p->z2), false);
    return x87f_add(a, x87f_mul(b, p->z), alternate);
}

static inline X87Wide x87w_from_fix(X87Fix f)
{
    X87Wide r = { f.hi, f.lo, 0, false };

    return x87w_normalize(r);
}

static X87Wide x87w_series(const X87Fix *c, int n, int step, X87Wide z,
                           bool alternate)
{
    const X87Powers p = x87f_powers(z);

    return x87w_from_fix(x87f_series(c, n, step, &p, alternate));
}

/*
 * The sum of c[i] * z^i over i < n for a small fraction z, with the terms
 * of odd i subtracted when alternate is set, by Horner's rule. A rounding
 * error in the partial sum of the terms from i on reaches the result times
 * z^i, so those from i = cheap on keep only their top 64 bits.
 */
static X87Fix x87f_series_short(const X87Fix *c, int n, int cheap, X87Fix z,
                                bool alternate)
{
    uint64_t s = c[n - 1].hi, h, l;
    X87Fix r;
    int i;

    for (i = n - 2; i >= cheap; i--) {
        mulu64(&l, &h, s, z.hi);
        /* the product in units of 2^-63 */
        h = (h << 1) | (l >> 63);
        s = alternate ? c[i].hi - h : c[i].hi + h;
    }
    r.hi = s;
    r.lo = 0;
    for (; i >= 0; i--) {
        r = x87f_add(c[i], x87f_mul(r, z), alternate);
    }
    return r;
}

/* log(1 + f) / f for |f| <= 2^-7: the sum of (-f)^i / (i + 1) over i < 18
 * reaches 2^-122, and the terms from i = 9 on need only 64 bits. */
static inline X87Fix x87f_log1p_ratio(X87Fix f, bool f_neg)
{
    return x87f_series_short(x87f_inv_int, 18, 9, f, !f_neg);
}

/*
 * e^y - 1 for |y| <= ln 2: with k = round(32 y) and b = y - k / 32,
 * (e^(k / 32) - 1) + e^(k / 32) * (e^b - 1). For |b| <= 2^-6, e^b - 1 is b
 * times the sum of b^i / (i + 1)! over i < 15, which reaches 2^-122; the
 * terms from i = 11 on need only 64 bits. At k = 0 there is nothing to
 * cancel, and a tiny y keeps its relative precision.
 */
static X87Wide x87w_expm1(X87Wide y)
{
    X87Fix yf = { 0, 0 }, bf;
    X87Wide b, r, t;
    int k = 0;

    if (x87w_is_zero(y)) {
        return y;
    }
    shift128RightJamming(y.hi, y.lo, -y.exp, &yf.hi, &yf.lo);
    if (y.exp >= -6) {
        /* 32 |y| in units of 2^-63, rounded to the nearest integer */
        k = (int)((yf.hi + (1ULL << 57)) >> 58);
    }
    if (!k) {
        return x87w_mul(y, x87w_from_fix(x87f_series_short(
                               x87f_inv_fact + 1, 15, 11, yf, y.neg)));
    }
    /* b = |y| - k / 32, exactly */
    b.neg = y.neg;
    if (yf.hi >= (uint64_t)k << 58) {
        sub128(yf.hi, yf.lo, (uint64_t)k << 58, 0, &bf.hi, &bf.lo);
    } else {
        sub128((uint64_t)k << 58, 0, yf.hi, yf.lo, &bf.hi, &bf.lo);
        b.neg = !b.neg;
    }
    b.hi = bf.hi;
    b.lo = bf.lo;
    b.exp = 0;
    b = x87w_normalize(b);
    if (y.neg) {
        k = -k;
    }
    t = x87w_mul(b, x87w_from_fix(x87f_series_short(x87f_inv_fact + 1, 15, 11,
                                                    bf, b.neg)));
    r = x87w_from_fix(x87f_exp_table[k + 22].expm1);
    r.neg = x87f_exp_table[k + 22].neg;
    return x87w_add(r, x87w_mul(x87w_from_fix(x87f_exp_table[k + 22].exp), t));
}

/* 2^x - 1 for |x| <= 1. */
static X87Wide x87w_f2xm1(X87Wide x)
{
    return x87w_expm1(x87w_mul(x, x87w_ln2));
}

/* log2(1 + f) for |f| <= 2^-7: f is exact, so a tiny f keeps its
 * relative precision; the series needs it only as a fraction. */
static X87Wide x87w_log2_small(X87Wide f)
{
    X87Fix ff = { 0, 0 };
    X87Wide r;

    if (x87w_is_zero(f)) {
        return f;
    }
    shift128RightJamming(f.hi, f.lo, -f.exp, &ff.hi, &ff.lo);
    r = x87w_mul(f, x87w_from_fix(x87f_log1p_ratio(ff, f.neg)));
    return x87w_mul(r, x87w_inv_ln2);
}

/*
 * log2(m) for a fraction m in [0.5, 1.5) with no set bits below 2^-75:
 * log2(m r) - log2(r), with r a short reciprocal from the table that makes
 * f = m r - 1 exact and at most 2^-7. Next to 1, r is 1 and there is no
 * cancellation.
 */
static X87Wide x87w_log2_fraction(X87Fix m)
{
    /* j = floor((m - 0.5) * 128) */
    const int j = (int)(((m.hi - (1ULL << 62)) >> 56) & 127);
    const uint64_t rj = x87f_log2_table[j].r;
    uint64_t h1, l1, h0, l0, s1, s2, yh, yl;
    X87Wide f, l;

    /* y = m * rj / 2^10 as a fraction, exactly */
    mulu64(&l1, &h1, m.hi, rj);
    mulu64(&l0, &h0, m.lo, rj);
    s1 = l1 + h0;
    s2 = h1 + (s1 < h0);
    yl = (l0 >> 10) | (s1 << 54);
    yh = (s1 >> 10) | (s2 << 54);
    /* f = y - 1 */
    f.exp = 0;
    f.neg = yh < (1ULL << 63);
    if (f.neg) {
        sub128(1ULL << 63, 0, yh, yl, &f.hi, &f.lo);
    } else {
        sub128(yh, yl, 1ULL << 63, 0, &f.hi, &f.lo);
    }
    f = x87w_normalize(f);
    if (rj == 1024) {
        return x87w_log2_small(f);
    }
    l = x87w_from_fix(x87f_log2_table[j].log2);
    l.neg = x87f_log2_table[j].neg;
    return x87w_add(l, x87w_log2_small(f));
}

/* log2(x) for x > 0 with a 64-bit significand: x = 2^e * m with m in
 * [0.75, 1.5). */
static X87Wide x87w_log2(X87Wide x)
{
    int e = x.exp;
    /* the significand is m in [1, 2) as a fraction */
    X87Fix m = { x.hi, x.lo };

    if (m.hi >= 0xc000000000000000ULL) {
        m.lo = (m.lo >> 1) | (m.hi << 63);
        m.hi >>= 1;
        e++;
    }
    return x87w_add(x87w_from_int(e), x87w_log2_fraction(m));
}

/* log2(1 + x) for |x| < 1 - sqrt(2) / 2 with a 64-bit significand. */
static X87Wide x87w_log2p1(X87Wide x)
{
    const X87Fix one = { 1ULL << 63, 0 };
    X87Fix ax;

    if (x87w_is_zero(x) || x.exp < -7) {
        return x87w_log2_small(x);
    }
    shift128RightJamming(x.hi, x.lo, -x.exp, &ax.hi, &ax.lo);
    return x87w_log2_fraction(x87f_add(one, ax, x.neg));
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

/* Both at once, from one set of powers of r^2. */
static void x87w_sincos_reduced(X87Wide r, X87Wide *s, X87Wide *c)
{
    const X87Powers p = x87f_powers(x87w_mul(r, r));
    X87Fix fs = x87f_series(x87f_inv_fact + 1, 15, 2, &p, true);
    X87Fix fc = x87f_series(x87f_inv_fact, 15, 2, &p, true);

    *s = x87w_mul(r, x87w_from_fix(fs));
    *c = x87w_from_fix(fc);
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
