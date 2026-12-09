// FEXCore counts in a thread's block (FEXCore::SHMStats::ThreadStats) where
// the runtime reads it for [FEXSTAT] (fex/thread-stats-to-the-runtime.patch,
// source/fex_unix.c): a block compiled, a lookup that missed L1, the lookup
// cache's locks and an x87 operation in an 80-bit helper each move their
// counter, and a thread without a block counts nothing. The block is laid out
// as fex/unixlib.h has it.
#include "fex_host_type.h"
#include "Interface/Core/LookupCache.h"
#include "unixlib.h"
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/SHMStats.h>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

static_assert(sizeof(FEXCore::SHMStats::ThreadStats) == sizeof(wine_nx_fex_thread_stats));
// The read lock is timed in the lookups the runtime scales by.
static_assert(FEXCore::SHMStats::HorizonReadLockSample == WINE_NX_FEX_STAT_READ_LOCK_SAMPLE);
#define AT(Field, Index)                                    \
  static_assert(offsetof(FEXCore::SHMStats::ThreadStats, Field) == \
                offsetof(wine_nx_fex_thread_stats, counters) + (Index) * sizeof(uint64_t))
AT(AccumulatedJITTime, WINE_NX_FEX_STAT_JIT_TIME);
AT(AccumulatedSignalTime, WINE_NX_FEX_STAT_SIGNAL_TIME);
AT(AccumulatedSIGBUSCount, WINE_NX_FEX_STAT_SIGBUS);
AT(AccumulatedSMCCount, WINE_NX_FEX_STAT_SMC);
AT(AccumulatedFloatFallbackCount, WINE_NX_FEX_STAT_FLOAT_FALLBACK);
AT(AccumulatedCacheMissCount, WINE_NX_FEX_STAT_CACHE_MISS);
AT(AccumulatedCacheReadLockTime, WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME);
AT(AccumulatedCacheWriteLockTime, WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME);
AT(AccumulatedJITCount, WINE_NX_FEX_STAT_JIT_COUNT);
#undef AT

