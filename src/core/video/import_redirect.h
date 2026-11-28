// Redirecting a loaded module's imports: the way a private copy of a visualiser is
// made to ask us, instead of Windows, for the things that decide when and what it
// draws - its timers, its clocks, its waits, the calls that show a finished picture.
//
// A module calls another library's functions through a table of addresses that the
// loader filled in ("the import table"; a second table holds the ones looked up on
// first use). Writing our function's address into a slot of that table sends that
// module's calls of that one function to us. Nothing else is touched: not the file on
// disk, not the library itself, and not any other module's calls of the same
// function - including the original of the component, loaded beside its copy.
//
// For x86 and x64 modules. (ARM64EC code reaches imports through a further table,
// which this does not rewrite.)
#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace foc::video {

struct ImportRedirect {
  std::string_view library;   // as the module names it, e.g. "USER32.dll"; case does not matter
  std::string_view function;  // by name, or "#<number>" for one imported by number
  void* replacement = nullptr;
};

// Rewrites the slots of `module` (where it is loaded: its HMODULE) that match a
// redirect, in both import tables. Returns how many slots were rewritten; 0 if
// `module` is not a loaded image or nothing matched.
std::size_t redirect_imports(void* module, std::span<const ImportRedirect> redirects);

}  // namespace foc::video
