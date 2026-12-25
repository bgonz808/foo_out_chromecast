#include "script_dialog.h"

#include <SDK/foobar2000.h>

#include <Uxtheme.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "charts.h"
#include "core/attributes.h"
#include "core/net.h"
#include "core/video/layout/spine.h"

namespace foc::pages {
namespace {

// The controls' identifiers: each line, the note, Default.
constexpr std::array<WORD, video::layout::kSpineParts> kLines{101, 102, 103};
constexpr WORD kNote = 109;
constexpr WORD kDefault = 110;
constexpr WORD kButton = 0x0080;
constexpr WORD kEdit = 0x0081;
constexpr WORD kStatic = 0x0082;
constexpr WORD kAtom = 0xFFFF;  // (a class given by its atom)
constexpr WORD kNoId = 0xFFFF;  // (a label: no identifier)
// A part's line holds this many characters at most (its UTF-8 kept in LayoutChoice::kScriptRoom).
constexpr WPARAM kMostCharacters = 255;

// A dialog's template, built in memory (DLGTEMPLATE, then each DLGITEMTEMPLATE on a DWORD's boundary).
class Template {
 public:
  Template(DWORD style, short width, short height, std::wstring_view title) {
    dword(style | DS_SETFONT);
    dword(0);
    word(0);  // the items' count (kCountAt)
    for (const short value : {short{0}, short{0}, width, height}) {
      word(static_cast<WORD>(value));
    }
    word(0);  // no menu
    word(0);  // the dialog class
    text(title);
    constexpr WORD kPoints = 9;
    word(kPoints);
    text(L"Segoe UI");
  }

  void item(DWORD style, short left, short top, short width, short height, WORD id, WORD kind,
            std::wstring_view title) {
    if (words_.size() % 2 != 0) {
      word(0);
    }
    dword(style | WS_CHILD | WS_VISIBLE);
    dword(0);
    for (const short value : {left, top, width, height}) {
      word(static_cast<WORD>(value));
    }
    word(id);
    word(kAtom);
    word(kind);
    text(title);
    word(0);  // no creation data
    ++words_.at(kCountAt);
  }

  [[nodiscard]] const DLGTEMPLATE* get() const noexcept FOC_LIFETIMEBOUND {
    // (Its words are WORD-aligned and DLGTEMPLATE packed: the system reads it as such.)
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return reinterpret_cast<const DLGTEMPLATE*>(words_.data());
  }

 private:
  void word(WORD value) { words_.push_back(value); }
  void dword(DWORD value) {
    constexpr unsigned kHalf = 16;
    constexpr DWORD kLow = 0xFFFFU;
    word(static_cast<WORD>(value & kLow));
    word(static_cast<WORD>(value >> kHalf));
  }
  void text(std::wstring_view value) {
    for (const wchar_t letter : value) {
      word(static_cast<WORD>(letter));
    }
    word(0);
  }

  static constexpr std::size_t kCountAt = 4;  // (after the style and the extended style: two words each)
  std::vector<WORD> words_;
};

// A dialog's lines: their labels and Default's text for each (as many lines as labels, at most
// kLines' count), the title, the note under them.
struct Form {
  std::wstring_view title;
  std::span<const std::wstring_view> labels;
  std::span<const std::string_view> defaults;
  std::wstring_view note;
};

struct State {
  std::span<std::string> scripts;  // (as many as the form's lines)
  std::span<const std::string_view> defaults;
  Theme theme;
  HBRUSH ground = nullptr;
};

std::wstring line_text(HWND dialog, WORD id) {
  auto* const line = GetDlgItem(dialog, id);
  std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(line)) + 1, L'\0');
  text.resize(static_cast<std::size_t>(GetWindowTextW(line, text.data(), static_cast<int>(text.size()))));
  return text;
}

// Windows hands handles and pointers over as integers, and takes a brush back as one.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
template <typename To>
To from_integer(std::intptr_t value) noexcept {
  return reinterpret_cast<To>(value);
}
INT_PTR to_integer(HBRUSH brush) noexcept {
  return reinterpret_cast<INT_PTR>(brush);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)

// The lines filled and limited; dark where foobar2000 is, its title bar too.
void start(HWND dialog, const State& state) {
  const bool dark = ui_config_manager::g_is_dark_mode();
  if (dark) {
    const BOOL on = TRUE;
    (void)DwmSetWindowAttribute(dialog, DWMWA_USE_IMMERSIVE_DARK_MODE, &on, sizeof(on));
  }
  for (std::size_t part = 0; part < state.scripts.size(); ++part) {
    auto* const line = GetDlgItem(dialog, kLines.at(part));
    SendMessageW(line, EM_LIMITTEXT, kMostCharacters, 0);
    SetWindowTextW(line, to_wide(state.scripts[part]).c_str());
    if (dark) {
      SetWindowTheme(line, L"DarkMode_CFD", nullptr);
    }
  }
  for (const WORD button : {WORD{IDOK}, WORD{IDCANCEL}, kDefault}) {
    if (dark) {
      SetWindowTheme(GetDlgItem(dialog, button), L"DarkMode_Explorer", nullptr);
    }
  }
}

// A control's colors: the pages' text on their ground, the note dim.
INT_PTR colour(HWND dialog, const State& state, UINT message, WPARAM wide, LPARAM long_value) {
  auto* const dc = from_integer<HDC>(static_cast<std::intptr_t>(wide));
  const bool note =
      message == WM_CTLCOLORSTATIC && from_integer<HWND>(long_value) == GetDlgItem(dialog, kNote);
  SetTextColor(dc, note ? state.theme.dim : state.theme.text);
  SetBkColor(dc, state.theme.background);
  return to_integer(state.ground);
}

