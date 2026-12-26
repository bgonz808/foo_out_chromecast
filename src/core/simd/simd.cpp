#include "core/simd/simd.h"

#include <atomic>

#if FOC_SIMD_HAVE_VARIANTS
#include <Windows.h>
#endif

namespace foc::simd {
namespace {

// What was asked for through request (tests, tools), or else the best set this processor has.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a process-wide test switch
std::atomic<InstructionSet> g_requested{InstructionSet::Best};

}  // namespace

void request(InstructionSet set) noexcept {
  g_requested.store(set, std::memory_order_relaxed);
}

InstructionSet in_use() noexcept {
#if FOC_SIMD_HAVE_VARIANTS
  static const bool has_avx2 = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != FALSE;
  static const bool has_sse41 = IsProcessorFeaturePresent(PF_SSE4_1_INSTRUCTIONS_AVAILABLE) != FALSE;
  const InstructionSet requested = g_requested.load(std::memory_order_relaxed);
  if (has_avx2 && (requested == InstructionSet::Best || requested == InstructionSet::Avx2)) {
    return InstructionSet::Avx2;
  }
  if (has_sse41 && requested != InstructionSet::Baseline) {
    return InstructionSet::Sse41;
  }
#endif
  return InstructionSet::Baseline;
}

}  // namespace foc::simd
