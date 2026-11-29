#include "thread_name.h"

#include <Windows.h>

namespace foc {

void name_this_thread(const wchar_t* name) noexcept {
  using Describe = HRESULT(WINAPI*)(HANDLE, PCWSTR);
  // Looked up: older Windows has no SetThreadDescription.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress's untyped result
  static void* const found = [] {
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    return kernel == nullptr ? nullptr
                             : reinterpret_cast<void*>(GetProcAddress(kernel, "SetThreadDescription"));
  }();
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (found != nullptr) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the function's real type
    (void)reinterpret_cast<Describe>(found)(GetCurrentThread(), name);
  }
}

}  // namespace foc