INT_PTR CALLBACK proc(HWND dialog, UINT message, WPARAM wide, LPARAM long_value) {
  const auto* state = from_integer<const State*>(GetWindowLongPtrW(dialog, DWLP_USER));
  switch (message) {
    case WM_INITDIALOG:
      SetWindowLongPtrW(dialog, DWLP_USER, long_value);
      start(dialog, *from_integer<const State*>(long_value));
      return TRUE;
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
      if (state == nullptr) {
        break;
      }
      return colour(dialog, *state, message, wide, long_value);
    case WM_COMMAND:
      switch (LOWORD(wide)) {
        case IDOK:
          for (std::size_t part = 0; part < state->scripts.size(); ++part) {
            state->scripts[part] = to_utf8(line_text(dialog, kLines.at(part)));
          }
          EndDialog(dialog, IDOK);
          return TRUE;
        case IDCANCEL:
          EndDialog(dialog, IDCANCEL);
          return TRUE;
        case kDefault:
          for (std::size_t part = 0; part < state->defaults.size(); ++part) {
            SetDlgItemTextW(dialog, kLines.at(part), to_wide(state->defaults[part]).c_str());
          }
          return TRUE;
        default:
          break;
      }
      break;
    default:
      break;
  }
  return FALSE;
}

// The form's dialog over `owner`: `scripts` edited in place (as many as its lines); false if cancelled.
bool edit_scripts(HWND owner, const Form& form, std::span<std::string> scripts) {
  // In dialog units: a label and its line per part, the note, the buttons.
  constexpr short kWidth = 320;
  constexpr short kMargin = 7;
  constexpr short kLabel = 36;
  constexpr short kRow = 20;
  constexpr short kLineHeight = 14;
  constexpr short kButtonWidth = 50;
  constexpr short kTextHeight = 8;
  constexpr short kNoteGap = 13;  // (under the note, over the buttons)
  const auto lines = static_cast<short>(std::min({form.labels.size(), scripts.size(), kLines.size()}));
  const auto note_top = static_cast<short>(kMargin + (kRow * lines) - 1);
  const auto height = static_cast<short>(note_top + kTextHeight + kNoteGap + kLineHeight + kMargin);
  Template made(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER, kWidth, height, form.title);
  for (short part = 0; part < lines; ++part) {
    const auto top = static_cast<short>(kMargin + (kRow * part));
    made.item(SS_LEFT, kMargin, static_cast<short>(top + 3), kLabel, kTextHeight, kNoId, kStatic,
              form.labels[static_cast<std::size_t>(part)]);
    made.item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, kMargin + kLabel, top,
              kWidth - kMargin - kMargin - kLabel, kLineHeight, kLines.at(static_cast<std::size_t>(part)),
              kEdit, L"");
  }
  made.item(SS_LEFT, kMargin, note_top, kWidth - kMargin - kMargin, kTextHeight, kNote, kStatic, form.note);
  const auto buttons = static_cast<short>(height - kMargin - kLineHeight);
  made.item(BS_PUSHBUTTON | WS_TABSTOP, kMargin, buttons, kButtonWidth, kLineHeight, kDefault, kButton,
            L"Default");
  made.item(BS_DEFPUSHBUTTON | WS_TABSTOP, kWidth - kMargin - kButtonWidth - kMargin - kButtonWidth, buttons,
            kButtonWidth, kLineHeight, IDOK, kButton, L"OK");
  made.item(BS_PUSHBUTTON | WS_TABSTOP, kWidth - kMargin - kButtonWidth, buttons, kButtonWidth, kLineHeight,
            IDCANCEL, kButton, L"Cancel");
  State state{
      .scripts = scripts.first(static_cast<std::size_t>(lines)),
      .defaults = form.defaults.first(std::min(form.defaults.size(), static_cast<std::size_t>(lines))),
      .theme = current_theme(),
      .ground = nullptr};
  state.ground = CreateSolidBrush(state.theme.background);
  const INT_PTR done = DialogBoxIndirectParamW(
      core_api::get_my_instance(), made.get(), owner, proc,
      reinterpret_cast<LPARAM>(&state));  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  if (state.ground != nullptr) {
    DeleteObject(state.ground);
  }
  return done == IDOK;
}

}  // namespace

bool edit_spine_scripts(HWND owner, std::array<std::string, video::layout::kSpineParts>& scripts) {
  constexpr std::array<std::wstring_view, video::layout::kSpineParts> kLabels{L"Start", L"Middle", L"End"};
  return edit_scripts(owner,
                      Form{.title = L"Spine text",
                           .labels = kLabels,
                           .defaults = video::layout::kSpineScripts,
                           .note = L"Title formatting, as in foobar2000's columns; empty: none. The start is "
                                   L"where reading starts."},
                      scripts);
}

bool edit_face_condition(HWND owner, std::string& script) {
  constexpr std::array<std::wstring_view, 1> kLabels{L"If"};
  constexpr std::array<std::string_view, 1> kDefaults{""};
  return edit_scripts(
      owner,
      Form{.title = L"Face out if",
           .labels = kLabels,
           .defaults = kDefaults,
           .note = L"Title formatting: a release faces out where it gives anything but 0; empty: any."},
      std::span(&script, 1));
}

}  // namespace foc::pages
