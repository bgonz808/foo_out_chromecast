#include "layout_font.h"

#include <SDK/foobar2000.h>

#include <commdlg.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cwchar>
#include <span>
#include <string>
#include <string_view>

#include "component/video/layout/layout_choice.h"
#include "component/video/layout_colours.h"
#include "component/video/video_settings.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::FontSource;
using video::layout::UiFont;

// foobar2000's kinds of font, by UiFont.
constexpr std::array<GUID, video::layout::kUiFonts> kKinds{
    ui_font_default, ui_font_tabs, ui_font_lists, ui_font_playlists, ui_font_statusbar, ui_font_console};
// IDWriteFactory's identifier. Its header offers it only through a compiler extension.
constexpr GUID kTextFactoryId = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
constexpr const wchar_t* kEnglish = L"en-us";

}  // namespace

std::wstring family_of(const LOGFONTW& font) {
  const std::span<const wchar_t> room(font.lfFaceName);  // (null-ended within it)
  std::wstring face(room.data(), wcsnlen(room.data(), room.size()));
  ComPtr<IUnknown> made;
  ComPtr<IDWriteFactory> factory;
  ComPtr<IDWriteGdiInterop> gdi;
  ComPtr<IDWriteFont> found;
  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteLocalizedStrings> names;
  if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 || made.As(&factory) < 0 ||
      factory->GetGdiInterop(&gdi) < 0 || gdi->CreateFontFromLOGFONT(&font, &found) < 0 ||
      found->GetFontFamily(&family) < 0 || family->GetFamilyNames(&names) < 0) {
    return face;
  }
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (names->FindLocaleName(kEnglish, &index, &exists) < 0 || exists == FALSE) {
    index = 0;
  }
  UINT32 length = 0;
  if (names->GetStringLength(index, &length) < 0) {
    return face;
  }
  std::wstring name(static_cast<std::size_t>(length) + 1, L'\0');
  if (names->GetString(index, name.data(), length + 1) < 0) {
    return face;
  }
  name.resize(length);
  return name;
}

std::wstring ui_font_family(UiFont which) {
  HFONT font = layout_font(kKinds.at(static_cast<std::size_t>(which)));
  LOGFONTW described{};
  if (font == nullptr || GetObjectW(font, sizeof(described), &described) == 0) {
    return {};
  }
  return family_of(described);
}

void follow_ui_font() {
  LayoutChoice choice = layout_choice();
  if (choice.font != FontSource::Foobar) {
    return;
  }
  const std::wstring now = ui_font_family(choice.ui_font);
  if (now.empty() || std::wstring_view(now) == choice.family_name()) {
    return;
  }
  choice.set_family(now);
  save_layout_choice(choice);
  if (video_settings::send_picture()) {
    picture_settings_changed();
  }
}

std::wstring pick_family(HWND owner, std::wstring_view family) {
  LOGFONTW font{};
  font.lfCharSet = DEFAULT_CHARSET;
  const std::size_t room = std::size(font.lfFaceName) - 1;
  family.substr(0, room).copy(std::span<wchar_t>(font.lfFaceName).data(), room);
  CHOOSEFONTW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = owner;
  dialog.lpLogFont = &font;
  // The family alone: each element keeps its own size and weight.
  dialog.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOSIZESEL | CF_NOSTYLESEL | CF_NOVERTFONTS;
  if (ChooseFontW(&dialog) == FALSE) {
    return {};
  }
  return family_of(font);
}

}  // namespace foc::layout
