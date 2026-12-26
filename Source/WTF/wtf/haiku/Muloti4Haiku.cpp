/*
 * Copyright 2026 RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */

// __muloti4 for clang builds on arm64 Haiku (built only there, see PlatformHaiku.cmake).
// clang lowers __builtin_mul_overflow on __int128 (JSC Temporal) to a call to
// compiler-rt's __muloti4. GCC expands it inline, so libgcc has no such function,
// and Haiku has no compiler-rt builtins. Same algorithm as compiler-rt's muloti4.c.
// Hidden, so libJavaScriptCore does not export it.
// shortcut: a private copy of one compiler-rt builtin; build compiler-rt builtins for
// Haiku (linked by clang's Haiku driver) when more are needed, then drop this file.

namespace {

struct MulResult {
    __int128 value;
    bool overflow;
};

constexpr MulResult multiply(__int128 a, __int128 b)
{
    constexpr int N = 128;
    constexpr __int128 MIN = static_cast<__int128>(static_cast<unsigned __int128>(1) << (N - 1));
    constexpr __int128 MAX = ~MIN;
    __int128 result = static_cast<__int128>(static_cast<unsigned __int128>(a) * static_cast<unsigned __int128>(b));
    if (a == MIN)
        return { result, b != 0 && b != 1 };
    if (b == MIN)
        return { result, a != 0 && a != 1 };
    __int128 sa = a >> (N - 1), absA = (a ^ sa) - sa;
    __int128 sb = b >> (N - 1), absB = (b ^ sb) - sb;
    if (absA < 2 || absB < 2)
        return { result, false };
    if (sa == sb)
        return { result, absA > MAX / absB };
    return { result, absA > MIN / -absB };
}

constexpr bool overflows(__int128 a, __int128 b) { return multiply(a, b).overflow; }
constexpr bool exact(__int128 a, __int128 b) { auto r = multiply(a, b); return !r.overflow && r.value == a * b; }

constexpr __int128 max128 = static_cast<__int128>(~static_cast<unsigned __int128>(0) >> 1);
constexpr __int128 min128 = -max128 - 1;
constexpr __int128 two63 = static_cast<__int128>(1) << 63;
constexpr __int128 two64 = static_cast<__int128>(1) << 64;

static_assert(exact(3, 4) && exact(-3, 4) && exact(max128, 1) && exact(min128, 1));
static_assert(exact(two63, two63) && exact(-two63, two64));
static_assert(overflows(max128, 2) && overflows(min128, -1) && overflows(two64, two63));

} // namespace

extern "C" __attribute__((visibility("hidden"))) __int128 __muloti4(__int128 a, __int128 b, int* overflow)
{
    auto r = multiply(a, b);
    *overflow = r.overflow;
    return r.value;
}
