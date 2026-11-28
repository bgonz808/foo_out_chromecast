#include <Windows.h>

#include <array>
#include <cstddef>

#include "core/attributes.h"
#include "core/video/host/import_redirect.h"
#include "testing.h"

namespace {

using foc::video::ImportRedirect;
using foc::video::redirect_imports;

constexpr DWORD kFakeTicks = 123456789;

DWORD WINAPI fake_tick_count() {
  return kFakeTicks;
}

// A call of the imported function, kept out of line: within one function an optimiser
// may fetch the import's address once and reuse it, which is not what is being
// tested (a module is redirected before its code runs, not half-way through a
// function).
__declspec(noinline) DWORD ticks() {
  return GetTickCount();
}

// The address of a function, as a redirect takes it.
template <typename Function>
void* address_of(Function* function FOC_LIFETIMEBOUND) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a function's address as a plain one
  return reinterpret_cast<void*>(function);
}

// This program's own calls of a Windows function go to the replacement once its
// import is redirected, and back to Windows when the slot is restored. The library's
// name is matched whatever its case.
FOC_TEST(import_redirect_sends_a_modules_calls_elsewhere) {
  void* self = GetModuleHandleW(nullptr);
  void* real = address_of(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount"));
  FOC_CHECK(real != nullptr);
  FOC_CHECK(ticks() != kFakeTicks);

  const std::array<ImportRedirect, 1> to_fake{ImportRedirect{
      .library = "kernel32.DLL", .function = "GetTickCount", .replacement = address_of(&fake_tick_count)}};
  FOC_CHECK(redirect_imports(self, to_fake) == 1);
  FOC_CHECK(ticks() == kFakeTicks);

  const std::array<ImportRedirect, 1> to_real{
      ImportRedirect{.library = "KERNEL32.dll", .function = "GetTickCount", .replacement = real}};
  FOC_CHECK(redirect_imports(self, to_real) == 1);
  FOC_CHECK(ticks() != kFakeTicks);
}

// Nothing is rewritten for a function the module does not import, for the right
// function under the wrong library, or for something that is not a loaded module.
FOC_TEST(import_redirect_leaves_everything_else_alone) {
  void* self = GetModuleHandleW(nullptr);
  const std::array<ImportRedirect, 2> absent{
      ImportRedirect{.library = "KERNEL32.dll",
                     .function = "NoSuchFunctionAnywhere",
                     .replacement = address_of(&fake_tick_count)},
      ImportRedirect{
          .library = "USER32.dll", .function = "GetTickCount", .replacement = address_of(&fake_tick_count)}};
  FOC_CHECK(redirect_imports(self, absent) == 0);
  FOC_CHECK(ticks() != kFakeTicks);

  const std::array<ImportRedirect, 1> any{ImportRedirect{
      .library = "KERNEL32.dll", .function = "GetTickCount", .replacement = address_of(&fake_tick_count)}};
  FOC_CHECK(redirect_imports(nullptr, any) == 0);
  std::array<std::byte, 4096> not_an_image{};
  FOC_CHECK(redirect_imports(not_an_image.data(), any) == 0);
}

}  // namespace
