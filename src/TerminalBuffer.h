#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace zb {

// Small terminal screen model used by the GUI STDIO pane. It is intentionally
// line oriented rather than a full VT emulator, but handles the sequences that
// commonly corrupt command-line output: SGR/CSI, OSC titles, CR progress,
// backspace and tabs.
class TerminalBuffer {
public:
    struct TextUpdate {
        bool valid = true;
        bool reset = false;
        std::size_t removedPrefix = 0;
    };

    TerminalBuffer();

    void Reset();
    void Feed(std::wstring_view text);
    std::wstring Text() const;
    const std::wstring& TextView() const { return text_; }
    void BeginTextViewUpdate();
    TextUpdate EndTextViewUpdate();

private:
    enum class EscapeState {
        Normal,
        Escape,
        Csi,
        Osc,
        OscEscape,
    };

    void Put(wchar_t ch);
    void ExecuteCsi(wchar_t finalCharacter);
    void Trim();

    std::vector<std::wstring> lines_;
    std::wstring text_;
    std::size_t cursorColumn_ = 0;
    EscapeState state_ = EscapeState::Normal;
    std::wstring csiParameters_;
    bool updateTracking_ = false;
    TextUpdate pendingUpdate_;
};

}  // namespace zb
