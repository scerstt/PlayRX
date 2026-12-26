// Local Play RX build compatibility: the HDZero and fpvDROID vector kernels use Clang's __builtin_shufflevector,
// which GCC (11 on the Ubuntu 22.04 WSL target) does not provide. GCC has __builtin_shuffle with an integer mask
// vector; for the 16-byte, four-lane vectors used by those kernels this macro maps one to the other. Included from
// both third_party/kepyur/native/dsp/hdz/vec.h and third_party/fpvdroid/native/dsp/vec.h. Clang keeps its builtin.
#pragma once
#include <cstdint>

#if defined(__GNUC__) && !defined(__clang__)
namespace arx_gcc_shuffle {
typedef std::int32_t mask4 __attribute__((vector_size(16)));
template <int... I, typename V>
inline V sv(V a, V b) {
  mask4 m = {I...};
  return __builtin_shuffle(a, b, m);
}
}  // namespace arx_gcc_shuffle
#define __builtin_shufflevector(a, b, ...) ::arx_gcc_shuffle::sv<__VA_ARGS__>((a), (b))
#endif