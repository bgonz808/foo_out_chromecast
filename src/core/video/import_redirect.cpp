#include "import_redirect.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "core/attributes.h"

namespace foc::video {
namespace {

// A loaded image, read through offsets from where it was loaded ("RVAs"), as its
// own headers give them.
class Image {
 public:
  explicit Image(void* module FOC_LIFETIMEBOUND) noexcept : base_(static_cast<std::byte*>(module)) {}

  // The structure at `offset` from the start of the image.
  template <typename Structure>
  [[nodiscard]] Structure* at(std::size_t offset) const noexcept {
    // The image's own layout says what lies where; there is no typed way to get at it.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic)
    return reinterpret_cast<Structure*>(base_ + offset);
  }

  // One of the image's tables (IMAGE_DIRECTORY_ENTRY_*): its offset, or 0 if the
  // image has none or is not an image at all.
  [[nodiscard]] std::size_t directory(std::size_t which) const noexcept {
    if (base_ == nullptr) {
      return 0;
    }
    const auto* dos = at<const IMAGE_DOS_HEADER>(0);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
      return 0;
    }
    const auto* headers = at<const IMAGE_NT_HEADERS>(static_cast<std::size_t>(dos->e_lfanew));
    if (headers->Signature != IMAGE_NT_SIGNATURE ||
        headers->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC ||
        which >= headers->OptionalHeader.NumberOfRvaAndSizes) {
      return 0;
    }
    const std::span<const IMAGE_DATA_DIRECTORY> directories(headers->OptionalHeader.DataDirectory);
    return directories[which].VirtualAddress;
  }

 private:
  std::byte* base_;
};

bool same_library(std::string_view left, std::string_view right) noexcept {
  const auto lower = [](char character) {
    return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a') : character;
  };
  return std::ranges::equal(left, right, {}, lower, lower);
}

// Windows describes a slot as a union of the things it can hold; reading the one its
// flag says is there is the only way to use it.
// NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)

// Writes `replacement` into one slot. The table is read-only once loaded, so it is
// opened for the moment of the write.
bool write_slot(IMAGE_THUNK_DATA* slot, const void* replacement) noexcept {
  DWORD previous = 0;
  if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous) == 0) {
    return false;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a slot holds an address as a number
  slot->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
  VirtualProtect(slot, sizeof(*slot), previous, &previous);
  return true;
}

// Goes through one library's list of imported functions - `names` says what each
// slot is, `slots` holds the addresses - rewriting those a redirect asks for.
std::size_t redirect_library(const Image& image, std::string_view library, std::size_t names,
                             std::size_t slots, std::span<const ImportRedirect> redirects) {
  std::size_t rewritten = 0;
  for (std::size_t index = 0;; ++index) {
    const auto* name = image.at<const IMAGE_THUNK_DATA>(names + (index * sizeof(IMAGE_THUNK_DATA)));
    if (name->u1.AddressOfData == 0) {
      break;
    }
    // Imported by number, or by name.
    const bool numbered = IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal);
    const std::string wanted =
        numbered ? "#" + std::to_string(IMAGE_ORDINAL(name->u1.Ordinal))
                 : std::string(static_cast<const char*>(
                       image.at<const IMAGE_IMPORT_BY_NAME>(static_cast<std::size_t>(name->u1.AddressOfData))
                           ->Name));
    for (const ImportRedirect& redirect : redirects) {
      if (wanted == redirect.function && same_library(library, redirect.library) &&
          write_slot(image.at<IMAGE_THUNK_DATA>(slots + (index * sizeof(IMAGE_THUNK_DATA))),
                     redirect.replacement)) {
        ++rewritten;
      }
    }
  }
  return rewritten;
}

// The table the loader fills in when the module is loaded.
std::size_t redirect_loaded(const Image& image, std::span<const ImportRedirect> redirects) {
  const std::size_t table = image.directory(IMAGE_DIRECTORY_ENTRY_IMPORT);
  std::size_t rewritten = 0;
  for (std::size_t index = 0; table != 0; ++index) {
    const auto* library =
        image.at<const IMAGE_IMPORT_DESCRIPTOR>(table + (index * sizeof(IMAGE_IMPORT_DESCRIPTOR)));
    if (library->Name == 0) {
      break;
    }
    if (library->OriginalFirstThunk != 0) {  // without it nothing says which slot is which
      rewritten += redirect_library(image, image.at<const char>(library->Name), library->OriginalFirstThunk,
                                    library->FirstThunk, redirects);
    }
  }
  return rewritten;
}

// NOLINTEND(cppcoreguidelines-pro-type-union-access)

// The table of functions looked up on first use. A slot rewritten here sends even the
// first call to us: the late lookup never runs for it.
std::size_t redirect_on_first_use(const Image& image, std::span<const ImportRedirect> redirects) {
  const std::size_t table = image.directory(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
  std::size_t rewritten = 0;
  for (std::size_t index = 0; table != 0; ++index) {
    const auto* library =
        image.at<const IMAGE_DELAYLOAD_DESCRIPTOR>(table + (index * sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)));
    if (library->DllNameRVA == 0) {
      break;
    }
    if (library->ImportNameTableRVA != 0 && library->ImportAddressTableRVA != 0) {
      rewritten += redirect_library(image, image.at<const char>(library->DllNameRVA),
                                    library->ImportNameTableRVA, library->ImportAddressTableRVA, redirects);
    }
  }
  return rewritten;
}

}  // namespace

std::size_t redirect_imports(void* module, std::span<const ImportRedirect> redirects) {
  const Image image(module);
  return redirect_loaded(image, redirects) + redirect_on_first_use(image, redirects);
}

}  // namespace foc::video
