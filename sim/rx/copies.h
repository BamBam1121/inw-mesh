// Every copy checked against the size of what it goes to and comes from, where the compiler
// knows it: one past the end stops the test instead of passing unseen.
#pragma once
#include <string.h>
#include <stddef.h>
#ifdef __cplusplus
#include <cstring>
#include <string>
#include <algorithm>
#include <functional>
extern "C" void rxOver(const char* file, int line, size_t n, size_t dst, size_t src);
static inline void* rxCopy(void* d, const void* s, size_t n, size_t dn, size_t sn, const char* f, int l) {
  if (n > dn || n > sn) rxOver(f, l, n, dn, sn);
  return __builtin_memcpy(d, s, n);
}
#define memcpy(d, s, n) rxCopy((void*)(d), (const void*)(s), n, __builtin_object_size(d, 1), __builtin_object_size(s, 1), __FILE__, __LINE__)
#endif