static void check(bool condition, const char* message) {
  if (!condition) {
    fprintf(stderr, "FEX thread stats: %s\n", message);
    std::exit(1);
  }
}

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override {
    std::abort();
  }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t address) override {
    return {address & ~4095ULL, (address & ~4095ULL) + 4096, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
  void MarkOvercommitRange(uint64_t, uint64_t) override {}
  void UnmarkOvercommitRange(uint64_t, uint64_t) override {}
};

static void evict_l1(FEXCore::LookupCache& cache, uint64_t address) {
  auto entries = reinterpret_cast<FEXCore::LookupCache::LookupCacheEntry*>(cache.GetL1Pointer());
  entries[address & (cache.GetScaledL1PointerMask() / sizeof(*entries))].GuestCode = 0;
}

int main() {
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "0");
  // Full precision: x87 arithmetic goes through the 80-bit soft-float helpers.
  FEXCore::Config::Set(FEXCore::Config::CONFIG_X87REDUCEDPRECISION, "0");
  LogMan::Throw::InstallHandler([](const char* message) {
    fprintf(stderr, "%s\n", message);
    std::abort();
  });
  FEXCore::HostFeatures features {};
  features.DCacheLineLog2 = 4;
  fex_test_host_wow64(features);
  features.CPUMIDRs.assign(4, 0x411fd071);
  Syscalls syscalls;
  FEXCore::SignalDelegator signals;
  auto context = FEXCore::Context::Context::CreateNewContext(features);
  context->SetSignalDelegator(&signals);
  context->SetSyscallHandler(&syscalls);
  context->EnableExitOnHLT();
  check(context->InitCore(), "core initialization failed");
  auto* counted = context->CreateThread();
  auto* uncounted = context->CreateThread();
  // As StatAlloc gives it on Horizon: zeroed, two cache lines of its own.
  auto* stats = static_cast<FEXCore::SHMStats::ThreadStats*>(std::aligned_alloc(64, 128));
  memset(stats, 0, sizeof(*stats));
  counted->ThreadStats = stats;
  const auto* view = reinterpret_cast<const wine_nx_fex_thread_stats*>(stats);

  // Lookups: each one that misses L1 counts once; the read lock it takes is
  // timed in one of HorizonReadLockSample, the one whose count before it is a
  // multiple of the sample. From 1, the next 63 are not timed at all.
  auto& cache = *counted->LookupCache;
  const uint64_t block = 0x31001000;
  const std::array<uint64_t, 1> pages {block & ~4095ULL};
  cache.AddBlockMapping(counted, block, pages, reinterpret_cast<void*>(0x12340));
  const auto lookup = [&] {
    evict_l1(cache, block);
    check(cache.FindBlock(counted, block) == 0x12340, "lookup returned the wrong block");
  };
  stats->AccumulatedCacheMissCount = 1;
  for (unsigned i = 1; i < FEXCore::SHMStats::HorizonReadLockSample; ++i) {
    lookup();
  }
  check(view->counters[WINE_NX_FEX_STAT_CACHE_MISS] == FEXCore::SHMStats::HorizonReadLockSample, "an L1 miss was not counted once");
  check(view->counters[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] == 0, "a lookup between samples was timed");
  const unsigned lookups = FEXCore::SHMStats::HorizonReadLockSample * 400;
  for (unsigned i = 0; i < lookups; ++i) {
    lookup();
  }
  check(view->counters[WINE_NX_FEX_STAT_CACHE_MISS] == FEXCore::SHMStats::HorizonReadLockSample + lookups,
        "an L1 miss was not counted once");
  check(view->counters[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] > 0, "no sampled lookup was timed");
  stats->AccumulatedCacheMissCount = lookups;
  check(cache.FindBlock(counted, block) == 0x12340, "L1 lookup failed");
  check(view->counters[WINE_NX_FEX_STAT_CACHE_MISS] == lookups, "an L1 hit was counted");
  auto& other = *uncounted->LookupCache;
  for (unsigned i = 0; i < 100; ++i) {
    evict_l1(other, block);
    check(other.FindBlock(uncounted, block) == 0x12340, "uncounted lookup failed");
  }
  check(view->counters[WINE_NX_FEX_STAT_CACHE_MISS] == lookups, "another thread counted in this block");

  // A block compiled and run: x87 at full precision, through the helpers.
  const uintptr_t guest = 0x01000000;
  check(mmap(reinterpret_cast<void*>(guest), 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) !=
          MAP_FAILED,
        "guest mapping failed");
  // fld1; fld1; faddp st(1), st; fistp dword [0x01000800]; mov eax, 17; hlt
  const uint8_t code[] = {0xd9, 0xe8, 0xd9, 0xe8, 0xde, 0xc1, 0xdb, 0x1d, 0x00, 0x08, 0x00, 0x01, 0xb8, 17, 0, 0, 0, 0xf4};
  memcpy(reinterpret_cast<void*>(guest), code, sizeof(code));
  auto stack = mmap(nullptr, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  check(stack != MAP_FAILED, "call/return stack mapping failed");
  FEXCore::Core::CPUState::gdt_segment segments[32] {};
  segments[0].D = 1;
  FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  auto& state = counted->CurrentFrame->State;
  state.segment_arrays[0] = state.segment_arrays[1] = segments;
  state.callret_sp = reinterpret_cast<uintptr_t>(stack) + 32768;
  const auto writes_before = view->counters[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME];
  state.rip = guest;
  context->SetFlagsFromCompactedEFLAGS(counted, 0x202);
  context->ExecuteThread(counted);
  check(state.gregs[FEXCore::X86State::REG_RAX] == 17, "the guest block did not run");
  check(*reinterpret_cast<int32_t*>(guest + 0x800) == 2, "x87 1 + 1 is not 2");
  check(view->counters[WINE_NX_FEX_STAT_JIT_COUNT] >= 1, "no block compiled");
  check(view->counters[WINE_NX_FEX_STAT_JIT_TIME] > 0, "no time compiling");
  check(view->counters[WINE_NX_FEX_STAT_FLOAT_FALLBACK] >= 1, "no x87 helper counted");
  check(view->counters[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] > writes_before, "no time taking the write lock");
  const auto compiled = view->counters[WINE_NX_FEX_STAT_JIT_COUNT];
  // Run again: the block is translated already.
  state.rip = guest;
  context->ExecuteThread(counted);
  check(view->counters[WINE_NX_FEX_STAT_JIT_COUNT] == compiled, "a translated block was compiled again");
  check(view->tid == 0 && view->next == 0, "FEXCore wrote the slot's own fields");

  counted->ThreadStats = nullptr;
  context->DestroyThread(counted);
  context->DestroyThread(uncounted);
  munmap(reinterpret_cast<void*>(guest), 4096);
  munmap(stack, 65536);
  printf("FEX thread stats: %llu L1 misses, %llu compiled, %llu x87 helpers, lock and compile time counted; "
         "an uncounted thread counts nothing\n",
         (unsigned long long)view->counters[WINE_NX_FEX_STAT_CACHE_MISS], (unsigned long long)compiled,
         (unsigned long long)view->counters[WINE_NX_FEX_STAT_FLOAT_FALLBACK]);
  std::free(stats);
}
