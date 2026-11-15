#pragma once

#include <cstdint>
#include <cstdlib>

namespace WineNX::FEX {

// The alias window of a fixed-low 32-bit game (low_window.c): the runtime passes
// log2 of its base, 32 or more, in WINE_NX_FEX_WINDOW_SHIFT; 0 means no window.
inline uint8_t AliasWindowShift() {
  const char* value = std::getenv("WINE_NX_FEX_WINDOW_SHIFT");
  if (!value) {
    return 0;
  }
  char* end;
  const unsigned long shift = std::strtoul(value, &end, 10);
  return *end == '\0' && shift >= 32 && shift <= 46 ? static_cast<uint8_t>(shift) : 0;
}

inline uint64_t AliasWindowBase() {
  static const uint64_t Base = AliasWindowShift() ? uint64_t(1) << AliasWindowShift() : 0;
  return Base;
}

// log2 of how far the window reaches among the guest's addresses, in
// WINE_NX_FEX_WINDOW_BITS: 27 (128 MiB) unless a larger image needs up to 30
// (1 GiB, low_window.h).
inline uint8_t AliasWindowBits() {
  const char* value = std::getenv("WINE_NX_FEX_WINDOW_BITS");
  if (!value) {
    return 27;
  }
  char* end;
  const unsigned long bits = std::strtoul(value, &end, 10);
  return *end == '\0' && bits >= 27 && bits <= 30 ? static_cast<uint8_t>(bits) : 27;
}

inline uint64_t AliasWindowLimit() {
  static const uint64_t Limit = uint64_t(1) << AliasWindowBits();
  return Limit;
}

// Where FEX itself finds a 32-bit guest's address, its code included: below
// the window's limit that is the window, elsewhere the address as it is.
inline uint64_t AliasWindowHost(uint64_t Address) {
  return Address < AliasWindowLimit() ? Address + AliasWindowBase() : Address;
}

}
