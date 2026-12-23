// Crypto's own random numbers, which only its key making asks for (MeshCore makes keys from its own).
#include <RNG.h>
#include <stdlib.h>
RNGClass::RNGClass() {}
RNGClass::~RNGClass() {}
void RNGClass::rand(uint8_t* d, size_t n) { while (n--) *d++ = (uint8_t)::rand(); }
RNGClass RNG;
