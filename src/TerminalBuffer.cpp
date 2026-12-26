#include "TerminalBuffer.h"

#include <algorithm>
#include <cwchar>
#include <limits>

namespace zb {
namespace {

// 完整历史保存在轻量行缓冲中；ZufyUI 2.3.4 只为当前视口创建
// IDWriteTextLayout，因此这里不再受 layout 常驻内存限制。
constexpr std::size_t kMaxLines = 100000;
constexpr std::size_t kMaxColumns = 32768;
constexpr std::size_t kTrimSlackLines = 8192;

int FirstParameter(const std::wstring& parameters, int fallback) {
    if (parameters.empty()) return fallback;
    int value = 0;
    bool any = false;
    for (const wchar_t ch : parameters) {
        if (ch == L';' || ch == L':') break;
        if (ch < L'0' || ch > L'9') break;
        any = true;
        if (value > 100000) return fallback;
        value = value * 10 + static_cast<int>(ch - L'0');
    }
    return any ? value : fallback;
}

}  // namespace

TerminalBuffer::TerminalBuffer() { Reset(); }

void TerminalBuffer::Reset() {
    lines_.assign(1, std::wstring());
    text_.clear();
    cursorColumn_ = 0;
    state_ = EscapeState::Normal;
    csiParameters_.clear();
    if (updateTracking_) {
        pendingUpdate_.valid = false;
        pendingUpdate_.reset = true;
        pendingUpdate_.removedPrefix = 0;
    }
}

void TerminalBuffer::Put(wchar_t ch) {
    std::wstring& line = lines_.back();
    const std::size_t lineStart = text_.size() - line.size();
    if (cursorColumn_ > kMaxColumns) cursorColumn_ = kMaxColumns;
    if (cursorColumn_ < line.size()) {
        line[cursorColumn_] = ch;
        text_[lineStart + cursorColumn_] = ch;
        if (updateTracking_) pendingUpdate_.valid = false;
    } else {
        if (cursorColumn_ > line.size()) {
            const std::size_t spaces = cursorColumn_ - line.size();
            line.append(spaces, L' ');
            text_.append(spaces, L' ');
        }
        if (line.size() < kMaxColumns) {
            line.push_back(ch);
            text_.push_back(ch);
        }
    }
    ++cursorColumn_;
}

void TerminalBuffer::ExecuteCsi(wchar_t finalCharacter) {
    const int parameter = FirstParameter(csiParameters_, 0);
    std::wstring& line = lines_.back();
    switch (finalCharacter) {
        case L'K': {
            if (updateTracking_) pendingUpdate_.valid = false;
            const std::size_t lineStart =
                text_.size() - lines_.back().size();
            if (parameter == 0) {
                if (cursorColumn_ < line.size()) {
                    line.erase(cursorColumn_);
                    text_.erase(lineStart + cursorColumn_);
                }
            } else if (parameter == 1) {
                const std::size_t end =
                    std::min(cursorColumn_, line.size());
                line.replace(0, end, end, L' ');
                text_.replace(lineStart, end, end, L' ');
            } else if (parameter == 2) {
                line.clear();
                text_.erase(lineStart);
                cursorColumn_ = 0;
            }
            break;
        }
        case L'J': {
            if (updateTracking_) {
                pendingUpdate_.valid = false;
                if (parameter == 2 || parameter == 3) {
                    pendingUpdate_.reset = true;
                }
            }
            if (parameter == 2 || parameter == 3) {
                lines_.assign(1, std::wstring());
                text_.clear();
                cursorColumn_ = 0;
            } else if (parameter == 0) {
                const std::size_t lineStart =
                    text_.size() - line.size();
                if (cursorColumn_ < line.size()) line.erase(cursorColumn_);
                text_.erase(lineStart + std::min(cursorColumn_,
                                                 line.size()));
                lines_.resize(1);
            } else if (parameter == 1) {
                for (auto& oldLine : lines_) oldLine.clear();
                text_.assign(lines_.size() - 1, L'\n');
            }
            break;
        }
        case L'C': {
            const int count = std::max(1, parameter);
            cursorColumn_ = std::min<std::size_t>(
                kMaxColumns, cursorColumn_ + static_cast<std::size_t>(count));
            break;
        }
        case L'D': {
            const int count = std::max(1, parameter);
            cursorColumn_ = static_cast<std::size_t>(count) >= cursorColumn_
                                ? 0
                                : cursorColumn_ - static_cast<std::size_t>(count);
            break;
        }
        case L'G': {
            cursorColumn_ = std::min<std::size_t>(
                kMaxColumns,
                static_cast<std::size_t>(std::max(1, parameter) - 1));
            if (cursorColumn_ > line.size()) {
                const std::size_t spaces = cursorColumn_ - line.size();
                line.append(spaces, L' ');
                text_.append(spaces, L' ');
            }
            break;
        }
        default:
            break;  // SGR colors and unsupported private CSI are consumed.
    }
}

void TerminalBuffer::Feed(std::wstring_view text) {
    for (const wchar_t ch : text) {
        switch (state_) {
            case EscapeState::Normal:
                if (ch == 0x1B) {
                    state_ = EscapeState::Escape;
                } else if (ch == L'\r') {
                    cursorColumn_ = 0;
                } else if (ch == L'\n') {
                    lines_.emplace_back();
                    text_.push_back(L'\n');
                    cursorColumn_ = 0;
                } else if (ch == L'\b') {
                    if (cursorColumn_ > 0) --cursorColumn_;
                } else if (ch == L'\t') {
                    const std::size_t spaces = 8 - (cursorColumn_ % 8);
                    for (std::size_t i = 0; i < spaces; ++i) Put(L' ');
                } else if (ch >= 0x20 && ch != 0x7F) {
                    Put(ch);
                }
                break;
            case EscapeState::Escape:
                if (ch == L'[') {
                    csiParameters_.clear();
                    state_ = EscapeState::Csi;
                } else if (ch == L']') {
                    state_ = EscapeState::Osc;
                } else {
                    state_ = EscapeState::Normal;
                }
                break;
            case EscapeState::Csi:
                if (ch >= 0x40 && ch <= 0x7E) {
                    ExecuteCsi(ch);
                    state_ = EscapeState::Normal;
                } else if (csiParameters_.size() < 64) {
                    csiParameters_.push_back(ch);
                }
                break;
            case EscapeState::Osc:
                if (ch == 0x07) state_ = EscapeState::Normal;
                else if (ch == 0x1B) state_ = EscapeState::OscEscape;
                break;
            case EscapeState::OscEscape:
                state_ = ch == L'\\' ? EscapeState::Normal
                                      : EscapeState::Osc;
                break;
        }
    }
    Trim();
}

void TerminalBuffer::Trim() {
    if (lines_.size() > kMaxLines + kTrimSlackLines) {
        const std::size_t removeCount = lines_.size() - kMaxLines;
        std::size_t removeCharacters = removeCount;
        for (std::size_t index = 0; index < removeCount; ++index) {
            removeCharacters += lines_[index].size();
        }
        lines_.erase(
            lines_.begin(),
            lines_.begin() + static_cast<std::ptrdiff_t>(removeCount));
        text_.erase(0, removeCharacters);
        if (updateTracking_ && pendingUpdate_.valid &&
            !pendingUpdate_.reset) {
            pendingUpdate_.removedPrefix += removeCharacters;
        }
    }
    bool columnsTrimmed = false;
    for (auto& line : lines_) {
        if (line.size() > kMaxColumns) {
            line.resize(kMaxColumns);
            columnsTrimmed = true;
        }
    }
    if (columnsTrimmed) {
        if (updateTracking_) pendingUpdate_.valid = false;
        text_.clear();
        for (std::size_t index = 0; index < lines_.size(); ++index) {
            if (index) text_.push_back(L'\n');
            text_ += lines_[index];
        }
    }
    if (cursorColumn_ > kMaxColumns) cursorColumn_ = kMaxColumns;
}

void TerminalBuffer::BeginTextViewUpdate() {
    updateTracking_ = true;
    pendingUpdate_ = {};
}

TerminalBuffer::TextUpdate TerminalBuffer::EndTextViewUpdate() {
    const TextUpdate result = pendingUpdate_;
    updateTracking_ = false;
    pendingUpdate_ = {};
    return result;
}

std::wstring TerminalBuffer::Text() const {
    return text_;
}

}  // namespace zb
