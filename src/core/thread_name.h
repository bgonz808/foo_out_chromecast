// Names the calling thread, so that Process Explorer, debuggers and traces say whose
// thread it is ("foo_out_chromecast: picture", ...). Windows 10 1607 and later; does
// nothing before.
#pragma once

namespace foc {

void name_this_thread(const wchar_t* name) noexcept;

}  // namespace foc
