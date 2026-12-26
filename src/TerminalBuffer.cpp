#include "TerminalBuffer.h"

#include <algorithm>
#include <cwchar>
#include <limits>

namespace zb {
namespace {

// Windows cmd.exe 的默认屏幕缓冲区高度。DWrite TextEdit 会为每一行缓存
// IDWriteTextLayout，继续放大行数会把常驻内存推到数百 MB。
constexpr std::size_t kMaxLines = 9001;
constexpr std::size_t kMaxColumns = 32768;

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
    cursorColumn_ = 0;
    state_ = EscapeState::Normal;
    csiParameters_.clear();
}

void TerminalBuffer::Put(wchar_t ch) {
    std::wstring& line = lines_.back();
    if (cursorColumn_ > kMaxColumns) cursorColumn_ = kMaxColumns;
    if (cursorColumn_ < line.size()) {
        line[cursorColumn_] = ch;
    } else {
        if (cursorColumn_ > line.size()) {
            line.append(cursorColumn_ - line.size(), L' ');
        }
        if (line.size() < kMaxColumns) line.push_back(ch);
    }
    ++cursorColumn_;
}

void TerminalBuffer::ExecuteCsi(wchar_t finalCharacter) {
    const int parameter = FirstParameter(csiParameters_, 0);
    std::wstring& line = lines_.back();
    switch (finalCharacter) {
        case L'K': {
            if (parameter == 0) {
                if (cursorColumn_ < line.size()) {
                    line.erase(cursorColumn_);
                }
            } else if (parameter == 1) {
                const std::size_t end =
                    std::min(cursorColumn_, line.size());
                line.replace(0, end, end, L' ');
            } else if (parameter == 2) {
                line.clear();
                cursorColumn_ = 0;
            }
            break;
        }
        case L'J': {
            if (parameter == 2 || parameter == 3) {
                lines_.assign(1, std::wstring());
                cursorColumn_ = 0;
            } else if (parameter == 0) {
                if (cursorColumn_ < line.size()) {
                    line.erase(cursorColumn_);
                }
                lines_.resize(1);
            } else if (parameter == 1) {
                for (auto& oldLine : lines_) oldLine.clear();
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
                line.append(cursorColumn_ - line.size(), L' ');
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
    if (lines_.size() > kMaxLines) {
        lines_.erase(lines_.begin(),
                     lines_.begin() +
                         static_cast<std::ptrdiff_t>(lines_.size() - kMaxLines));
    }
    for (auto& line : lines_) {
        if (line.size() > kMaxColumns) line.resize(kMaxColumns);
    }
    if (cursorColumn_ > kMaxColumns) cursorColumn_ = kMaxColumns;
}

std::wstring TerminalBuffer::Text() const {
    std::size_t total = lines_.empty() ? 0 : lines_.size() - 1;
    for (const auto& line : lines_) total += line.size();
    std::wstring result;
    result.reserve(total);
    for (std::size_t index = 0; index < lines_.size(); ++index) {
        if (index) result.push_back(L'\n');
        result += lines_[index];
    }
    return result;
}

}  // namespace zb
