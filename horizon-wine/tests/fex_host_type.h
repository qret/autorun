// SPDX-License-Identifier: MIT
// The FEXCore tests run on the FEX-2609 source (the DLL repository's,
// check-fex-core.sh) and on FEX-2611.1 (our builds', scripts/wsl-test-fex.sh).
// What differs between the two for them: FEX-2611 moved the host type into
// HostFeatures::ProcessFeatures, and its CodeBuffer takes whether to name its
// mapping before the cache limit.
#pragma once
#include <FEXCore/Core/HostFeatures.h>
#include <cstddef>
#include <optional>
#include <type_traits>

template<typename Features>
static void fex_test_host_wow64(Features& features) {
  if constexpr (requires { features.ProcessFeatures.HostType; }) {
    features.ProcessFeatures.HostType = FEXCore::HostFeatures::HostTypeEnum::Wow64;
  } else {
    features.HostType = FEXCore::HostFeatures::HostTypeEnum::Wow64;
  }
}

template<typename Buffer>
static Buffer& fex_test_code_buffer(std::optional<Buffer>& buffer, size_t size) {
  if constexpr (std::is_constructible_v<Buffer, size_t>) {
    buffer.emplace(size);
  } else {
    buffer.emplace(size, true);
  }
  return *buffer;
}
