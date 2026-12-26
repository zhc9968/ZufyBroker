#include "BrokerWindow.h"

#include "BrokerClient.h"
#include "BrokerService.h"
#include "Cli.h"
#include "Common.h"
#include "Policy.h"
#include "Privilege.h"
#include "TerminalBuffer.h"
#include "TerminalEditModel.h"

#include "ZDataViewer.h"
#include "ZufyUI.h"
#include "ZufyUIWidgets.h"
#include "ZufyUIWindowTool.h"

#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace ZufyUI;

namespace zb {
namespace {

constexpr int kAppIconResource = 101;
constexpr std::size_t kQueuedOutputLimit = 4u * 1024u * 1024u;
constexpr std::size_t kRawHistoryLimit = 64u * 1024u * 1024u;
constexpr std::size_t kRenderBudgetPerRefresh = 32u * 1024u;
constexpr ULONGLONG kTranscriptRefreshIntervalMs = 50;

HICON LoadAppIcon(int width, int height) {
    return static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kAppIconResource),
        IMAGE_ICON, width, height, LR_DEFAULTCOLOR | LR_SHARED));
}

Color Argb(BYTE alpha, BYTE red, BYTE green, BYTE blue) {
    return Color::FromArgb(alpha, red, green, blue);
}

std::wstring Trim(std::wstring text) {
    const auto isSpace = [](wchar_t ch) {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
    };
    while (!text.empty() && isSpace(text.front())) text.erase(text.begin());
    while (!text.empty() && isSpace(text.back())) text.pop_back();
    return text;
}

void SetLabelTextIfChanged(const std::shared_ptr<Label>& label,
                           const std::wstring& text) {
    if (label && label->GetText() != text) label->SetText(text);
}

bool SameAuditEvents(const std::vector<AuditEvent>& left,
                     const std::vector<AuditEvent>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].sequence != right[index].sequence ||
            left[index].outcome != right[index].outcome ||
            left[index].result != right[index].result) {
            return false;
        }
    }
    return true;
}

bool SameTaskSnapshots(const std::vector<TaskSnapshot>& left,
                       const std::vector<TaskSnapshot>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        const TaskSnapshot& a = left[index];
        const TaskSnapshot& b = right[index];
        if (a.info.id != b.info.id || a.info.pid != b.info.pid ||
            a.info.privilege != b.info.privilege ||
            a.info.command != b.info.command ||
            a.info.workingDirectory != b.info.workingDirectory ||
            a.info.callerImage != b.info.callerImage ||
            a.info.startedAt != b.info.startedAt ||
            a.info.suspended != b.info.suspended ||
            a.info.uiOrigin != b.info.uiOrigin ||
            a.completed != b.completed || a.suspended != b.suspended ||
            a.success != b.success || a.exitCode != b.exitCode ||
            a.finishedAt != b.finishedAt || a.code != b.code ||
            a.message != b.message) {
            return false;
        }
    }
    return true;
}

std::wstring TaskStateText(const TaskSnapshot& task) {
    if (task.completed) return task.success ? L"已完成" : L"失败";
    return task.suspended ? L"已挂起" : L"运行中";
}

std::wstring TaskColumnName(int column) {
    switch (column) {
        case 0: return L"任务 ID";
        case 1: return L"PID";
        case 2: return L"状态";
        case 3: return L"权限";
        case 4: return L"命令";
        case 5: return L"调用者";
        case 6: return L"开始 / 结束";
        default: return L"单元格";
    }
}

std::wstring TaskCellText(const TaskSnapshot& task, int column) {
    const TaskInfo& info = task.info;
    switch (column) {
        case 0: return L"#" + std::to_wstring(info.id);
        case 1: return std::to_wstring(info.pid);
        case 2: return TaskStateText(task);
        case 3: return info.privilege;
        case 4: return info.command;
        case 5: return info.callerImage;
        case 6: return task.completed ? task.finishedAt : info.startedAt;
        default: return {};
    }
}

std::wstring TaskCellTooltipText(const TaskSnapshot& task, int column) {
    const TaskInfo& info = task.info;
    switch (column) {
        case 0:
            return L"任务 ID：#" + std::to_wstring(info.id) +
                   L"\r\nPID：" + std::to_wstring(info.pid) +
                   L"\r\n状态：" + TaskStateText(task) +
                   L"\r\n权限：" + info.privilege;
        case 1:
            return L"PID：" + std::to_wstring(info.pid) +
                   L"\r\n任务 ID：#" + std::to_wstring(info.id) +
                   L"\r\n权限：" + info.privilege +
                   L"\r\n调用者：" +
                   (info.callerImage.empty() ? L"—" : info.callerImage);
        case 2: {
            std::wstring text = L"状态：" + TaskStateText(task);
            text += L"\r\n结果代码：" +
                    (task.code.empty() ? std::wstring(L"—") : task.code);
            text += L"\r\n结果信息：" +
                    (task.message.empty() ? std::wstring(L"—") : task.message);
            if (task.completed) {
                text += L"\r\n退出码：" + std::to_wstring(task.exitCode);
            }
            return text;
        }
        case 3:
            return L"权限层：" + info.privilege +
                   L"\r\n任务 ID：#" + std::to_wstring(info.id);
        case 4:
            return L"完整命令行：" +
                   (info.command.empty() ? std::wstring(L"—") : info.command) +
                   L"\r\n工作目录：" +
                   (info.workingDirectory.empty()
                        ? std::wstring(L"—")
                        : info.workingDirectory);
        case 5:
            return L"调用者镜像：" +
                   (info.callerImage.empty() ? std::wstring(L"—")
                                             : info.callerImage) +
                   L"\r\n来源：" +
                   (info.uiOrigin ? L"ZBroker 窗口" : L"外部进程");
        case 6:
            return L"开始时间：" + info.startedAt +
                   L"\r\n结束时间：" +
                   (task.completed ? task.finishedAt : L"（尚未结束）");
        default:
            return {};
    }
}

std::wstring TaskRowCopyText(const TaskSnapshot& task) {
    std::wstring row;
    for (int column = 0; column < 7; ++column) {
        if (column) row.push_back(L'\t');
        row += SanitizeOneLine(TaskCellText(task, column));
    }
    return row;
}

std::wstring TaskTableCopyText(
    const std::vector<TaskSnapshot>& tasks) {
    std::wstring text =
        L"任务 ID\tPID\t状态\t权限\t命令\t调用者\t开始 / 结束";
    for (const auto& task : tasks) {
        text += L"\r\n" + TaskRowCopyText(task);
    }
    return text;
}

std::wstring TaskDetailText(const TaskSnapshot& task) {
    const TaskInfo& info = task.info;
    std::wstring detail;
    detail += L"任务 ID：#" + std::to_wstring(info.id);
    detail += L"\r\nPID：" + std::to_wstring(info.pid);
    detail += L"\r\n状态：" + TaskStateText(task);
    detail += L"\r\n权限：" + info.privilege;
    detail += L"\r\n调用者：" +
              (info.callerImage.empty() ? std::wstring(L"—")
                                        : info.callerImage);
    detail += L"\r\n来源：" +
              (info.uiOrigin ? std::wstring(L"ZBroker 窗口")
                             : std::wstring(L"外部进程"));
    detail += L"\r\n开始时间：" + info.startedAt;
    detail += L"\r\n结束时间：" +
              (task.completed ? task.finishedAt : L"（尚未结束）");
    if (task.completed) {
        detail += L"\r\n退出码：" + std::to_wstring(task.exitCode);
    }
    detail += L"\r\n结果代码：" +
              (task.code.empty() ? std::wstring(L"—") : task.code);
    detail += L"\r\n结果信息：" +
              (task.message.empty() ? std::wstring(L"—") : task.message);
    detail += L"\r\n命令行：" +
              (info.command.empty() ? std::wstring(L"—") : info.command);
    detail += L"\r\n工作目录：" +
              (info.workingDirectory.empty()
                   ? std::wstring(L"—")
                   : info.workingDirectory);
    return detail;
}

std::wstring AuditOutcomeText(AuditOutcome outcome) {
    switch (outcome) {
        case AuditOutcome::Info: return L"信息";
        case AuditOutcome::Success: return L"成功";
        case AuditOutcome::Denied: return L"拒绝";
        case AuditOutcome::Failure: return L"失败";
        default: return L"未知";
    }
}

std::wstring AuditColumnName(int column) {
    switch (column) {
        case 0: return L"时间";
        case 1: return L"客户端进程";
        case 2: return L"命令";
        case 3: return L"目标";
        case 4: return L"结果";
        default: return L"单元格";
    }
}

std::wstring AuditCellText(const AuditEvent& event, int column) {
    switch (column) {
        case 0: return event.time;
        case 1: {
            const std::wstring image =
                event.clientImage.empty() ? L"未知镜像"
                                          : FileNameOf(event.clientImage);
            return L"PID " + std::to_wstring(event.clientPid) + L" · " +
                   image;
        }
        case 2:
            return event.privilege.empty()
                       ? event.command
                       : event.command + L" · " + event.privilege;
        case 3: return event.target.empty() ? L"—" : event.target;
        case 4: return event.result.empty() ? L"—" : event.result;
        default: return {};
    }
}

std::wstring AuditCellTooltipText(const AuditEvent& event, int column) {
    switch (column) {
        case 0:
            return L"时间：" + event.time +
                   L"\r\n序号：#" + std::to_wstring(event.sequence);
        case 1:
            return L"客户端 PID：" + std::to_wstring(event.clientPid) +
                   L"\r\n客户端镜像：" +
                   (event.clientImage.empty() ? std::wstring(L"—")
                                              : event.clientImage) +
                   L"\r\n调用者镜像：" +
                   (event.callerImage.empty() ? std::wstring(L"—")
                                              : event.callerImage);
        case 2:
            return L"命令：" +
                   (event.command.empty() ? std::wstring(L"—")
                                          : event.command) +
                   L"\r\n权限：" +
                   (event.privilege.empty() ? std::wstring(L"—")
                                            : event.privilege);
        case 3:
            return L"目标：" +
                   (event.target.empty() ? std::wstring(L"—")
                                         : event.target);
        case 4:
            return L"结果分类：" + AuditOutcomeText(event.outcome) +
                   L"\r\n结果详情：" +
                   (event.result.empty() ? std::wstring(L"—")
                                         : event.result);
        default:
            return {};
    }
}

std::wstring AuditRowCopyText(const AuditEvent& event) {
    std::wstring row;
    for (int column = 0; column < 5; ++column) {
        if (column) row.push_back(L'\t');
        row += SanitizeOneLine(AuditCellText(event, column));
    }
    return row;
}

std::wstring AuditTableCopyText(
    const std::vector<AuditEvent>& events) {
    std::wstring text = L"时间\t客户端进程\t命令\t目标\t结果";
    for (const auto& event : events) {
        text += L"\r\n" + AuditRowCopyText(event);
    }
    return text;
}

std::wstring AuditDetailText(const AuditEvent& event) {
    std::wstring detail;
    detail += L"序号：#" + std::to_wstring(event.sequence);
    detail += L"\r\n时间：" + event.time;
    detail += L"\r\n客户端 PID：" + std::to_wstring(event.clientPid);
    detail += L"\r\n客户端镜像：" +
              (event.clientImage.empty() ? std::wstring(L"—")
                                         : event.clientImage);
    detail += L"\r\n调用者镜像：" +
              (event.callerImage.empty() ? std::wstring(L"—")
                                         : event.callerImage);
    detail += L"\r\n命令：" +
              (event.command.empty() ? std::wstring(L"—") : event.command);
    detail += L"\r\n权限：" +
              (event.privilege.empty() ? std::wstring(L"—")
                                       : event.privilege);
    detail += L"\r\n目标：" +
              (event.target.empty() ? std::wstring(L"—") : event.target);
    detail += L"\r\n结果分类：" + AuditOutcomeText(event.outcome);
    detail += L"\r\n结果详情：" +
              (event.result.empty() ? std::wstring(L"—") : event.result);
    return detail;
}

wchar_t FoldAsciiCase(wchar_t ch) {
    if (ch >= L'A' && ch <= L'Z') {
        return static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return ch;
}

bool ContainsCaseInsensitive(std::wstring_view haystack,
                             std::wstring_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    const std::size_t limit = haystack.size() - needle.size();
    for (std::size_t start = 0; start <= limit; ++start) {
        bool equal = true;
        for (std::size_t index = 0; index < needle.size(); ++index) {
            if (FoldAsciiCase(haystack[start + index]) !=
                FoldAsciiCase(needle[index])) {
                equal = false;
                break;
            }
        }
        if (equal) return true;
    }
    return false;
}

std::vector<std::wstring> SearchTokens(const std::wstring& query) {
    std::vector<std::wstring> tokens;
    std::wstring current;
    for (const wchar_t ch : query) {
        const bool space =
            ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' ||
            std::iswspace(ch) != 0;
        if (space) {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) tokens.push_back(std::move(current));
    return tokens;
}

bool FieldsContainAllTokens(const std::vector<std::wstring>& fields,
                            const std::vector<std::wstring>& tokens) {
    for (const auto& token : tokens) {
        bool found = false;
        for (const auto& field : fields) {
            if (ContainsCaseInsensitive(field, token)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

bool TaskMatchesFilter(const TaskSnapshot& task, int statusFilter,
                       const std::vector<std::wstring>& tokens) {
    bool statusMatches = true;
    switch (statusFilter) {
        case 1: statusMatches = !task.completed; break;                 // 活动任务
        case 2: statusMatches = !task.completed && !task.suspended; break;  // 运行中
        case 3: statusMatches = !task.completed && task.suspended; break;   // 已挂起
        case 4: statusMatches = task.completed && task.success; break;      // 已完成
        case 5: statusMatches = task.completed && !task.success; break;     // 失败
        default: break;
    }
    if (!statusMatches) return false;
    if (tokens.empty()) return true;
    const std::vector<std::wstring> fields = {
        TaskCellText(task, 0), TaskCellText(task, 1),
        TaskCellText(task, 2), TaskCellText(task, 3),
        TaskCellText(task, 4), TaskCellText(task, 5),
        TaskCellText(task, 6), task.info.workingDirectory,
    };
    return FieldsContainAllTokens(fields, tokens);
}

bool AuditMatchesFilter(const AuditEvent& event, int outcomeFilter,
                        const std::vector<std::wstring>& tokens) {
    bool outcomeMatches = true;
    switch (outcomeFilter) {
        case 1:
            outcomeMatches = event.outcome == AuditOutcome::Denied ||
                             event.outcome == AuditOutcome::Failure;
            break;
        case 2: outcomeMatches = event.outcome == AuditOutcome::Success; break;
        case 3: outcomeMatches = event.outcome == AuditOutcome::Denied; break;
        case 4: outcomeMatches = event.outcome == AuditOutcome::Failure; break;
        case 5: outcomeMatches = event.outcome == AuditOutcome::Info; break;
        default: break;
    }
    if (!outcomeMatches) return false;
    if (tokens.empty()) return true;
    const std::vector<std::wstring> fields = {
        AuditCellText(event, 0), AuditCellText(event, 1),
        AuditCellText(event, 2), AuditCellText(event, 3),
        AuditCellText(event, 4), AuditOutcomeText(event.outcome),
        event.clientImage, event.callerImage, event.privilege,
    };
    return FieldsContainAllTokens(fields, tokens);
}

Color TaskStateColor(const TaskSnapshot& task) {
    if (task.completed) {
        return task.success ? Argb(255, 24, 125, 75)
                            : Argb(255, 170, 35, 24);
    }
    return task.suspended ? Argb(255, 154, 103, 0)
                          : Argb(255, 26, 111, 173);
}

Color AuditOutcomeColor(AuditOutcome outcome) {
    switch (outcome) {
        case AuditOutcome::Success: return Argb(255, 24, 125, 75);
        case AuditOutcome::Denied: return Argb(255, 196, 43, 28);
        case AuditOutcome::Failure: return Argb(255, 154, 103, 0);
        case AuditOutcome::Info:
        default: return Argb(255, 26, 111, 173);
    }
}

bool CopyTextToClipboard(HWND owner, const std::wstring& text,
                         std::wstring* error) {
    DWORD lastError = ERROR_GEN_FAILURE;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            DWORD failure = ERROR_SUCCESS;
            bool copied = false;
            if (!EmptyClipboard()) {
                failure = GetLastError();
            } else {
                const SIZE_T bytes =
                    (text.size() + 1u) * sizeof(wchar_t);
                HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
                if (!memory) {
                    failure = GetLastError();
                } else {
                    void* destination = GlobalLock(memory);
                    if (!destination) {
                        failure = GetLastError();
                        GlobalFree(memory);
                    } else {
                        std::memcpy(destination, text.c_str(), bytes);
                        GlobalUnlock(memory);
                        if (SetClipboardData(CF_UNICODETEXT, memory)) {
                            copied = true;
                        } else {
                            failure = GetLastError();
                            GlobalFree(memory);
                        }
                    }
                }
            }
            CloseClipboard();
            if (copied) return true;
            if (failure == ERROR_SUCCESS) failure = ERROR_GEN_FAILURE;
            if (error) *error = FormatWin32Error(failure);
            return false;
        }
        lastError = GetLastError();
        if (attempt + 1 < 5) Sleep(10);
    }
    if (error) *error = FormatWin32Error(lastError);
    return false;
}

std::wstring CurrentDirectory() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD length = GetCurrentDirectoryW(
            static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) return {};
        if (length < buffer.size()) return std::wstring(buffer.data(), length);
        buffer.resize(length + 1);
    }
}

// ZufyUI 2.3.4 treats a blinking caret as an active animation for as long as
// a TextEdit is focused, so its host window re-renders at vblank forever.
// Steering the caret from BrokerWindow's existing timer keeps the caret
// blinking while letting the window settle to zero redraws when idle.
class SteadyCaretTextEdit : public TextEdit {
public:
    SteadyCaretTextEdit() { SetCursorBlinkInterval(0.0f); }

    void TickManualCaret() {
        if (!manualCaretFocused_) return;
        const ULONGLONG now = GetTickCount64();
        if (now < manualCaretNextToggle_) return;
        manualCaretVisible_ = !manualCaretVisible_;
        manualCaretNextToggle_ = now + kManualCaretPeriodMs;
        RequestRepaint();
    }

protected:
    void ResetManualCaret() {
        manualCaretVisible_ = true;
        manualCaretNextToggle_ =
            GetTickCount64() + kManualCaretPeriodMs;
    }

    void OnKeyDown(WPARAM key, LPARAM lParam) override {
        ResetManualCaret();
        TextEdit::OnKeyDown(key, lParam);
    }

    void OnChar(wchar_t ch) override {
        ResetManualCaret();
        TextEdit::OnChar(ch);
    }

    void OnMouseDown(float x, float y) override {
        ResetManualCaret();
        TextEdit::OnMouseDown(x, y);
    }

    void OnFocus() override {
        TextEdit::OnFocus();
        manualCaretFocused_ = !IsReadOnly();
        if (manualCaretFocused_) {
            ResetManualCaret();
            RequestRepaint();
        }
    }

    void OnBlur() override {
        manualCaretFocused_ = false;
        TextEdit::OnBlur();
    }

    void Draw(ID2D1RenderTarget* rt) override {
        TextEdit::Draw(rt);
        if (IsReadOnly() || !manualCaretFocused_ ||
            !manualCaretVisible_ || HasSelection()) {
            return;
        }
        const Rect caret = GetImeCandidateRect();
        const Rect bounds = GetArrangedRect();
        if (!bounds.Contains(caret.x, caret.y)) return;
        Color color = Color::FromArgb(255, 230, 230, 230);
        if (Window* window = GetWindow()) {
            color = window->GetTheme().Get(ThemeRole::Text);
        }
        if (!manualCaretBrush_) {
            rt->CreateSolidColorBrush(color.ToD2D(),
                                      manualCaretBrush_.GetAddressOf());
        } else {
            manualCaretBrush_->SetColor(color.ToD2D());
        }
        if (!manualCaretBrush_) return;
        const float x = floorf(caret.x) + 0.5f;
        const float y = floorf(caret.y);
        const float height = (std::max)(1.0f, caret.height);
        rt->PushAxisAlignedClip(bounds.ToD2D(),
                                D2D1_ANTIALIAS_MODE_ALIASED);
        rt->DrawLine(D2D1::Point2F(x, y),
                     D2D1::Point2F(x, y + height),
                     manualCaretBrush_.Get(), 1.0f);
        rt->PopAxisAlignedClip();
    }

    void ReleaseDeviceResources() override {
        manualCaretBrush_.Reset();
        TextEdit::ReleaseDeviceResources();
    }

private:
    static constexpr ULONGLONG kManualCaretPeriodMs = 530;
    bool manualCaretFocused_ = false;
    bool manualCaretVisible_ = true;
    ULONGLONG manualCaretNextToggle_ = 0;
    ComPtr<ID2D1SolidColorBrush> manualCaretBrush_;
};

class TerminalEdit final : public SteadyCaretTextEdit {
public:
    TerminalEdit() {
        SetShowLineNumbers(false);
        SetWrapMode(WrapMode::WidgetWidth);
        FontSpec font;
        font.familyName = L"Consolas";
        font.size = 13.5f;
        SetBaseFont(font);
        SetPlaceholder(
            L"终端：stdout/stderr 实时显示；直接在末尾输入，Enter 发送");
    }

    void SetSubmitHandler(std::function<void(const std::wstring&)> handler) {
        submitHandler_ = std::move(handler);
    }

    void SetEofHandler(std::function<void()> handler) {
        eofHandler_ = std::move(handler);
    }

    void ResetSession() {
        transcript_.clear();
        input_.clear();
        ApplyCombined(input_.size(), true);
    }

    void SetTranscript(
        std::wstring_view transcript,
        const TerminalBuffer::TextUpdate* trusted = nullptr) {
        if (transcript == std::wstring_view(transcript_)) return;
        const std::size_t oldTranscriptLength = transcript_.size();
        const std::size_t newTranscriptLength = transcript.size();
        const int oldCursor = GetCursorPosition();
        const int oldSelectionStart = GetSelectionStart();
        const int oldSelectionEnd = GetSelectionEnd();
        const bool wasAtEnd =
            oldCursor ==
            static_cast<int>(oldTranscriptLength + input_.size());
        enum class TranscriptChange { Append, Slide, ReplaceTail };
        TranscriptChange change = TranscriptChange::ReplaceTail;
        std::size_t removedPrefix = 0;
        std::size_t commonSuffix = 0;
        std::size_t commonPrefix = 0;
        const bool hasTrustedUpdate =
            trusted && trusted->valid && !trusted->reset;
        if (hasTrustedUpdate && trusted->removedPrefix == 0 &&
            newTranscriptLength >= oldTranscriptLength) {
            change = TranscriptChange::Append;
        } else if (hasTrustedUpdate && trusted->removedPrefix > 0 &&
                   trusted->removedPrefix <= oldTranscriptLength &&
                   newTranscriptLength >=
                       oldTranscriptLength - trusted->removedPrefix) {
            change = TranscriptChange::Slide;
            removedPrefix = trusted->removedPrefix;
            commonSuffix = oldTranscriptLength - removedPrefix;
        } else if (!trusted &&
                   newTranscriptLength >= oldTranscriptLength &&
            transcript.compare(0, oldTranscriptLength,
                               std::wstring_view(transcript_)) == 0) {
            change = TranscriptChange::Append;
        } else if (!trusted) {
            const std::size_t probeLength =
                (std::min)(newTranscriptLength, static_cast<std::size_t>(256));
            std::size_t searchFrom = 0;
            while (probeLength > 0 && searchFrom < oldTranscriptLength) {
                const std::size_t position = transcript_.find(
                    transcript.data(), searchFrom, probeLength);
                if (position == std::wstring::npos) break;
                if (position > 0 && transcript_[position - 1] == L'\n' &&
                    oldTranscriptLength - position <= newTranscriptLength &&
                    transcript.compare(
                        0, oldTranscriptLength - position,
                        std::wstring_view(transcript_), position,
                        oldTranscriptLength - position) == 0) {
                    change = TranscriptChange::Slide;
                    removedPrefix = position;
                    commonSuffix = oldTranscriptLength - position;
                    break;
                }
                searchFrom = position + 1;
            }
            if (change != TranscriptChange::Slide) {
                const std::size_t limit =
                    (std::min)(oldTranscriptLength, newTranscriptLength);
                while (commonPrefix < limit &&
                       transcript_[commonPrefix] ==
                           transcript[commonPrefix]) {
                    ++commonPrefix;
                }
            }
        }

        syncing_ = true;
        if (change == TranscriptChange::Append) {
            if (newTranscriptLength > oldTranscriptLength) {
                ReplaceRange(
                    static_cast<int>(oldTranscriptLength), 0,
                    std::wstring(
                        transcript.substr(oldTranscriptLength)));
            }
            transcript_.append(transcript.data() + oldTranscriptLength,
                               newTranscriptLength - oldTranscriptLength);
            const TerminalSelectionMap mapping =
                RemapTerminalSelectionAfterAppend(
                    static_cast<int>(oldTranscriptLength),
                    static_cast<int>(newTranscriptLength), input_.size(),
                    oldCursor, oldSelectionStart, oldSelectionEnd);
            if (mapping.hasSelection) {
                SetSelection(mapping.anchor, mapping.cursor);
            } else {
                SetCursorPosition(mapping.cursor);
                if (wasAtEnd) EnsureCursorVisible();
            }
        } else if (change == TranscriptChange::Slide) {
            if (removedPrefix > 0) {
                ReplaceRange(0, static_cast<int>(removedPrefix), L"");
            }
            if (newTranscriptLength > commonSuffix) {
                ReplaceRange(
                    static_cast<int>(commonSuffix), 0,
                    std::wstring(transcript.substr(commonSuffix)));
            }
            transcript_.erase(0, removedPrefix);
            transcript_.append(transcript.data() + commonSuffix,
                               newTranscriptLength - commonSuffix);
            const auto mapPosition = [&](int position) {
                if (position >= static_cast<int>(oldTranscriptLength)) {
                    return static_cast<int>(
                        newTranscriptLength +
                        static_cast<std::size_t>(
                            position -
                            static_cast<int>(oldTranscriptLength)));
                }
                if (position <= 0) return 0;
                const std::size_t shifted =
                    std::min<std::size_t>(
                        oldTranscriptLength - removedPrefix,
                        static_cast<std::size_t>(position) - removedPrefix);
                return static_cast<int>(shifted);
            };
            if (oldSelectionStart != oldSelectionEnd) {
                const int newStart = mapPosition(oldSelectionStart);
                const int newEnd = mapPosition(oldSelectionEnd);
                if (oldCursor == oldSelectionEnd) {
                    SetSelection(newStart, newEnd);
                } else {
                    SetSelection(newEnd, newStart);
                }
            } else {
                SetCursorPosition(mapPosition(oldCursor));
                if (wasAtEnd) EnsureCursorVisible();
            }
        } else {
            const std::size_t oldTail = oldTranscriptLength - commonPrefix;
            const std::size_t newTail = newTranscriptLength - commonPrefix;
            if (oldTail > 0 || newTail > 0) {
                ReplaceRange(
                    static_cast<int>(commonPrefix),
                    static_cast<int>(oldTail),
                    std::wstring(transcript.substr(commonPrefix)));
            }
            transcript_.erase(commonPrefix, oldTail);
            const std::wstring_view inserted =
                transcript.substr(commonPrefix);
            transcript_.append(inserted.data(), inserted.size());
            const auto mapPosition = [&](int position) {
                if (position >= static_cast<int>(oldTranscriptLength)) {
                    return static_cast<int>(
                        newTranscriptLength +
                        static_cast<std::size_t>(
                            position -
                            static_cast<int>(oldTranscriptLength)));
                }
                if (position <= static_cast<int>(commonPrefix)) {
                    return position;
                }
                return static_cast<int>(newTranscriptLength);
            };
            if (oldSelectionStart != oldSelectionEnd) {
                const int newStart = mapPosition(oldSelectionStart);
                const int newEnd = mapPosition(oldSelectionEnd);
                if (oldCursor == oldSelectionEnd) {
                    SetSelection(newStart, newEnd);
                } else {
                    SetSelection(newEnd, newStart);
                }
            } else {
                SetCursorPosition(mapPosition(oldCursor));
                if (wasAtEnd) EnsureCursorVisible();
            }
        }
        ClearUndoHistory();
        syncing_ = false;
    }

    std::wstring Draft() const { return input_; }

protected:
    void OnKeyDown(WPARAM key, LPARAM lParam) override {
        ResetManualCaret();
        if (IsReadOnly()) {
            TextEdit::OnKeyDown(key, lParam);
            return;
        }
        if (key == VK_CONTROL || key == VK_SHIFT || key == VK_MENU ||
            key == VK_LWIN || key == VK_RWIN) {
            return;
        }
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (key == VK_RETURN && !shift) {
            std::wstring line = input_;
            if (submitHandler_) submitHandler_(line);
            AddHistory(std::move(line));
            input_.clear();
            ApplyCombined(transcript_.size(), true);
            return;
        }
        if (key == VK_UP && !shift && !ctrl) {
            NavigateHistory(-1);
            return;
        }
        if (key == VK_DOWN && !shift && !ctrl) {
            NavigateHistory(1);
            return;
        }
        if (ctrl && key == 'A') {
            TextEdit::OnKeyDown(key, lParam);
            return;
        }
        if (ctrl && key == 'C') {
            TextEdit::OnKeyDown(key, lParam);
            return;
        }
        if (ctrl && key == 'D') {
            if (eofHandler_) eofHandler_();
            return;
        }
        if (ctrl && key == 'U') {
            input_.clear();
            ApplyCombined(transcript_.size(), true);
            return;
        }
        EnsureCursorInInput();
        if ((key == VK_BACK || key == VK_DELETE) && !HasSelection() &&
            GetCursorPosition() <= static_cast<int>(transcript_.size())) {
            return;
        }
        if (HasSelection() &&
            GetSelectionStart() < static_cast<int>(transcript_.size())) {
            const int selectionEnd = (std::max)(
                GetSelectionEnd(), static_cast<int>(transcript_.size()));
            SetSelection(static_cast<int>(transcript_.size()), selectionEnd);
            if ((key == VK_BACK || key == VK_DELETE) &&
                GetSelectionStart() == GetSelectionEnd()) {
                return;
            }
        }
        TextEdit::OnKeyDown(key, lParam);
        SyncFromControl();
    }

    void OnChar(wchar_t ch) override {
        ResetManualCaret();
        if (ch < 0x20 || ch == 0x7F) return;
        EnsureCursorInInput();
        if (HasSelection() &&
            GetSelectionStart() < static_cast<int>(transcript_.size())) {
            SetSelection(static_cast<int>(transcript_.size()),
                         (std::max)(GetSelectionEnd(),
                                  static_cast<int>(transcript_.size())));
        }
        TextEdit::OnChar(ch);
        SyncFromControl();
    }

    void OnDragOver(DragEventArgs& e) override {
        if (IsHistorySelfDrag(e)) {
            e.effect =
                (e.allowed & DROPEFFECT_COPY) ? DROPEFFECT_COPY
                                               : DROPEFFECT_NONE;
            return;
        }
        TextEdit::OnDragOver(e);
    }

    DWORD OnDrop(DragEventArgs& e) override {
        ResetManualCaret();
        if (IsHistorySelfDrag(e)) {
            if (!(e.allowed & DROPEFFECT_COPY) || !e.data.HasText()) {
                return DROPEFFECT_NONE;
            }
            if (Window* window = GetWindow()) {
                window->FocusElement(this);
            }
            EnsureCursorInInput();
            InsertPlainText(e.data.GetText());
            SyncFromControl();
            e.effect = DROPEFFECT_COPY;
            return DROPEFFECT_COPY;
        }
        return TextEdit::OnDrop(e);
    }

private:
    bool IsHistorySelfDrag(const DragEventArgs& e) const {
        UIElement* source = nullptr;
        std::vector<BYTE> raw;
        if (!e.data.GetFormatData(L"ZufyUI.TextSource", raw) ||
            raw.size() < sizeof(source)) {
            return false;
        }
        std::memcpy(&source, raw.data(), sizeof(source));
        return source == this &&
               GetSelectionStart() <
                   static_cast<int>(transcript_.size());
    }

    void EnsureCursorInInput() {
        const int boundary = static_cast<int>(transcript_.size());
        if (GetCursorPosition() < boundary) {
            SetCursorPosition(boundary);
        }
        if (HasSelection() && GetSelectionStart() < boundary) {
            SetSelection(boundary,
                         (std::max)(GetSelectionEnd(), boundary));
        }
    }

    void SyncFromControl() {
        const std::wstring_view full = GetTextView();
        if (full.size() < transcript_.size()) {
            // Keep the immutable transcript authoritative if a weird edit
            // path touched it.
            ApplyCombined(transcript_.size(), true);
            return;
        }
        const std::wstring_view inputView =
            full.substr(transcript_.size());
        bool changed = false;
        for (const wchar_t ch : inputView) {
            if (ch == L'\r' || ch == L'\n') {
                changed = true;
                break;
            }
        }
        const int cursor = GetCursorPosition();
        if (changed) {
            input_.clear();
            input_.reserve(inputView.size());
            for (const wchar_t ch : inputView) {
                if (ch != L'\r' && ch != L'\n') input_.push_back(ch);
            }
            ApplyCombined(transcript_.size() + input_.size(), true);
            return;
        }
        input_.assign(inputView.data(), inputView.size());
        const int boundary = static_cast<int>(transcript_.size());
        if (cursor < boundary) SetCursorPosition(boundary);
    }

    void ApplyCombined(std::size_t cursorPosition, bool revealCursor) {
        syncing_ = true;
        std::wstring combined = transcript_;
        combined += input_;
        SetText(std::move(combined));
        SetCursorPosition(static_cast<int>(
            (std::min)(cursorPosition, transcript_.size() + input_.size())));
        if (revealCursor) {
            SetCursorPosition(
                static_cast<int>(transcript_.size() + input_.size()));
        }
        syncing_ = false;
    }

    void AddHistory(std::wstring line) {
        if (!line.empty() &&
            (history_.empty() || history_.back() != line)) {
            history_.push_back(std::move(line));
            if (history_.size() > 200) history_.erase(history_.begin());
        }
        historyIndex_ = history_.size();
        savedDraft_.clear();
    }

    void NavigateHistory(int direction) {
        if (history_.empty()) return;
        if (historyIndex_ == history_.size()) savedDraft_ = input_;
        if (direction < 0) {
            if (historyIndex_ == 0) return;
            --historyIndex_;
        } else {
            if (historyIndex_ + 1 < history_.size()) {
                ++historyIndex_;
            } else {
                historyIndex_ = history_.size();
                input_ = savedDraft_;
                ApplyCombined(transcript_.size() + input_.size(), true);
                return;
            }
        }
        input_ = history_[historyIndex_];
        ApplyCombined(transcript_.size() + input_.size(), true);
    }

    std::wstring transcript_;
    std::wstring input_;
    std::wstring savedDraft_;
    std::vector<std::wstring> history_;
    std::size_t historyIndex_ = 0;
    std::function<void(const std::wstring&)> submitHandler_;
    std::function<void()> eofHandler_;
    bool syncing_ = false;
};

struct OutputChunk {
    bool stderrStream = false;
    std::vector<std::uint8_t> bytes;
};

struct RunUiState {
    std::mutex mutex;
    std::wstring command;
    std::wstring directory;
    std::wstring privilege;
    std::wstring displayName;
    std::wstring startedAt;
    TextEncoding encoding = TextEncoding::Utf8;
    std::shared_ptr<BrokerInteractiveSession> session;
    std::mutex ioMutex;
    std::condition_variable ioSpaceAvailable;
    std::deque<OutputChunk> output;
    std::size_t outputBytes = 0;
    std::deque<OutputChunk> history;
    std::size_t historyBytes = 0;
    bool outputDropped = false;
    bool redirectPending = false;
};

struct NaturalConsoleUiState {
    std::mutex mutex;
    bool done = false;
    Reply reply;
    std::wstring error;
    std::wstring command;
    std::wstring displayName;
    std::wstring privilege;
    std::wstring startedAt;
};

}  // namespace

class BrokerWindow::Impl {
public:
    explicit Impl(BrokerService& service) : service_(service) {}
    ~Impl() { service_.SetConfirmationHandler({}); }

    bool Start() {
        uiThreadId_ = GetCurrentThreadId();
        ThemeManager::SetFollowSystem(true);
        std::wstring title = L"ZBroker 管理员服务";
        if (!ActiveInstance().IsDefault()) {
            title += L" · 实例 " + ActiveInstance().id;
        }
        if (!window_.Create(1120, 700, title)) return false;
        window_.SetAccessibilityEnabled(false);
        service_.SetConfirmationHandler(
            [this](const ConfirmationRequest& request) {
                return ConfirmOnUi(request);
            });
        window_.SetMinSize(900, 560);
        window_.SetBackdrop(Backdrop::Mica, 0x00000000);
        window_.SetIcon(LoadAppIcon(GetSystemMetrics(SM_CXICON),
                                    GetSystemMetrics(SM_CXICON)),
                        LoadAppIcon(GetSystemMetrics(SM_CXSMICON),
                                    GetSystemMetrics(SM_CXSMICON)));

        BuildLayout();
        BuildTray();

        window_.Closing.connect([this](bool* cancel) {
            if (exiting_) return;
            if (trayAdded_) {
                if (cancel) *cancel = true;
                window_.Hide();
            } else {
                RequestStop();
            }
        });

        refreshTimer_ = window_.CreateTimer(400);
        refreshTimer_->Tick.connect([this] { Refresh(); });
        runTimer_ = window_.CreateTimer(16);
        runTimer_->Tick.connect([this] {
            if (exiting_) return;
            PollRunFromWindow();
            if (runIoOutput_) runIoOutput_->TickManualCaret();
            if (runOutput_) runOutput_->TickManualCaret();
            if (policyCallerList_) policyCallerList_->TickManualCaret();
        });
        Refresh();
        window_.Show();
        return true;
    }

    void Run() { window_.Run(); }
    void StopFromOwner() { RequestStop(); }

private:
    ConfirmationDecision ShowZufyConfirmation(
        const ConfirmationRequest& request) {
        MessageBox::SetLanguage(MessageBox::Lang::Chinese);
        auto content = std::make_shared<ColumnBox>();
        content->SetSpacing(10.0f);
        auto prompt = std::make_shared<Label>(request.message);
        prompt->SetTextOverflow(Label::TextOverflow::Wrap);
        content->AddChild(prompt);
        auto reasonLabel = std::make_shared<Label>(
            request.reasonLabel.empty()
                ? L"拒绝原因（可填写，拒绝时会写入回复和审计）"
                : request.reasonLabel);
        reasonLabel->SetFontSize(12.0f);
        content->AddChild(reasonLabel);
        auto reason = std::make_shared<TextBox>();
        reason->SetFillWidth(true);
        reason->SetHeight(34.0f);
        reason->SetMaxLength(300);
        reason->SetCursorBlinkInterval(0.0f);
        reason->SetPlaceholder(
            request.reasonPlaceholder.empty()
                ? L"例如：目标不明、来源不可信、当前正在更新"
                : request.reasonPlaceholder);
        content->AddChild(reason);
        MessageBox box(&window_, request.title, content,
                       MessageBox::Icon::Warning,
                       FastButton::Yes | FastButton::No, false);
        box.SetAccessibilityEnabled(false);
        box.RunModal(&window_);
        ConfirmationDecision decision;
        decision.confirmed = box.GetResult() == FastButton::Yes;
        decision.reason = Trim(reason->GetText());
        return decision;
    }

    ConfirmationDecision ConfirmOnUi(const ConfirmationRequest& request) {
        if (GetCurrentThreadId() == uiThreadId_) {
            return ShowZufyConfirmation(request);
        }
        auto promise =
            std::make_shared<std::promise<ConfirmationDecision>>();
        auto future = promise->get_future();
        const bool queued = detail::QueueToUIThread(
            [this, request, promise] {
                promise->set_value(ShowZufyConfirmation(request));
            });
        if (!queued) return {};
        return future.get();
    }

    std::shared_ptr<Card> MakeMetricCard(const std::wstring& title,
                                         std::shared_ptr<Label>* value,
                                         const std::wstring& hint) {
        auto card = std::make_shared<Card>();
        card->SetFillWidth(true);
        card->SetPadding(18.0f);

        auto column = std::make_shared<ColumnBox>();
        column->SetSpacing(4.0f);
        auto titleLabel = std::make_shared<Label>(title);
        titleLabel->SetFontSize(13.0f);
        titleLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        column->AddChild(titleLabel);

        auto valueLabel = std::make_shared<Label>(L"—");
        valueLabel->SetFontSize(25.0f);
        valueLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        column->AddChild(valueLabel);
        *value = valueLabel;

        auto hintLabel = std::make_shared<Label>(hint);
        hintLabel->SetFontSize(12.0f);
        hintLabel->SetTextOverflow(Label::TextOverflow::Ellipsis);
        column->AddChild(hintLabel);
        card->SetContent(column);
        card->SetToolTip(title + L"\r\n" + hint);
        return card;
    }

    void BuildLayout() {
        auto root = window_.GetRootColumnBox();
        root->SetMargin(Thickness(18.0f, 14.0f, 18.0f, 16.0f));
        root->SetSpacing(0.0f);

        tabs_ = std::make_shared<TabView>();
        tabs_->SetFillWidth(true);
        tabs_->SetFillHeight(true);

        auto page = std::make_shared<Page>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetPadding(16.0f);
        auto body = std::make_shared<ColumnBox>();
        body->SetFillWidth(true);
        body->SetFillHeight(true);
        body->SetSpacing(14.0f);
        page->SetLayout(body);

        auto heroCard = std::make_shared<Card>();
        heroCard->SetFillWidth(true);
        heroCard->SetPadding(20.0f);
        auto hero = std::make_shared<RowBox>();
        hero->SetSpacing(18.0f);

        auto brand = std::make_shared<ColumnBox>();
        brand->SetSpacing(5.0f);
        brand->SetFillWidth(true);
        auto title = std::make_shared<Label>(L"ZBroker");
        title->SetFontSize(29.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        brand->AddChild(title);
        std::wstring subtitleText =
            L"单文件 Windows 管理员处理服务 · 8 路本机管道 · 请求全程审计";
        if (!ActiveInstance().IsDefault()) {
            subtitleText += L" · 备用实例 " + ActiveInstance().id;
        }
        auto subtitle = std::make_shared<Label>(subtitleText);
        subtitle->SetFontSize(14.0f);
        subtitle->SetTextOverflow(Label::TextOverflow::Ellipsis);
        brand->AddChild(subtitle);
        auditPathLabel_ =
            std::make_shared<Label>(L"审计日志：" + service_.Audit().Path());
        auditPathLabel_->SetFontSize(12.0f);
        auditPathLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        auditPathLabel_->SetToolTip(service_.Audit().Path());
        brand->AddChild(auditPathLabel_);
        hero->AddChild(brand);

        statusBadge_ = std::make_shared<Label>(L"● 服务运行中");
        statusBadge_->SetAlignment(Label::HAlign::Center, Label::VAlign::Center);
        statusBadge_->SetPadding(Thickness(12.0f, 7.0f, 12.0f, 7.0f));
        statusBadge_->SetBackgroundCornerRadius(15.0f);
        statusBadge_->SetBackgroundColor(Argb(36, 25, 135, 84));
        statusBadge_->SetTextColor(Argb(255, 24, 125, 75));
        statusBadge_->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        hero->AddChild(statusBadge_);
        heroCard->SetContent(hero);
        body->AddChild(heroCard);

        auto metrics = std::make_shared<RowBox>();
        metrics->SetSpacing(12.0f);
        auto serviceCard = MakeMetricCard(
            L"服务进程", &pidValue_,
            L"本机命名管道服务端 · 点击卡片复制 PID");
        serviceCard->SetClickEnabled(true);
        serviceCard->SetToolTip(
            L"点击复制服务进程 PID：" +
            std::to_wstring(GetCurrentProcessId()) +
            L"\r\n镜像：" + GetModulePath() +
            L"\r\n管道：" + ActiveInstance().pipeName);
        serviceCard->Clicked.connect(
            [this] { CopyServicePidToClipboard(); });
        metrics->AddChild(serviceCard);
        metrics->AddChild(MakeMetricCard(L"本次审计事件", &totalValue_,
                                         L"界面保留最近 250 条"));
        metrics->AddChild(MakeMetricCard(L"已放行 / 成功", &successValue_,
                                         L"通过认证并完成处理"));
        metrics->AddChild(MakeMetricCard(L"拒绝 / 失败", &problemsValue_,
                                         L"认证拒绝、策略拒绝或执行失败"));
        body->AddChild(metrics);

        overviewNoticeLabel_ = std::make_shared<Label>(
            L"提示：点击“服务进程”卡片可复制 PID；任务与最近审计请求已统一到“任务管理”页。");
        overviewNoticeLabel_->SetFillWidth(true);
        overviewNoticeLabel_->SetFontSize(13.0f);
        overviewNoticeLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        overviewNoticeLabel_->SetToolTip(overviewNoticeLabel_->GetText());
        body->AddChild(overviewNoticeLabel_);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(36.0f);
        auto note = std::make_shared<Label>(
            L"普通权限程序通过同一个 ZBroker.exe 提交固定白名单请求");
        note->SetFontSize(12.0f);
        note->SetTextOverflow(Label::TextOverflow::Ellipsis);
        note->SetFillWidth(true);
        actions->AddChild(note);

        auto openLog = std::make_shared<Button>(L"打开日志");
        openLog->SetWidth(104.0f);
        openLog->SetHeight(34.0f);
        openLog->SetHorizontalStretchWeight(0.0f);
        openLog->SetToolTip(service_.Audit().Path());
        openLog->Clicked.connect([this] { OpenAuditLog(); });
        actions->AddChild(openLog);

        auto hide = std::make_shared<Button>(L"隐藏到托盘");
        hide->SetWidth(124.0f);
        hide->SetHeight(34.0f);
        hide->SetHorizontalStretchWeight(0.0f);
        hide->Clicked.connect([this] {
            if (trayAdded_) window_.Hide();
        });
        actions->AddChild(hide);

        auto refresh = std::make_shared<Button>(L"刷新");
        refresh->SetWidth(86.0f);
        refresh->SetHeight(34.0f);
        refresh->SetHorizontalStretchWeight(0.0f);
        refresh->Clicked.connect([this] { Refresh(); });
        actions->AddChild(refresh);

        auto exit = std::make_shared<Button>(L"退出服务");
        exit->SetWidth(104.0f);
        exit->SetHeight(34.0f);
        exit->SetHorizontalStretchWeight(0.0f);
        exit->SetColors(Argb(255, 196, 43, 28),
                        Argb(255, 173, 35, 22),
                        Argb(255, 143, 28, 18));
        exit->Clicked.connect([this] { RequestStop(); });
        actions->AddChild(exit);
        body->AddChild(actions);

        tabs_->AddTab(L"服务概览", page);
        tabs_->AddTab(L"运行命令", BuildRunPage());
        tabs_->AddTab(L"任务管理", BuildTasksPage());
        tabs_->AddTab(L"安全设置", BuildSettingsPage());
        root->AddChild(tabs_);
    }

    std::shared_ptr<UIElement> BuildRunPage() {
        auto page = std::make_shared<ColumnBox>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        auto pageScroll = std::make_shared<ScrollViewer>();
        pageScroll->SetFillWidth(true);
        pageScroll->SetFillHeight(true);
        pageScroll->SetVerticalScrollEnabled(true);
        pageScroll->SetContentMargin(Thickness(0.0f, 0.0f, 8.0f, 0.0f));
        auto content = std::make_shared<ColumnBox>();
        content->SetFillWidth(true);
        content->SetSpacing(12.0f);
        content->SetMargin(Thickness(12.0f, 10.0f, 12.0f, 10.0f));
        pageScroll->SetContent(content);
        page->AddChild(pageScroll);

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(22.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"在 ZBroker 内运行命令");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto description = std::make_shared<Label>(
            L"选择权限层与编码后：窗口内控制台通过长连接实时中转 STDIO；"
            L"自然控制台按系统启动类运行。敏感参数只经 STDIO 输入，不会进入命令行和审计。");
        description->SetFontSize(13.0f);
        description->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(description);
        intro->SetContent(introColumn);
        content->AddChild(intro);

        auto editorCard = std::make_shared<Card>();
        editorCard->SetFillWidth(true);
        editorCard->SetPadding(20.0f);
        auto editorColumn = std::make_shared<ColumnBox>();
        editorColumn->SetSpacing(10.0f);

        auto privilegeRow = std::make_shared<RowBox>();
        privilegeRow->SetSpacing(10.0f);
        privilegeRow->SetHeight(36.0f);
        auto privilegeLabel = std::make_shared<Label>(L"执行权限");
        privilegeLabel->SetWidth(92.0f);
        privilegeLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        privilegeRow->AddChild(privilegeLabel);
        runPrivilege_ = std::make_shared<ComboBox>();
        runPrivilege_->SetWidth(250.0f);
        runPrivilege_->SetHeight(36.0f);
        runPrivilege_->SetHorizontalStretchWeight(0.0f);
        runPrivilege_->AddItem(PrivilegeDisplayName(PrivilegeLevel::Admin));
        runPrivilege_->AddItem(
            PrivilegeDisplayName(PrivilegeLevel::TrustedInstaller));
        runPrivilege_->AddItem(PrivilegeDisplayName(PrivilegeLevel::Standard));
        runPrivilege_->AddItem(PrivilegeDisplayName(PrivilegeLevel::Guest));
        runPrivilege_->SelectionChanged.connect(
            [this](int) { UpdatePrivilegeDescription(); });
        runPrivilege_->SetSelectedIndex(2);
        privilegeRow->AddChild(runPrivilege_);
        auto privilegeHint = std::make_shared<Label>(L"");
        privilegeHint->SetFillWidth(true);
        privilegeHint->SetFontSize(12.0f);
        privilegeHint->SetTextOverflow(Label::TextOverflow::Ellipsis);
        privilegeDetailLabel_ = privilegeHint;
        privilegeRow->AddChild(privilegeHint);
        editorColumn->AddChild(privilegeRow);

        auto commandRow = std::make_shared<RowBox>();
        commandRow->SetSpacing(10.0f);
        commandRow->SetHeight(36.0f);
        auto commandLabel = std::make_shared<Label>(L"命令行");
        commandLabel->SetWidth(92.0f);
        commandLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        commandRow->AddChild(commandLabel);
        runCommand_ = std::make_shared<TextBox>();
        runCommand_->SetFillWidth(true);
        runCommand_->SetHeight(36.0f);
        runCommand_->SetMaxLength(30000);
        // TextBox keeps its caret visible when blink is disabled and stops
        // requesting a continuous vblank animation while focused.
        runCommand_->SetCursorBlinkInterval(0.0f);
        runCommand_->SetPlaceholder(
            L"例如：cmd.exe /d /c whoami /groups > work\\whoami.txt");
        commandRow->AddChild(runCommand_);
        editorColumn->AddChild(commandRow);

        auto directoryRow = std::make_shared<RowBox>();
        directoryRow->SetSpacing(10.0f);
        directoryRow->SetHeight(36.0f);
        auto directoryLabel = std::make_shared<Label>(L"工作目录");
        directoryLabel->SetWidth(92.0f);
        directoryLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        directoryRow->AddChild(directoryLabel);
        runDirectory_ = std::make_shared<TextBox>();
        runDirectory_->SetFillWidth(true);
        runDirectory_->SetHeight(36.0f);
        runDirectory_->SetMaxLength(30000);
        runDirectory_->SetCursorBlinkInterval(0.0f);
        runDirectory_->SetPlaceholder(L"C:\\Windows\\System32");
        runDirectory_->SetText(CurrentDirectory());
        directoryRow->AddChild(runDirectory_);
        editorColumn->AddChild(directoryRow);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(36.0f);
        runButton_ = std::make_shared<SplitButton>(L"窗口内控制台运行");
        runButton_->SetWidth(176.0f);
        runButton_->SetHeight(36.0f);
        runButton_->SetHorizontalStretchWeight(0.0f);
        runButton_->SetDropWriteBack(false);
        runButton_->SetDropOpenOnClick(false);
        runButton_->SetToolTip(
            L"直接在右侧终端中实时输入输出；任务运行时主按钮变为结束任务，右侧箭头提供挂起/恢复");
        runTaskMenu_ = std::make_shared<Menu>();
        runTaskMenu_->items.push_back(Menu::MakeItem(
            L"挂起任务", [this] { ChangeInWindowTaskState(true); }));
        runTaskMenu_->items.push_back(Menu::MakeItem(
            L"恢复任务", [this] { ChangeInWindowTaskState(false); }));
        runTaskMenu_->onOpening = [this](Menu& menu) {
            if (menu.items.size() >= 2) {
                menu.items[0]->enabled = !inWindowTaskSuspended_;
                menu.items[1]->enabled = inWindowTaskSuspended_;
            }
        };
        runButton_->SetMenu(nullptr);
        runButton_->Clicked.connect([this] { OnRunTaskButtonClicked(); });
        actions->AddChild(runButton_);
        runConsoleButton_ = std::make_shared<Button>(L"自然控制台运行");
        runConsoleButton_->SetWidth(196.0f);
        runConsoleButton_->SetHeight(36.0f);
        runConsoleButton_->SetHorizontalStretchWeight(0.0f);
        runConsoleButton_->SetToolTip(
            L"空闲时按自然启动类运行；任务运行时改为分配新控制台并重定向标准输入输出");
        runConsoleButton_->Clicked.connect(
            [this] { HandleConsoleButton(); });
        actions->AddChild(runConsoleButton_);
        auto clear = std::make_shared<Button>(L"清空结果");
        clear->SetWidth(104.0f);
        clear->SetHeight(36.0f);
        clear->SetHorizontalStretchWeight(0.0f);
        clear->Clicked.connect([this] {
            if (runOutput_) runOutput_->Clear();
        });
        actions->AddChild(clear);
        runStatusLabel_ = std::make_shared<Label>(
            L"选择权限并输入命令。默认选中标准用户。");
        runStatusLabel_->SetFillWidth(true);
        runStatusLabel_->SetFontSize(12.0f);
        runStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        actions->AddChild(runStatusLabel_);
        editorColumn->AddChild(actions);
        editorCard->SetContent(editorColumn);
        content->AddChild(editorCard);

        auto split = std::make_shared<SplitView>();
        split->SetHeight(390.0f);
        split->SetOrientation(SplitView::Orientation::Vertical);
        split->SetSplitRatio(0.50f);
        split->SetSplitterWidth(8.0f);
        split->SetMinFirst(330.0f);
        split->SetMinSecond(380.0f);
        split->SetCollapseEnabled(false);
        split->SetAutoCollapseOnInsufficientSpace(false);

        auto leftColumn = std::make_shared<ColumnBox>();
        leftColumn->SetFillWidth(true);
        leftColumn->SetFillHeight(true);
        leftColumn->SetSpacing(6.0f);
        leftColumn->SetMargin(Thickness(2.0f, 2.0f, 8.0f, 2.0f));
        auto outputTitle = std::make_shared<RowBox>();
        outputTitle->SetSpacing(8.0f);
        auto outputLabel = std::make_shared<Label>(L"应用执行记录");
        outputLabel->SetFontSize(16.0f);
        outputLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        outputTitle->AddChild(outputLabel);
        auto outputSpacer = std::make_shared<Label>(L"");
        outputSpacer->SetFillWidth(true);
        outputTitle->AddChild(outputSpacer);
        auto outputHint = std::make_shared<Label>(
            L"权限 / PID / 任务 / 退出码 / 审计摘要");
        outputHint->SetFontSize(11.5f);
        outputTitle->AddChild(outputHint);
        leftColumn->AddChild(outputTitle);
        runOutput_ = std::make_shared<SteadyCaretTextEdit>();
        runOutput_->SetFillWidth(true);
        runOutput_->SetFillHeight(true);
        runOutput_->SetReadOnly(true);
        runOutput_->SetShowLineNumbers(false);
        runOutput_->SetWrapMode(TextEdit::WrapMode::WidgetWidth);
        runOutput_->SetPlaceholder(L"应用执行状态将显示在这里");
        {
            FontSpec font;
            font.familyName = L"Consolas";
            font.size = 13.0f;
            runOutput_->SetBaseFont(font);
        }
        leftColumn->AddChild(runOutput_);

        auto rightColumn = std::make_shared<ColumnBox>();
        rightColumn->SetFillWidth(true);
        rightColumn->SetFillHeight(true);
        rightColumn->SetSpacing(6.0f);
        rightColumn->SetMargin(Thickness(8.0f, 2.0f, 2.0f, 2.0f));
        auto ioHeader = std::make_shared<RowBox>();
        ioHeader->SetSpacing(8.0f);
        auto ioTitle = std::make_shared<Label>(L"STDIO 交互输出");
        ioTitle->SetFontSize(16.0f);
        ioTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        ioHeader->AddChild(ioTitle);
        auto ioSpacer = std::make_shared<Label>(L"");
        ioSpacer->SetFillWidth(true);
        ioHeader->AddChild(ioSpacer);
        auto encodingLabel = std::make_shared<Label>(L"编码");
        encodingLabel->SetFontSize(12.0f);
        ioHeader->AddChild(encodingLabel);
        runEncoding_ = std::make_shared<ComboBox>();
        runEncoding_->SetWidth(142.0f);
        runEncoding_->SetHeight(30.0f);
        runEncoding_->SetHorizontalStretchWeight(0.0f);
        for (const TextEncoding encoding :
             {TextEncoding::Utf8, TextEncoding::Gbk, TextEncoding::Oem,
              TextEncoding::Ansi, TextEncoding::Utf16LE}) {
            runEncoding_->AddItem(TextEncodingDisplayName(encoding));
        }
        runEncoding_->SetSelectedIndex(2);
        runEncoding_->SelectionChanged.connect(
            [this](int index) { OnRunEncodingChanged(index); });
        ioHeader->AddChild(runEncoding_);
        rightColumn->AddChild(ioHeader);
        auto terminal = std::make_shared<TerminalEdit>();
        runIoOutput_ = terminal;
        runIoOutput_->SetFillWidth(true);
        runIoOutput_->SetFillHeight(true);
        terminal->SetSubmitHandler(
            [this](const std::wstring& line) { SubmitUiLine(line); });
        terminal->SetEofHandler([this] {
            if (runState_ && runState_->session &&
                runState_->session->IsActive()) {
                runState_->session->CloseInput();
                if (runIoStatusLabel_) {
                    runIoStatusLabel_->SetText(L"已发送输入结束（Ctrl+D）");
                }
            }
        });
        rightColumn->AddChild(runIoOutput_);
        auto ioActions = std::make_shared<RowBox>();
        ioActions->SetSpacing(8.0f);
        ioActions->SetHeight(30.0f);
        runIoStatusLabel_ = std::make_shared<Label>(
            L"直接在终端末尾输入，Enter 发送；↑/↓ 历史；Ctrl+U 清行；Ctrl+D 结束输入");
        runIoStatusLabel_->SetFillWidth(true);
        runIoStatusLabel_->SetFontSize(11.5f);
        runIoStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        ioActions->AddChild(runIoStatusLabel_);
        rightColumn->AddChild(ioActions);

        split->SetFirst(leftColumn);
        split->SetSecond(rightColumn);
        content->AddChild(split);
        UpdatePrivilegeDescription();
        UpdateRunTaskButtons();
        return page;
    }

    void UpdatePrivilegeDescription() {
        if (!runPrivilege_ || !privilegeDetailLabel_) return;
        const int index = std::clamp(runPrivilege_->GetSelectedIndex(), 0, 3);
        const auto level = static_cast<PrivilegeLevel>(index);
        privilegeDetailLabel_->SetText(PrivilegeDescription(level));
        privilegeDetailLabel_->SetToolTip(PrivilegeDescription(level));
    }

    static TextEncoding RunEncodingAt(int index) {
        static constexpr TextEncoding kEncodings[] = {
            TextEncoding::Utf8, TextEncoding::Gbk, TextEncoding::Oem,
            TextEncoding::Ansi, TextEncoding::Utf16LE};
        return kEncodings[std::clamp(index, 0, 4)];
    }

    void OnRunEncodingChanged(int index) {
        const TextEncoding encoding = RunEncodingAt(index);
        if (!runState_ || !runState_->session ||
            !runState_->session->IsActive()) {
            if (runIoStatusLabel_) {
                runIoStatusLabel_->SetText(
                    L"编码已选择：" +
                    std::wstring(TextEncodingDisplayName(encoding)));
            }
            return;
        }
        std::vector<OutputChunk> history;
        {
            std::lock_guard<std::mutex> lock(runState_->ioMutex);
            runState_->encoding = encoding;
            runState_->output.clear();
            runState_->outputBytes = 0;
            runState_->ioSpaceAvailable.notify_all();
            history.assign(runState_->history.begin(),
                           runState_->history.end());
        }
        stdoutDecoder_.Reset(encoding);
        stderrDecoder_.Reset(encoding);
        terminalBuffer_.Reset();
        terminalRenderDirty_ = false;
        lastTranscriptRefreshTick_ = 0;
        for (const auto& chunk : history) {
            const std::wstring text =
                chunk.stderrStream ? stderrDecoder_.Decode(chunk.bytes)
                                   : stdoutDecoder_.Decode(chunk.bytes);
            if (!text.empty()) terminalBuffer_.Feed(text);
        }
        if (runIoOutput_) {
            runIoOutput_->SetTranscript(terminalBuffer_.TextView());
        }
        if (runIoStatusLabel_) {
            runIoStatusLabel_->SetText(
                L"已切换编码：" +
                std::wstring(TextEncodingDisplayName(encoding)) +
                L"（已按新编码重放当前会话输出）");
        }
    }

    std::uint64_t CurrentInWindowTaskId() const {
        if (!runState_ || !runState_->session) return 0;
        return runState_->session->TaskId();
    }

    std::wstring CurrentInWindowTaskTarget() const {
        const std::uint64_t taskId = CurrentInWindowTaskId();
        std::wstring target = L"#" + std::to_wstring(taskId);
        if (runState_ && runState_->session) {
            const std::uint32_t pid = runState_->session->ProcessId();
            if (pid != 0) target += L" PID " + std::to_wstring(pid);
        }
        return target;
    }

    void UpdateRunTaskButtons() {
        if (!runButton_ || !runConsoleButton_) return;
        const bool active =
            runBusy_ && runState_ && runState_->session;
        if (active) {
            runButton_->SetMenu(runTaskMenu_);
            runButton_->SetText(inWindowTaskSuspended_ ? L"恢复任务"
                                                        : L"结束任务");
            runButton_->SetEnabled(true);
            runConsoleButton_->SetText(L"分配新控制台并重定向");
            runConsoleButton_->SetEnabled(!runState_->redirectPending);
            runConsoleButton_->SetToolTip(
                L"窗口内任务运行时：分配新的真实控制台，并把标准输入输出重定向到该控制台");
        } else {
            inWindowTaskSuspended_ = false;
            runButton_->SetMenu(nullptr);
            runButton_->SetText(L"窗口内控制台运行");
            runButton_->SetEnabled(true);
            runConsoleButton_->SetText(L"自然控制台运行");
            runConsoleButton_->SetEnabled(true);
            runConsoleButton_->SetToolTip(
                L"按自然启动类运行命令；不强制分配或重定向真实控制台");
        }
    }

    void OnRunTaskButtonClicked() {
        if (!runBusy_ || !runState_ || !runState_->session) {
            StartRunFromWindow();
            return;
        }
        if (inWindowTaskSuspended_) {
            ChangeInWindowTaskState(false);
            return;
        }
        ConfirmTerminateInWindowTask();
    }

    void ChangeInWindowTaskState(bool suspend) {
        if (!runBusy_ || !runState_) return;
        const std::uint64_t taskId = CurrentInWindowTaskId();
        if (taskId == 0) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(
                    L"任务仍在启动，尚未取得可操作的任务 ID");
            }
            return;
        }
        std::wstring error;
        const bool ok =
            suspend ? service_.SuspendTask(taskId, false, &error)
                    : service_.ResumeTask(taskId, false, &error);
        if (!ok) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(
                    (suspend ? L"挂起任务失败：" : L"恢复任务失败：") +
                    error);
                runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            }
            return;
        }
        inWindowTaskSuspended_ = suspend;
        UpdateRunTaskButtons();
        const std::wstring message =
            (suspend ? L"已挂起任务 " : L"已恢复任务 ") +
            CurrentInWindowTaskTarget();
        if (runStatusLabel_) {
            runStatusLabel_->SetText(message);
            runStatusLabel_->SetTextColor(suspend
                                               ? Argb(255, 154, 103, 0)
                                               : Argb(255, 24, 125, 75));
        }
        if (runOutput_) {
            runOutput_->AppendPlainText(L"\n[" + CurrentTimeText() + L"] " +
                                        message);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
        }
    }

    void ConfirmTerminateInWindowTask() {
        if (!runBusy_ || !runState_) return;
        const std::uint64_t taskId = CurrentInWindowTaskId();
        if (taskId == 0) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(
                    L"任务仍在启动，尚未取得可操作的任务 ID");
            }
            return;
        }
        const std::wstring target = CurrentInWindowTaskTarget();
        const std::wstring prompt =
            L"确认结束窗口内控制台任务 " + target + L" 吗？\n"
            L"结束后右侧 STDIO 会话也会关闭，该操作不可恢复。";
        ConfirmationRequest request;
        request.title = L"结束任务确认";
        request.message = prompt;
        request.reasonLabel =
            L"终止原因（可填写，会写入任务结果和审计日志）";
        request.reasonPlaceholder =
            L"例如：用户要求停止、任务无响应、需要重新运行";
        const ConfirmationDecision decision =
            ShowZufyConfirmation(request);
        const std::wstring reason =
            decision.reason.empty() ? L"未填写" : decision.reason;
        if (!decision.confirmed) {
            const std::wstring detail =
                L"用户拒绝终止任务｜原因：" + reason;
            service_.Audit().Record(
                GetCurrentProcessId(), GetModulePath(), L"TaskTerminate",
                target, AuditOutcome::Denied, detail, L"",
                L"ZBroker 窗口（本进程）");
            if (runStatusLabel_) {
                runStatusLabel_->SetText(detail);
                runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            }
            if (runOutput_) {
                runOutput_->AppendPlainText(
                    L"\n[" + CurrentTimeText() + L"] " + detail);
                runOutput_->SetCursorPosition(
                    static_cast<int>(runOutput_->GetText().size()));
            }
            return;
        }

        std::wstring error;
        const bool ok =
            service_.TerminateTask(taskId, false, &error, decision.reason);
        if (!ok) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(L"结束任务失败：" + error);
                runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            }
            return;
        }
        inWindowTaskSuspended_ = false;
        UpdateRunTaskButtons();
        const std::wstring detail =
            L"已结束窗口内控制台任务 " + target + L"｜终止原因：" + reason;
        if (runStatusLabel_) {
            runStatusLabel_->SetText(detail);
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
        }
        if (runOutput_) {
            runOutput_->AppendPlainText(
                L"\n[" + CurrentTimeText() + L"] " + detail);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
        }
    }

    void StartRunFromWindow() {
        if (runBusy_ || !runButton_ || !runPrivilege_ || !runCommand_ ||
            !runDirectory_ || !runOutput_ || !runStatusLabel_) {
            return;
        }
        const std::wstring command = Trim(runCommand_->GetText());
        const std::wstring directory = Trim(runDirectory_->GetText());
        if (command.empty()) {
            runStatusLabel_->SetText(L"命令行不能为空");
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        if (directory.empty()) {
            runStatusLabel_->SetText(L"工作目录不能为空");
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        const int index = std::clamp(runPrivilege_->GetSelectedIndex(), 0, 3);
        const auto level = static_cast<PrivilegeLevel>(index);

        auto state = std::make_shared<RunUiState>();
        state->command = command;
        state->directory = directory;
        state->privilege = PrivilegeWireName(level);
        state->displayName = PrivilegeDisplayName(level);
        state->startedAt = CurrentTimeText();
        const int encodingIndex =
            std::clamp(runEncoding_ ? runEncoding_->GetSelectedIndex() : 2,
                       0, 4);
        state->encoding = RunEncodingAt(encodingIndex);
        stdoutDecoder_.Reset(state->encoding);
        stderrDecoder_.Reset(state->encoding);
        state->session = std::make_shared<BrokerInteractiveSession>();
        runState_ = state;
        runBusy_ = true;
        terminalBuffer_.Reset();
        terminalRenderDirty_ = false;
        lastTranscriptRefreshTick_ = 0;
        if (runIoOutput_) {
            runIoOutput_->ResetSession();
        }
        if (runIoStatusLabel_) {
            runIoStatusLabel_->SetText(L"正在建立交互 STDIO 会话…");
        }
        runStatusLabel_->SetText(L"正在以 " + state->displayName +
                                 L" 权限运行交互任务…");
        runStatusLabel_->SetTextColor(Argb(255, 26, 111, 173));
        runOutput_->AppendPlainText(
            L"[" + state->startedAt +
            L"] WINDOW_CONSOLE_START · privilege=" + state->privilege +
            L"\n    cmd=" + command + L"\n    cwd=" + directory +
            L"\n    encoding=" +
            TextEncodingWireName(state->encoding));
        runOutput_->SetCursorPosition(
            static_cast<int>(runOutput_->GetText().size()));

        RunOptions options;
        options.interactive = true;
        options.encoding = state->encoding;
        std::wstring error;
        auto weakState = std::weak_ptr<RunUiState>(state);
        if (!state->session->Start(
                command, level, options,
                [weakState](bool stderrStream,
                            const std::vector<std::uint8_t>& bytes) {
                    auto current = weakState.lock();
                    if (!current) return;
                    std::unique_lock<std::mutex> lock(current->ioMutex);
                    if (!current->ioSpaceAvailable.wait_for(
                            lock, std::chrono::milliseconds(500),
                            [&] {
                                return current->outputBytes <
                                       kQueuedOutputLimit;
                            })) {
                        current->outputDropped = true;
                        return;
                    }
                    OutputChunk chunk;
                    chunk.stderrStream = stderrStream;
                    chunk.bytes = bytes;
                    current->history.push_back(chunk);
                    current->historyBytes += chunk.bytes.size();
                    while (current->historyBytes > kRawHistoryLimit &&
                           !current->history.empty()) {
                        current->historyBytes -=
                            current->history.front().bytes.size();
                        current->history.pop_front();
                    }
                    current->output.push_back(std::move(chunk));
                    current->outputBytes += bytes.size();
                },
                &error, directory)) {
            runState_.reset();
            runBusy_ = false;
            UpdateRunTaskButtons();
            runStatusLabel_->SetText(L"启动交互会话失败：" + error);
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            if (runIoStatusLabel_) runIoStatusLabel_->SetText(L"未启动");
            return;
        }
        if (runIoStatusLabel_) {
            runIoStatusLabel_->SetText(
                L"交互会话运行中 · 可在 STDIN 输入敏感参数");
        }
        UpdateRunTaskButtons();
    }

    void HandleConsoleButton() {
        if (runBusy_ && runState_ && runState_->session) {
            RedirectInWindowTaskToConsole();
            return;
        }
        StartNaturalConsoleFromWindow();
    }

    void RedirectInWindowTaskToConsole() {
        if (!runState_ || !runState_->session ||
            !runState_->session->IsActive()) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(L"当前没有可重定向的窗口内任务");
            }
            return;
        }
        if (runState_->redirectPending) return;
        if (CurrentInWindowTaskId() == 0) {
            if (runStatusLabel_) {
                runStatusLabel_->SetText(
                    L"任务仍在启动，请稍后再重定向到新控制台");
            }
            return;
        }
        SecurityPolicy policy;
        std::wstring policyError;
        if (!LoadPolicy(&policy, &policyError)) {
            runStatusLabel_->SetText(policyError);
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        if (!policy.allowConsole) {
            runStatusLabel_->SetText(
                L"持久策略 AllowConsole=0，禁止把运行中任务重定向到新控制台；"
                L"请在安全设置页启用");
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        std::wstring error;
        if (!runState_->session->RedirectToConsole(runState_->encoding,
                                                   &error)) {
            runStatusLabel_->SetText(L"发送控制台重定向请求失败：" + error);
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        runState_->redirectPending = true;
        UpdateRunTaskButtons();
        runStatusLabel_->SetText(
            L"正在为运行中的任务分配新控制台并重定向标准输入输出…");
        runStatusLabel_->SetTextColor(Argb(255, 26, 111, 173));
    }

    void StartNaturalConsoleFromWindow() {
        if (!runPrivilege_ || !runCommand_ || !runDirectory_ ||
            !runStatusLabel_) {
            return;
        }
        const std::wstring command = Trim(runCommand_->GetText());
        const std::wstring directory = Trim(runDirectory_->GetText());
        if (command.empty() || directory.empty()) {
            runStatusLabel_->SetText(L"命令行和工作目录都不能为空");
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        SecurityPolicy policy;
        std::wstring policyError;
        if (!LoadPolicy(&policy, &policyError)) {
            runStatusLabel_->SetText(policyError);
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        RunOptions options;
        if (!policy.allowWindow) {
            runStatusLabel_->SetText(
                L"持久策略 AllowWindow=0，禁止自然控制台运行；"
                L"请在安全设置页启用");
            runStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            return;
        }
        options.visibleWindow = true;
        const auto level = static_cast<PrivilegeLevel>(
            std::clamp(runPrivilege_->GetSelectedIndex(), 0, 3));
        auto taskState = std::make_shared<NaturalConsoleUiState>();
        taskState->command = command;
        taskState->displayName = PrivilegeDisplayName(level);
        taskState->privilege = PrivilegeWireName(level);
        taskState->startedAt = CurrentTimeText();
        naturalConsoleTasks_.push_back(taskState);
        std::thread([taskState, command, directory, level, options] {
            Reply reply;
            std::wstring error;
            RunProcessViaBroker(command, level, options, &reply, &error,
                                directory);
            std::lock_guard<std::mutex> lock(taskState->mutex);
            taskState->reply = std::move(reply);
            taskState->error = std::move(error);
            taskState->done = true;
        }).detach();
        if (runOutput_) {
            runOutput_->AppendPlainText(
                L"\n[" + taskState->startedAt +
                L"] NATURAL_CONSOLE_START · privilege=" +
                std::wstring(PrivilegeWireName(level)) +
                L"\n    cmd=" + command);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
        }
        runStatusLabel_->SetText(
            L"已提交自然控制台任务；窗口保持空闲，可继续运行下一个任务");
        runStatusLabel_->SetTextColor(Argb(255, 24, 125, 75));
    }

    void PollNaturalConsoleTasks() {
        if (naturalConsoleTasks_.empty() || !runOutput_) return;
        for (auto iterator = naturalConsoleTasks_.begin();
             iterator != naturalConsoleTasks_.end();) {
            const auto state = *iterator;
            bool done = false;
            Reply reply;
            std::wstring error;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                done = state->done;
                if (done) {
                    reply = state->reply;
                    error = state->error;
                }
            }
            if (!done) {
                ++iterator;
                continue;
            }
            std::wstring report =
                L"\n[" + CurrentTimeText() +
                L"] NATURAL_CONSOLE_DONE · privilege=" +
                state->privilege + L"\n    cmd=" + state->command +
                L"\n    ";
            if (!error.empty()) {
                report += L"error=" + error;
            } else {
                report += L"result=" +
                          std::wstring(reply.ok ? L"ok" : L"failed") +
                          L" · code=" + reply.code;
                if (reply.pid) {
                    report += L" · PID=" + std::to_wstring(*reply.pid);
                }
                if (reply.taskId) {
                    report += L" · 任务 ID=" +
                              std::to_wstring(*reply.taskId);
                }
                if (reply.exitCode) {
                    report += L" · 退出码=" +
                              std::to_wstring(*reply.exitCode);
                }
                if (!reply.message.empty()) {
                    report += L"\n    message=" + reply.message;
                }
            }
            runOutput_->AppendPlainText(report);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
            iterator = naturalConsoleTasks_.erase(iterator);
        }
    }

    void PollRunFromWindow() {
        if (!runBusy_ || !runState_) return;
        const auto state = runState_;
        const bool outputDrained = RenderInteractiveOutput(*state);
        bool redirectOk = false;
        std::wstring redirectDetail;
        if (state->session &&
            state->session->TakeRedirectResult(&redirectOk,
                                               &redirectDetail)) {
            state->redirectPending = false;
            if (!redirectOk) {
                if (runStatusLabel_) {
                    runStatusLabel_->SetText(
                        L"重定向到新控制台失败：" + redirectDetail);
                    runStatusLabel_->SetTextColor(
                        Argb(255, 170, 35, 24));
                }
                UpdateRunTaskButtons();
            } else if (runStatusLabel_) {
                runStatusLabel_->SetText(redirectDetail);
                runStatusLabel_->SetTextColor(Argb(255, 26, 111, 173));
            }
        }
        if (state->session && state->session->IsActive()) return;
        if (!outputDrained) return;

        std::wstring error;
        const Reply reply = state->session->Result(&error);
        runState_.reset();
        runBusy_ = false;
        inWindowTaskSuspended_ = false;
        if (error.empty() && reply.code == L"REDIRECTED" &&
            reply.taskId) {
            detachedWindowTaskIds_.push_back(*reply.taskId);
        }
        UpdateRunTaskButtons();

        bool ok = error.empty() && reply.ok;
        const std::wstring completedAt = CurrentTimeText();
        std::wstring report;
        if (!error.empty()) {
            report = L"\n[" + completedAt +
                     L"] WINDOW_CONSOLE_ERROR · error=" + error;
        } else if (reply.code == L"REDIRECTED") {
            report = L"\n[" + completedAt +
                     L"] REDIRECT_TO_CONSOLE";
            if (reply.pid) {
                report += L" · pid=" + std::to_wstring(*reply.pid);
            }
            if (reply.taskId) {
                report += L" · task=" + std::to_wstring(*reply.taskId);
            }
        } else {
            report = L"\n[" + completedAt +
                     L"] WINDOW_CONSOLE_DONE · result=" +
                     std::wstring(reply.ok ? L"ok" : L"failed") +
                     L" · code=" + reply.code;
            if (reply.pid) {
                report += L" · pid=" + std::to_wstring(*reply.pid);
            }
            if (reply.taskId) {
                report += L" · task=" + std::to_wstring(*reply.taskId);
            }
            if (reply.exitCode) {
                report += L" · exit=" +
                          std::to_wstring(*reply.exitCode);
            }
            if (!reply.privilege.empty()) {
                report += L" · privilege=" + reply.privilege;
            }
            if (!reply.message.empty()) {
                report += L"\n    message=" + reply.message;
            }
        }
        if (runOutput_) {
            runOutput_->AppendPlainText(report);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
        }
        if (runStatusLabel_) {
            if (reply.code == L"REDIRECTED") {
                runStatusLabel_->SetText(
                    L"任务已转到真实控制台；窗口已空闲，可开始下一个任务");
                runStatusLabel_->SetTextColor(Argb(255, 24, 125, 75));
            } else {
                runStatusLabel_->SetText(
                    state->displayName +
                    (ok ? L" 任务执行成功"
                        : L" 任务未成功，详见左侧记录"));
                runStatusLabel_->SetTextColor(
                    ok ? Argb(255, 24, 125, 75)
                       : Argb(255, 170, 35, 24));
            }
            runStatusLabel_->SetToolTip(error);
        }
        if (runIoStatusLabel_) {
            if (reply.code == L"REDIRECTED") {
                runIoStatusLabel_->SetText(
                    L"STDIO 已重定向到新控制台 · 窗口内会话已解除");
            } else {
                runIoStatusLabel_->SetText(
                    ok ? L"会话结束 · 退出码 0"
                       : L"会话结束 · 详见左侧状态");
            }
        }
    }

    bool RenderInteractiveOutput(const RunUiState& state) {
        if (!runIoOutput_) return true;
        const ULONGLONG now = GetTickCount64();
        if (lastTranscriptRefreshTick_ != 0 &&
            now - lastTranscriptRefreshTick_ <
                kTranscriptRefreshIntervalMs) {
            return false;
        }
        lastTranscriptRefreshTick_ = now;
        std::deque<OutputChunk> pending;
        bool moreQueued = false;
        {
            RunUiState& mutableState = const_cast<RunUiState&>(state);
            std::lock_guard<std::mutex> lock(mutableState.ioMutex);
            std::size_t budget = kRenderBudgetPerRefresh;
            while (budget > 0 && !mutableState.output.empty()) {
                OutputChunk chunk = std::move(mutableState.output.front());
                mutableState.output.pop_front();
                const std::size_t size = chunk.bytes.size();
                if (size <= budget) {
                    mutableState.outputBytes -= size;
                    budget -= size;
                    pending.push_back(std::move(chunk));
                    continue;
                }
                OutputChunk part;
                part.stderrStream = chunk.stderrStream;
                part.bytes.assign(
                    chunk.bytes.begin(),
                    chunk.bytes.begin() +
                        static_cast<std::ptrdiff_t>(budget));
                chunk.bytes.erase(
                    chunk.bytes.begin(),
                    chunk.bytes.begin() +
                        static_cast<std::ptrdiff_t>(budget));
                mutableState.outputBytes -= budget;
                budget = 0;
                pending.push_back(std::move(part));
                mutableState.output.push_front(std::move(chunk));
            }
            moreQueued = !mutableState.output.empty();
            mutableState.ioSpaceAvailable.notify_all();
        }
        terminalBuffer_.BeginTextViewUpdate();
        if (!pending.empty()) {
            for (const auto& chunk : pending) {
                const std::wstring text =
                    chunk.stderrStream
                        ? stderrDecoder_.Decode(chunk.bytes)
                        : stdoutDecoder_.Decode(chunk.bytes);
                if (!text.empty()) terminalBuffer_.Feed(text);
            }
            terminalRenderDirty_ = true;
        }
        if (!moreQueued && state.session &&
            !state.session->IsActive()) {
            const std::wstring stdoutTail = stdoutDecoder_.Flush();
            const std::wstring stderrTail = stderrDecoder_.Flush();
            if (!stdoutTail.empty()) terminalBuffer_.Feed(stdoutTail);
            if (!stderrTail.empty()) terminalBuffer_.Feed(stderrTail);
            if (!stdoutTail.empty() || !stderrTail.empty()) {
                terminalRenderDirty_ = true;
            }
        }
        const TerminalBuffer::TextUpdate textUpdate =
            terminalBuffer_.EndTextViewUpdate();
        if (!terminalRenderDirty_) return !moreQueued;
        runIoOutput_->SetTranscript(terminalBuffer_.TextView(), &textUpdate);
        terminalRenderDirty_ = false;
        return !moreQueued;
    }

    void SubmitUiLine(const std::wstring& rawLine) {
        if (!runState_ || !runState_->session ||
            !runState_->session->IsActive()) {
            if (runIoStatusLabel_) {
                runIoStatusLabel_->SetText(L"当前没有运行中的交互会话");
            }
            return;
        }
        std::wstring text = rawLine;
        text += L"\r\n";
        const auto bytes = EncodeText(text, runState_->encoding);
        if (!runState_->session->SendInput(bytes)) {
            if (runIoStatusLabel_) {
                runIoStatusLabel_->SetText(L"发送 STDIN 失败");
            }
            return;
        }
        if (runIoStatusLabel_) {
            runIoStatusLabel_->SetText(
                L"已发送 " + std::to_wstring(bytes.size()) + L" 字节 (" +
                TextEncodingDisplayName(runState_->encoding) + L")");
        }
    }

    std::shared_ptr<UIElement> BuildTasksPage() {
        auto page = std::make_shared<Page>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetPadding(16.0f);
        auto body = std::make_shared<ColumnBox>();
        body->SetFillWidth(true);
        body->SetFillHeight(true);
        body->SetSpacing(14.0f);
        page->SetLayout(body);

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(22.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"任务管理");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto description = std::make_shared<Label>(
            L"统一查看代理任务与最近审计请求：上方管理运行中、已挂起和最近完成的任务，"
            L"下方筛选和检查每条客户端请求及结果。挂起/恢复使用 ntdll 的 "
            L"NtSuspendProcess / NtResumeProcess。");
        description->SetFontSize(13.0f);
        description->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(description);
        intro->SetContent(introColumn);
        body->AddChild(intro);

        auto split = std::make_shared<SplitView>();
        split->SetOrientation(SplitView::Orientation::Horizontal);
        split->SetFillWidth(true);
        split->SetFillHeight(true);
        split->SetSplitterWidth(8.0f);
        split->SetSplitRatio(0.48f);
        split->SetMinFirst(180.0f);
        split->SetMinSecond(160.0f);
        split->SetAutoCollapseOnInsufficientSpace(false);
        auto tasksPane = std::make_shared<ColumnBox>();
        tasksPane->SetFillWidth(true);
        tasksPane->SetFillHeight(true);
        tasksPane->SetSpacing(8.0f);

        auto heading = std::make_shared<RowBox>();
        heading->SetSpacing(8.0f);
        auto headingTitle = std::make_shared<Label>(L"代理任务");
        headingTitle->SetFontSize(17.0f);
        headingTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        heading->AddChild(headingTitle);
        auto headingSpacer = std::make_shared<Label>(L"");
        headingSpacer->SetFillWidth(true);
        heading->AddChild(headingSpacer);
        taskSummaryLabel_ = std::make_shared<Label>(L"");
        taskSummaryLabel_->SetFontSize(12.0f);
        heading->AddChild(taskSummaryLabel_);
        tasksPane->AddChild(heading);

        auto filters = std::make_shared<RowBox>();
        filters->SetSpacing(10.0f);
        filters->SetHeight(36.0f);
        taskQuery_ = std::make_shared<TextBox>();
        taskQuery_->SetFillWidth(true);
        taskQuery_->SetHeight(34.0f);
        taskQuery_->SetCursorBlinkInterval(0.0f);
        taskQuery_->SetClearButtonEnabled(true);
        taskQuery_->SetPlaceholder(
            L"筛选任务：任务 ID / PID / 状态 / 权限 / 命令 / 调用者");
        taskQuery_->SetToolTip(
            L"实时筛选当前任务表；多个关键词用空格分隔，需全部命中");
        taskQuery_->TextChanged.connect(
            [this](const std::wstring&) { ApplyTaskView(); });
        filters->AddChild(taskQuery_);
        taskStatusFilter_ = std::make_shared<ComboBox>();
        taskStatusFilter_->SetWidth(176.0f);
        taskStatusFilter_->SetHeight(34.0f);
        taskStatusFilter_->SetHorizontalStretchWeight(0.0f);
        taskStatusFilter_->AddItem(L"全部状态");
        taskStatusFilter_->AddItem(L"活动任务");
        taskStatusFilter_->AddItem(L"运行中");
        taskStatusFilter_->AddItem(L"已挂起");
        taskStatusFilter_->AddItem(L"已完成");
        taskStatusFilter_->AddItem(L"失败");
        taskStatusFilter_->SetSelectedIndex(0);
        taskStatusFilter_->SetToolTip(
            L"实时按任务状态筛选；失败只包括已结束且未成功的任务");
        taskStatusFilter_->SelectionChanged.connect(
            [this](int) { ApplyTaskView(); });
        filters->AddChild(taskStatusFilter_);
        tasksPane->AddChild(filters);

        taskTable_ = std::make_shared<TableView>();
        taskTable_->SetFillWidth(true);
        taskTable_->SetFillHeight(true);
        taskTable_->SetSelectionMode(TableView::SelectionMode::Row);
        taskTable_->SetColumnCount(7);
        taskTable_->SetHorizontalHeaderLabels(
            {L"任务", L"PID", L"状态", L"权限", L"命令", L"调用者",
             L"开始 / 结束"});
        taskTable_->SetColumnWidth(0, 62.0f);
        taskTable_->SetColumnWidth(1, 82.0f);
        taskTable_->SetColumnWidth(2, 92.0f);
        taskTable_->SetColumnWidth(3, 128.0f);
        taskTable_->SetColumnWidth(4, 340.0f);
        taskTable_->SetColumnWidth(5, 250.0f);
        taskTable_->SetColumnWidth(6, 160.0f);
        taskTable_->SetRowHeight(36.0f);
        taskTable_->SelectionChanged.connect([this](int row, int) {
            if (taskSnapshot_ && row >= 0 &&
                row < static_cast<int>(taskSnapshot_->size())) {
                selectedTaskId_ =
                    (*taskSnapshot_)[static_cast<std::size_t>(row)]
                        .info.id;
            } else {
                selectedTaskId_ = 0;
            }
        });
        taskTable_->CellRightClicked.connect([this](int row, int column) {
            taskContextRow_ = row;
            taskContextCol_ = column;
            if (taskSnapshot_ && row >= 0 &&
                row < static_cast<int>(taskSnapshot_->size())) {
                selectedTaskId_ =
                    (*taskSnapshot_)[static_cast<std::size_t>(row)].info.id;
                taskTable_->SelectRow(row);
            }
        });
        taskTable_->SetContextMenuEnabled(true);
        taskTable_->SetContextMenuFactory([this] {
            return BuildTaskContextMenu(taskContextRow_,
                                        taskContextCol_);
        });
        tasksPane->AddChild(taskTable_);

        taskStatusLabel_ = std::make_shared<Label>(
            L"右键任务行可复制、执行任务操作，并切换“包含子进程树 / 显示已完成”；右键空白处可刷新。");
        taskStatusLabel_->SetFillWidth(true);
        taskStatusLabel_->SetFontSize(12.0f);
        taskStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        taskStatusLabel_->SetToolTip(taskStatusLabel_->GetText());
        tasksPane->AddChild(taskStatusLabel_);

        auto auditPane = std::make_shared<ColumnBox>();
        auditPane->SetFillWidth(true);
        auditPane->SetFillHeight(true);
        auditPane->SetSpacing(8.0f);
        auto auditHeading = std::make_shared<RowBox>();
        auditHeading->SetSpacing(8.0f);
        auto auditTitle = std::make_shared<Label>(L"最近请求与审计");
        auditTitle->SetFontSize(17.0f);
        auditTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        auditHeading->AddChild(auditTitle);
        auto auditSpacer = std::make_shared<Label>(L"");
        auditSpacer->SetFillWidth(true);
        auditHeading->AddChild(auditSpacer);
        summaryLabel_ = std::make_shared<Label>(L"");
        summaryLabel_->SetFontSize(12.0f);
        summaryLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        auditHeading->AddChild(summaryLabel_);
        auditPane->AddChild(auditHeading);

        auto auditFilters = std::make_shared<RowBox>();
        auditFilters->SetSpacing(10.0f);
        auditFilters->SetHeight(36.0f);
        auditQuery_ = std::make_shared<TextBox>();
        auditQuery_->SetFillWidth(true);
        auditQuery_->SetHeight(34.0f);
        auditQuery_->SetCursorBlinkInterval(0.0f);
        auditQuery_->SetClearButtonEnabled(true);
        auditQuery_->SetPlaceholder(
            L"筛选审计：时间 / PID / 镜像 / 命令 / 目标 / 结果");
        auditQuery_->SetToolTip(
            L"实时筛选当前审计表；多个关键词用空格分隔，需全部命中");
        auditQuery_->TextChanged.connect(
            [this](const std::wstring&) { ApplyAuditView(); });
        auditFilters->AddChild(auditQuery_);
        auditOutcomeFilter_ = std::make_shared<ComboBox>();
        auditOutcomeFilter_->SetWidth(196.0f);
        auditOutcomeFilter_->SetHeight(34.0f);
        auditOutcomeFilter_->SetHorizontalStretchWeight(0.0f);
        auditOutcomeFilter_->AddItem(L"全部结果");
        auditOutcomeFilter_->AddItem(L"拒绝或失败");
        auditOutcomeFilter_->AddItem(L"成功");
        auditOutcomeFilter_->AddItem(L"拒绝");
        auditOutcomeFilter_->AddItem(L"失败");
        auditOutcomeFilter_->AddItem(L"信息");
        auditOutcomeFilter_->SetSelectedIndex(0);
        auditOutcomeFilter_->SetToolTip(
            L"实时筛选审计结果分类；拒绝或失败包含策略拒绝和执行失败");
        auditOutcomeFilter_->SelectionChanged.connect(
            [this](int) { ApplyAuditView(); });
        auditFilters->AddChild(auditOutcomeFilter_);
        auditPane->AddChild(auditFilters);

        table_ = std::make_shared<TableView>();
        table_->SetFillWidth(true);
        table_->SetFillHeight(true);
        table_->SetColumnCount(5);
        table_->SetHorizontalHeaderLabels(
            {L"时间", L"客户端进程", L"命令", L"目标", L"结果"});
        table_->SetColumnWidth(0, 165.0f);
        table_->SetColumnWidth(1, 205.0f);
        table_->SetColumnWidth(2, 110.0f);
        table_->SetColumnWidth(3, 320.0f);
        table_->SetColumnWidth(4, 250.0f);
        table_->SetRowHeight(36.0f);
        table_->SetContextMenuEnabled(true);
        table_->SetContextMenuFactory([this] {
            return BuildAuditContextMenu(table_->GetContextRow(),
                                         table_->GetContextColumn());
        });
        auditPane->AddChild(table_);

        split->SetFirst(tasksPane);
        split->SetSecond(auditPane);
        body->AddChild(split);
        RefreshTasks();
        return page;
    }

    void RefreshTasks() {
        if (!taskTable_) return;
        std::vector<TaskSnapshot> tasks = service_.ListTaskSnapshots();
        if (!taskShowCompleted_) {
            tasks.erase(
                std::remove_if(tasks.begin(), tasks.end(),
                               [](const TaskSnapshot& task) {
                                   return task.completed;
                               }),
                tasks.end());
        }
        taskBaseSnapshot_ = std::make_shared<
            const std::vector<TaskSnapshot>>(tasks);
        ApplyTaskView();
    }

    void ApplyTaskView() {
        if (!taskTable_ || !taskBaseSnapshot_) return;
        const std::wstring query =
            taskQuery_ ? taskQuery_->GetText() : std::wstring();
        const int statusFilter =
            taskStatusFilter_
                ? taskStatusFilter_->GetSelectedIndex()
                : 0;
        const std::vector<std::wstring> tokens = SearchTokens(query);
        auto visible =
            std::make_shared<std::vector<TaskSnapshot>>();
        visible->reserve(taskBaseSnapshot_->size());
        for (const auto& task : *taskBaseSnapshot_) {
            if (TaskMatchesFilter(task, statusFilter, tokens)) {
                visible->push_back(task);
            }
        }
        const auto nextSnapshot =
            std::shared_ptr<const std::vector<TaskSnapshot>>(visible);
        const bool snapshotChanged =
            !taskSnapshot_ ||
            !SameTaskSnapshots(*taskSnapshot_, *nextSnapshot);
        if (snapshotChanged) {
            taskSnapshot_ = nextSnapshot;
            taskTable_->SetCellLabelProvider(
                static_cast<int>(taskSnapshot_->size()), 7,
                [this, snapshot = taskSnapshot_](int row, int column,
                                                 Label& label) {
                    if (row < 0 ||
                        row >= static_cast<int>(snapshot->size())) {
                        return;
                    }
                    const TaskSnapshot& snapshotTask =
                        (*snapshot)[static_cast<std::size_t>(row)];
                    label.SetTextOverflow(Label::TextOverflow::Ellipsis);
                    const Color textColor =
                        window_.GetTheme().Get(ThemeRole::Text);
                    if (column == 2) {
                        label.SetTextColor(TaskStateColor(snapshotTask));
                    } else {
                        label.SetTextColor(textColor);
                        label.SetThemeManaged(true);
                    }
                    label.SetTextFast(SanitizeOneLine(
                        TaskCellText(snapshotTask, column)));
                });
            for (int row = 0;
                 row < static_cast<int>(taskSnapshot_->size()); ++row) {
                const TaskSnapshot& task =
                    (*taskSnapshot_)[static_cast<std::size_t>(row)];
                for (int column = 0; column < 7; ++column) {
                    taskTable_->SetCellToolTip(
                        row, column,
                        TaskCellTooltipText(task, column));
                }
            }
            if (selectedTaskId_ != 0) {
                int row = -1;
                for (int i = 0;
                     i < static_cast<int>(taskSnapshot_->size()); ++i) {
                    if ((*taskSnapshot_)[static_cast<std::size_t>(i)].info.id ==
                        selectedTaskId_) {
                        row = i;
                        break;
                    }
                }
                if (row < 0) {
                    selectedTaskId_ = 0;
                } else {
                    taskTable_->SelectRow(row);
                }
            }
        } else if (selectedTaskId_ != 0) {
            bool visibleSelection = false;
            for (const auto& task : *taskSnapshot_) {
                if (task.info.id == selectedTaskId_) {
                    visibleSelection = true;
                    break;
                }
            }
            if (!visibleSelection) selectedTaskId_ = 0;
        }
        if (taskSummaryLabel_) {
            std::size_t active = 0;
            std::size_t completed = 0;
            for (const auto& task : *taskBaseSnapshot_) {
                if (task.completed) ++completed;
                else ++active;
            }
            std::wstring summary =
                L"显示 " +
                std::to_wstring(taskSnapshot_->size()) + L" / " +
                std::to_wstring(taskBaseSnapshot_->size()) +
                L" · 活动 " + std::to_wstring(active) +
                L" · 已完成 " + std::to_wstring(completed);
            if (!query.empty() || statusFilter != 0) {
                summary += L" · 已筛选";
            }
            SetLabelTextIfChanged(
                taskSummaryLabel_, summary);
        }
    }

    void ShowTransientNotice(const std::wstring& text) {
        transientNotice_ = text;
        transientNoticeUntil_ = GetTickCount64() + 3500;
        Refresh();
    }

    void CopyServicePidToClipboard() {
        const std::wstring pid = std::to_wstring(GetCurrentProcessId());
        std::wstring error;
        if (CopyTextToClipboard(window_.GetHwnd(), pid, &error)) {
            ShowTransientNotice(L"已复制服务进程 PID：" + pid);
        } else {
            ShowTransientNotice(L"复制服务进程 PID 失败：" + error);
        }
    }

    void CopyTaskValue(const std::wstring& text,
                       const std::wstring& description) {
        std::wstring error;
        if (CopyTextToClipboard(window_.GetHwnd(), text, &error)) {
            SetTaskStatus(L"已复制" + description + L"到剪贴板", true);
        } else {
            SetTaskStatus(L"复制失败：" + error, false);
        }
    }

    void CopyAuditValue(const std::wstring& text,
                        const std::wstring& description) {
        std::wstring error;
        if (CopyTextToClipboard(window_.GetHwnd(), text, &error)) {
            ShowTransientNotice(L"已复制" + description + L"到剪贴板");
        } else {
            ShowTransientNotice(L"复制失败：" + error);
        }
    }

    std::shared_ptr<Menu> BuildTaskContextMenu(int row, int column) {
        auto menu = std::make_shared<Menu>();
        if (taskSnapshot_ && row >= 0 &&
            row < static_cast<int>(taskSnapshot_->size())) {
            const TaskSnapshot task =
                (*taskSnapshot_)[static_cast<std::size_t>(row)];
            const int actualColumn =
                (column >= 0 && column < 7) ? column : 0;
            const std::wstring columnName =
                TaskColumnName(actualColumn);
            menu->AddItem(
                L"复制此单元格（" + columnName + L"）",
                [this, text = TaskCellText(task, actualColumn),
                 description = L"单元格：" + columnName] {
                    CopyTaskValue(text, description);
                });
            menu->AddItem(
                L"复制整行（制表符分隔）",
                [this, text = TaskRowCopyText(task)] {
                    CopyTaskValue(text, L"任务整行");
                });
            menu->AddItem(
                L"复制任务详情",
                [this, text = TaskDetailText(task)] {
                    CopyTaskValue(text, L"任务详情");
                });
            if (!task.completed) {
                menu->AddSeparator();
                const std::uint64_t taskId = task.info.id;
                auto terminate = Menu::MakeItem(
                    L"终止任务",
                    [this, taskId] {
                        selectedTaskId_ = taskId;
                        TaskAction(0);
                    });
                terminate->danger = true;
                menu->items.push_back(terminate);
                if (task.suspended) {
                    menu->AddItem(
                        L"恢复任务",
                        [this, taskId] {
                            selectedTaskId_ = taskId;
                            TaskAction(2);
                        });
                } else {
                    menu->AddItem(
                        L"挂起任务",
                        [this, taskId] {
                            selectedTaskId_ = taskId;
                            TaskAction(1);
                        });
                }
            }
            menu->AddSeparator();
        }
        const bool hasTasks =
            taskSnapshot_ && !taskSnapshot_->empty();
        auto copyAll = Menu::MakeItem(
            L"复制全部任务（制表符分隔）",
            hasTasks
                ? std::function<void()>(
                      [this, text = TaskTableCopyText(*taskSnapshot_)] {
                          CopyTaskValue(text, L"全部任务");
                      })
                : std::function<void()>());
        copyAll->enabled = hasTasks;
        menu->items.push_back(copyAll);
        menu->AddSeparator();
        menu->AddItem(L"刷新任务列表", [this] { RefreshTasks(); });
        auto includeTree = Menu::MakeItem(
            L"包含子进程树",
            [this] { taskIncludeTree_ = !taskIncludeTree_; });
        includeTree->checkable = true;
        includeTree->checked = taskIncludeTree_;
        menu->items.push_back(includeTree);
        auto showCompleted = Menu::MakeItem(
            L"显示已完成",
            [this] {
                taskShowCompleted_ = !taskShowCompleted_;
                RefreshTasks();
            });
        showCompleted->checkable = true;
        showCompleted->checked = taskShowCompleted_;
        menu->items.push_back(showCompleted);
        return menu;
    }

    std::shared_ptr<Menu> BuildAuditContextMenu(int row, int column) {
        auto menu = std::make_shared<Menu>();
        if (auditSnapshot_ && row >= 0 &&
            row < static_cast<int>(auditSnapshot_->size())) {
            const AuditEvent event =
                (*auditSnapshot_)[static_cast<std::size_t>(row)];
            const int actualColumn =
                (column >= 0 && column < 5) ? column : 0;
            const std::wstring columnName =
                AuditColumnName(actualColumn);
            menu->AddItem(
                L"复制此单元格（" + columnName + L"）",
                [this, text = AuditCellText(event, actualColumn),
                 description = L"审计单元格：" + columnName] {
                    CopyAuditValue(text, description);
                });
            menu->AddItem(
                L"复制整行（制表符分隔）",
                [this, text = AuditRowCopyText(event)] {
                    CopyAuditValue(text, L"审计整行");
                });
            menu->AddItem(
                L"复制审计详情",
                [this, text = AuditDetailText(event)] {
                    CopyAuditValue(text, L"审计详情");
                });
            menu->AddSeparator();
        }
        const bool hasEvents =
            auditSnapshot_ && !auditSnapshot_->empty();
        auto copyAll = Menu::MakeItem(
            L"复制全部审计记录（制表符分隔）",
            hasEvents
                ? std::function<void()>(
                      [this, text = AuditTableCopyText(*auditSnapshot_)] {
                          CopyAuditValue(text, L"全部审计记录");
                      })
                : std::function<void()>());
        copyAll->enabled = hasEvents;
        menu->items.push_back(copyAll);
        menu->AddSeparator();
        menu->AddItem(L"打开审计日志", [this] { OpenAuditLog(); });
        menu->AddItem(L"刷新", [this] { Refresh(); });
        return menu;
    }

    void SetTaskStatus(const std::wstring& text, bool ok) {
        if (!taskStatusLabel_) return;
        taskStatusLabel_->SetText(text);
        taskStatusLabel_->SetTextColor(
            ok ? Argb(255, 24, 125, 75) : Argb(255, 170, 35, 24));
        taskStatusLabel_->SetToolTip(text);
    }

    void TaskAction(int action) {
        if (selectedTaskId_ == 0) {
            SetTaskStatus(L"请先在任务表中选择一行", false);
            return;
        }
        if (taskSnapshot_) {
            for (const auto& snapshot : *taskSnapshot_) {
                if (snapshot.info.id != selectedTaskId_) continue;
                if (snapshot.completed) {
                    SetTaskStatus(
                        L"任务 #" + std::to_wstring(selectedTaskId_) +
                            L" 已经结束：" + snapshot.code +
                            L"｜" + snapshot.message,
                        snapshot.success);
                    return;
                }
                break;
            }
        }
        const bool tree = taskIncludeTree_;
        std::wstring terminationReason;
        if (action == 0) {
            const std::wstring prompt =
                L"确认终止任务 #" + std::to_wstring(selectedTaskId_) +
                (tree ? L" 及其子进程树吗？" : L" 吗？") +
                L"\n该操作不可恢复。";
            ConfirmationRequest request;
            request.title = L"终止任务确认";
            request.message = prompt;
            request.reasonLabel =
                L"终止原因（可填写，会写入任务结果和审计日志）";
            request.reasonPlaceholder =
                L"例如：用户要求停止、任务无响应、需要重新运行";
            const ConfirmationDecision decision =
                ShowZufyConfirmation(request);
            if (!decision.confirmed) {
                const std::wstring reason =
                    decision.reason.empty() ? L"未填写"
                                            : decision.reason;
                std::wstring target =
                    L"#" + std::to_wstring(selectedTaskId_);
                if (taskSnapshot_) {
                    for (const auto& task : *taskSnapshot_) {
                        if (task.info.id == selectedTaskId_) {
                            target += L" PID " +
                                      std::to_wstring(task.info.pid);
                            break;
                        }
                    }
                }
                const std::wstring detail =
                    L"用户拒绝终止任务｜原因：" + reason;
                service_.Audit().Record(
                    GetCurrentProcessId(), GetModulePath(),
                    L"TaskTerminate", target, AuditOutcome::Denied,
                    detail, L"", L"ZBroker 窗口（本进程）");
                SetTaskStatus(L"用户取消终止任务｜原因：" + reason,
                              false);
                return;
            }
            terminationReason = decision.reason;
        }
        std::wstring error;
        bool ok = false;
        if (action == 0) {
            ok = service_.TerminateTask(selectedTaskId_, tree, &error,
                                        terminationReason);
        } else if (action == 1) {
            ok = service_.SuspendTask(selectedTaskId_, tree, &error);
        } else {
            ok = service_.ResumeTask(selectedTaskId_, tree, &error);
        }
        const wchar_t* verb =
            action == 0 ? L"终止" : action == 1 ? L"挂起" : L"恢复";
        std::wstring resultText =
            ok ? std::wstring(verb) +
                     (tree ? L"任务树成功" : L"任务成功")
               : std::wstring(verb) + L"失败：" + error;
        if (action == 0) {
            resultText += L"｜终止原因：" +
                          (terminationReason.empty()
                               ? std::wstring(L"未填写")
                               : terminationReason);
        }
        SetTaskStatus(
            resultText, ok);
        RefreshTasks();
    }

    void AddPolicyRow(const std::shared_ptr<ColumnBox>& parent,
                      const std::wstring& title,
                      const std::wstring& description,
                      std::shared_ptr<ToggleSwitch>* target) {
        auto row = std::make_shared<RowBox>();
        row->SetSpacing(12.0f);
        row->SetMinHeight(42.0f);
        row->SetToolTip(title + L"\r\n" + description);
        auto text = std::make_shared<ColumnBox>();
        text->SetSpacing(2.0f);
        text->SetFillWidth(true);
        auto titleLabel = std::make_shared<Label>(title);
        titleLabel->SetFontSize(14.0f);
        titleLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        text->AddChild(titleLabel);
        auto descriptionLabel = std::make_shared<Label>(description);
        descriptionLabel->SetFontSize(11.5f);
        descriptionLabel->SetTextOverflow(Label::TextOverflow::Ellipsis);
        text->AddChild(descriptionLabel);
        row->AddChild(text);
        auto toggle = std::make_shared<ToggleSwitch>(false);
        toggle->SetSize(48.0f, 24.0f);
        toggle->SetToolTip(title + L"\r\n" + description);
        toggle->Toggled.connect([this](bool) { OnPolicyEdited(); });
        row->AddChild(toggle);
        parent->AddChild(row);
        *target = toggle;
    }

    std::shared_ptr<UIElement> BuildSettingsPage() {
        auto page = std::make_shared<Page>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetPadding(16.0f);
        auto body = std::make_shared<ColumnBox>();
        body->SetFillWidth(true);
        body->SetFillHeight(true);
        body->SetSpacing(14.0f);
        page->SetLayout(body);

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(22.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"安全策略与调用者名单");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto text = std::make_shared<Label>(
            L"本页保存到当前实例独立的 HKLM 持久策略，提升后的服务每次请求重新读取。"
            L"任一开关、名单模式或名单内容修改后都会实时写回。"
            L"普通调用参数只能缩小本次行为，不能绕过这里的权限、捕获、控制台和确认限制。");
        text->SetFontSize(13.0f);
        text->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(text);
        intro->SetContent(introColumn);
        body->AddChild(intro);

        auto scroll = std::make_shared<ScrollViewer>();
        scroll->SetFillWidth(true);
        scroll->SetFillHeight(true);
        scroll->SetVerticalScrollEnabled(true);
        scroll->SetContentMargin(Thickness(0.0f, 0.0f, 8.0f, 0.0f));
        auto content = std::make_shared<ColumnBox>();
        content->SetFillWidth(true);
        content->SetSpacing(12.0f);

        auto permissions = std::make_shared<Card>();
        permissions->SetFillWidth(true);
        permissions->SetPadding(20.0f);
        auto permissionColumn = std::make_shared<ColumnBox>();
        permissionColumn->SetSpacing(8.0f);
        auto permissionTitle = std::make_shared<Label>(L"允许执行的权限层");
        permissionTitle->SetFontSize(17.0f);
        permissionTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        permissionColumn->AddChild(permissionTitle);
        AddPolicyRow(permissionColumn, L"管理员 admin",
                     L"提升后的管理员令牌", &policyAllowAdmin_);
        AddPolicyRow(permissionColumn, L"TrustedInstaller",
                     L"第二层组件权限；仍只从受校验的服务进程获取",
                     &policyAllowTi_);
        AddPolicyRow(permissionColumn, L"标准用户 standard",
                     L"Explorer 非提升主令牌", &policyAllowStandard_);
        AddPolicyRow(permissionColumn, L"访客 guest",
                     L"受限、Low 完整性主令牌", &policyAllowGuest_);
        permissions->SetContent(permissionColumn);
        content->AddChild(permissions);

        auto behavior = std::make_shared<Card>();
        behavior->SetFillWidth(true);
        behavior->SetPadding(20.0f);
        auto behaviorColumn = std::make_shared<ColumnBox>();
        behaviorColumn->SetSpacing(8.0f);
        auto behaviorTitle = std::make_shared<Label>(L"确认与单次能力策略");
        behaviorTitle->SetFontSize(17.0f);
        behaviorTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        behaviorColumn->AddChild(behaviorTitle);
        AddPolicyRow(behaviorColumn, L"外部 run 始终确认",
                     L"CLI 发起的每次运行显示命令确认框；窗口点击属于人工确认",
                     &policyConfirmRun_);
        AddPolicyRow(behaviorColumn, L"外部 TI 始终确认",
                     L"只约束外部 CLI 的 TrustedInstaller 请求",
                     &policyConfirmTi_);
        AddPolicyRow(behaviorColumn, L"外部 kill 始终确认",
                     L"显示目标 PID 与镜像后由用户选择", &policyConfirmKill_);
        AddPolicyRow(behaviorColumn, L"允许捕获与交互 STDIO",
                     L"允许 --capture 批处理捕获及 --interactive / UI 长连接输出中转",
                     &policyAllowCapture_);
        AddPolicyRow(behaviorColumn, L"允许自然窗口模式",
                     L"允许 --window=auto 按自然启动类运行；不承诺真实控制台或 STDIO 绑定",
                     &policyAllowWindow_);
        AddPolicyRow(behaviorColumn, L"允许真实控制台分配与重定向",
                     L"允许 --console=create / attach:<PID> / create-attach "
                     L"及窗口运行页的真实控制台操作",
                     &policyAllowConsole_);
        AddPolicyRow(behaviorColumn, L"允许任务挂起/恢复",
                     L"允许通过 ntdll 的 NtSuspendProcess / NtResumeProcess "
                     L"操作任务及进程树",
                     &policyAllowSuspend_);
        behavior->SetContent(behaviorColumn);
        content->AddChild(behavior);

        auto callerCard = std::make_shared<Card>();
        callerCard->SetFillWidth(true);
        callerCard->SetPadding(20.0f);
        auto callerColumn = std::make_shared<ColumnBox>();
        callerColumn->SetSpacing(8.0f);
        auto callerTitle =
            std::make_shared<Label>(L"调用者来源参考名单（非安全边界）");
        callerTitle->SetFontSize(17.0f);
        callerTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        callerColumn->AddChild(callerTitle);
        auto callerNote = std::make_shared<Label>(
            L"每行一个条目。只写文件名（如 powershell.exe）按镜像名匹配；"
            L"含目录分隔符则按完整规范化路径匹配。父进程 ID/镜像可被 "
            L"PROC_THREAD_ATTRIBUTE_PARENT_PROCESS 等伪造，因此本名单只作来源提示，"
            L"不能替代认证；窗口自身豁免。");
        callerNote->SetFontSize(12.0f);
        callerNote->SetTextOverflow(Label::TextOverflow::Wrap);
        callerColumn->AddChild(callerNote);
        auto callerModeRow = std::make_shared<RowBox>();
        callerModeRow->SetSpacing(10.0f);
        callerModeRow->SetHeight(36.0f);
        auto callerModeLabel = std::make_shared<Label>(L"名单模式");
        callerModeLabel->SetWidth(92.0f);
        callerModeLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        callerModeRow->AddChild(callerModeLabel);
        policyCallerMode_ = std::make_shared<ComboBox>();
        policyCallerMode_->SetWidth(240.0f);
        policyCallerMode_->SetHeight(36.0f);
        policyCallerMode_->SetHorizontalStretchWeight(0.0f);
        policyCallerMode_->AddItem(L"关闭（仅认证）");
        policyCallerMode_->AddItem(L"白名单（只允许列表）");
        policyCallerMode_->AddItem(L"黑名单（拒绝列表）");
        policyCallerMode_->SelectionChanged.connect(
            [this](int) { OnPolicyEdited(); });
        callerModeRow->AddChild(policyCallerMode_);
        callerColumn->AddChild(callerModeRow);
        policyCallerList_ = std::make_shared<SteadyCaretTextEdit>();
        policyCallerList_->SetFillWidth(true);
        policyCallerList_->SetHeight(130.0f);
        policyCallerList_->SetPlaceholder(
            L"powershell.exe\npwsh.exe\nC:\\Windows\\explorer.exe");
        policyCallerList_->SetShowLineNumbers(false);
        policyCallerList_->TextChanged.connect(
            [this](const std::wstring&) { OnPolicyEdited(); });
        callerColumn->AddChild(policyCallerList_);
        callerCard->SetContent(callerColumn);
        content->AddChild(callerCard);

        policyStatusLabel_ = std::make_shared<Label>(L"");
        policyStatusLabel_->SetFillWidth(true);
        policyStatusLabel_->SetFontSize(12.0f);
        policyStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        policyStatusLabel_->SetMargin(Thickness(4.0f, 0.0f, 4.0f, 0.0f));
        content->AddChild(policyStatusLabel_);

        scroll->SetContent(content);
        body->AddChild(scroll);
        LoadPolicyIntoUi();
        return page;
    }

    void LoadPolicyIntoUi() {
        SecurityPolicy policy;
        std::wstring error;
        if (!LoadPolicy(&policy, &error)) {
            if (policyStatusLabel_) {
                policyStatusLabel_->SetText(error);
                policyStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
                policyStatusLabel_->SetToolTip(error);
            }
            return;
        }
        policyLoading_ = true;
        policyAllowAdmin_->SetOn(policy.allowAdmin);
        policyAllowTi_->SetOn(policy.allowTrustedInstaller);
        policyAllowStandard_->SetOn(policy.allowStandard);
        policyAllowGuest_->SetOn(policy.allowGuest);
        policyConfirmRun_->SetOn(policy.confirmRun);
        policyConfirmTi_->SetOn(policy.confirmTrustedInstaller);
        policyConfirmKill_->SetOn(policy.confirmKill);
        policyAllowCapture_->SetOn(policy.allowCapture);
        policyAllowWindow_->SetOn(policy.allowWindow);
        policyAllowConsole_->SetOn(policy.allowConsole);
        policyAllowSuspend_->SetOn(policy.allowSuspend);
        policyCallerMode_->SetSelectedIndex(
            static_cast<int>(policy.callerMode));
        std::wstring list;
        for (const auto& entry : policy.callerList) {
            if (!list.empty()) list += L"\n";
            list += entry;
        }
        policyCallerList_->SetText(list);
        policyLoading_ = false;
        if (policyStatusLabel_) {
            policyStatusLabel_->SetText(
                L"已加载当前实例的 HKLM 持久策略");
            policyStatusLabel_->SetTextColor(Argb(255, 24, 125, 75));
            policyStatusLabel_->SetToolTip(L"");
        }
    }

    void OnPolicyEdited() {
        if (policyLoading_) return;
        SavePolicyFromUi();
    }

    void SavePolicyFromUi() {
        SecurityPolicy policy;
        policy.allowAdmin = policyAllowAdmin_->IsOn();
        policy.allowTrustedInstaller = policyAllowTi_->IsOn();
        policy.allowStandard = policyAllowStandard_->IsOn();
        policy.allowGuest = policyAllowGuest_->IsOn();
        policy.confirmRun = policyConfirmRun_->IsOn();
        policy.confirmTrustedInstaller = policyConfirmTi_->IsOn();
        policy.confirmKill = policyConfirmKill_->IsOn();
        policy.allowCapture = policyAllowCapture_->IsOn();
        policy.allowWindow = policyAllowWindow_->IsOn();
        policy.allowConsole = policyAllowConsole_->IsOn();
        policy.allowSuspend = policyAllowSuspend_->IsOn();
        policy.callerMode = static_cast<CallerListMode>(
            std::clamp(policyCallerMode_->GetSelectedIndex(), 0, 2));
        std::wstringstream lines(policyCallerList_->GetText());
        std::wstring line;
        while (std::getline(lines, line)) {
            line = Trim(line);
            if (!line.empty()) policy.callerList.push_back(std::move(line));
        }
        std::wstring error;
        if (!SavePolicy(policy, &error)) {
            policyStatusLabel_->SetText(error);
            policyStatusLabel_->SetTextColor(Argb(255, 170, 35, 24));
            policyStatusLabel_->SetToolTip(error);
            return;
        }
        policyStatusLabel_->SetText(
            L"策略已实时写入并立即生效（每个请求重新读取）");
        policyStatusLabel_->SetTextColor(Argb(255, 24, 125, 75));
        policyStatusLabel_->SetToolTip(L"");
    }

    void BuildTray() {
        trayMenu_ = std::make_shared<Menu>();
        trayMenu_->AddItem(L"显示 ZBroker", [this] { ShowFromTray(); });
        trayMenu_->AddItem(L"打开审计日志", [this] { OpenAuditLog(); });
        trayMenu_->AddSeparator();
        auto exitItem = Menu::MakeItem(L"退出管理员服务",
                                       [this] { RequestStop(); });
        exitItem->danger = true;
        trayMenu_->items.push_back(exitItem);

        std::wstring trayText = L"ZBroker 管理员服务";
        if (!ActiveInstance().IsDefault()) {
            trayText += L" [" + ActiveInstance().id + L"]";
        }
        trayAdded_ = tray_.Add(LoadAppIcon(16, 16), trayText);
        tray_.SetMenu(trayMenu_);
        tray_.DoubleClicked.connect([this] { ShowFromTray(); });
        tray_.Clicked.connect([this] { ShowFromTray(); });
    }

    void ShowFromTray() {
        window_.Show();
        window_.ShowActivate(Window::ActivateMode::All);
    }

    void OpenAuditLog() {
        ShellExecuteW(window_.GetHwnd(), L"open",
                      service_.Audit().Path().c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
    }

    void RequestStop() {
        if (exiting_) return;
        exiting_ = true;
        service_.RequestStop();
        if (statusBadge_) {
            statusBadge_->SetText(L"● 正在停止服务");
            statusBadge_->SetBackgroundColor(Argb(38, 202, 138, 4));
            statusBadge_->SetTextColor(Argb(255, 154, 103, 0));
        }
        if (refreshTimer_) refreshTimer_->SetInterval(50);
    }

    void PollDetachedWindowTasks(
        const std::vector<AuditEvent>& events) {
        if (detachedWindowTaskIds_.empty() || !runOutput_) return;
        for (auto iterator = detachedWindowTaskIds_.begin();
             iterator != detachedWindowTaskIds_.end();) {
            const std::uint64_t taskId = *iterator;
            const std::wstring prefix =
                L"任务 #" + std::to_wstring(taskId) + L" 退出码 ";
            bool found = false;
            for (const auto& event : events) {
                if (event.command != L"RunInteractive" ||
                    event.result.rfind(prefix, 0) != 0) {
                    continue;
                }
                std::wstring exitText = event.result.substr(prefix.size());
                runOutput_->AppendPlainText(
                    L"\n[" + event.time +
                    L"] WINDOW_CONSOLE_DONE · task=#" +
                    std::to_wstring(taskId) + L" · exit=" +
                    exitText);
                runOutput_->SetCursorPosition(
                    static_cast<int>(runOutput_->GetText().size()));
                found = true;
                break;
            }
            if (found) {
                iterator = detachedWindowTaskIds_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    void UpdateAuditTableLastColumnWidth(std::size_t rowCount) {
        if (!table_) return;
        const Rect arranged = table_->GetArrangedRect();
        if (arranged.width <= 1.0f) return;
        float fixedWidth = 0.0f;
        for (int column = 0; column < 4; ++column) {
            fixedWidth += table_->GetColumnWidth(column);
        }
        const bool verticalBar =
            arranged.height > 1.0f &&
            static_cast<float>(rowCount) * 36.0f + 26.0f >
                arranged.height + 0.5f;
        if (auditTableWidth_ > 0.0f &&
            arranged.width > auditTableWidth_ - 0.5f &&
            arranged.width < auditTableWidth_ + 0.5f &&
            fixedWidth > auditTableFixedWidth_ - 0.5f &&
            fixedWidth < auditTableFixedWidth_ + 0.5f &&
            verticalBar == auditTableVerticalBar_) {
            return;
        }
        const float reserved =
            3.0f + (verticalBar ? 8.0f : 0.0f);
        const float lastWidth =
            (std::max)(40.0f, arranged.width - reserved - fixedWidth);
        table_->SetColumnWidth(4, lastWidth);
        auditTableWidth_ = arranged.width;
        auditTableFixedWidth_ = fixedWidth;
        auditTableVerticalBar_ = verticalBar;
    }

    void ApplyAuditView() {
        if (!table_ || !auditBaseSnapshot_) return;
        const std::wstring query =
            auditQuery_ ? auditQuery_->GetText() : std::wstring();
        const int outcomeFilter =
            auditOutcomeFilter_
                ? auditOutcomeFilter_->GetSelectedIndex()
                : 0;
        const std::vector<std::wstring> tokens = SearchTokens(query);
        auto visible =
            std::make_shared<std::vector<AuditEvent>>();
        visible->reserve(auditBaseSnapshot_->size());
        for (const auto& event : *auditBaseSnapshot_) {
            if (AuditMatchesFilter(event, outcomeFilter, tokens)) {
                visible->push_back(event);
            }
        }
        const auto nextSnapshot =
            std::shared_ptr<const std::vector<AuditEvent>>(visible);
        const bool viewChanged =
            !auditSnapshot_ ||
            !SameAuditEvents(*auditSnapshot_, *nextSnapshot);
        if (viewChanged) {
            auditSnapshot_ = nextSnapshot;
            auto snapshot = auditSnapshot_;
            table_->SetCellLabelProvider(
                static_cast<int>(snapshot->size()), 5,
                [this, snapshot](int row, int column, Label& label) {
                    if (row < 0 ||
                        row >= static_cast<int>(snapshot->size())) {
                        return;
                    }
                    const AuditEvent& event =
                        (*snapshot)[static_cast<std::size_t>(row)];
                    label.SetTextOverflow(Label::TextOverflow::Ellipsis);
                    const Color textColor =
                        window_.GetTheme().Get(ThemeRole::Text);
                    if (column == 4) {
                        label.SetTextColor(
                            AuditOutcomeColor(event.outcome));
                    } else {
                        label.SetTextColor(textColor);
                        label.SetThemeManaged(true);
                    }
                    label.SetTextFast(SanitizeOneLine(
                        AuditCellText(event, column)));
                });
            for (int row = 0;
                 row < static_cast<int>(snapshot->size()); ++row) {
                const AuditEvent& event =
                    (*snapshot)[static_cast<std::size_t>(row)];
                for (int column = 0; column < 5; ++column) {
                    table_->SetCellToolTip(
                        row, column,
                        AuditCellTooltipText(event, column));
                }
            }
        }
        UpdateAuditTableLastColumnWidth(auditSnapshot_->size());
    }

    void Refresh() {
        if (exiting_) {
            if (!service_.IsStopped()) {
                SetLabelTextIfChanged(summaryLabel_,
                                      L"正在停止管道工作线程…");
                return;
            }
            if (refreshTimer_) refreshTimer_->Stop();
            if (runTimer_) runTimer_->Stop();
            tray_.Remove();
            trayAdded_ = false;
            window_.Close();
            return;
        }

        PollNaturalConsoleTasks();

        const std::uint64_t total = service_.Audit().TotalCount();
        const std::uint64_t success = service_.Audit().SuccessCount();
        const std::uint64_t denied = service_.Audit().DeniedCount();
        const std::uint64_t failure = service_.Audit().FailureCount();
        const std::wstring fileError = service_.Audit().LastFileError();
        bool auditBaseChanged =
            !auditBaseSnapshot_ || total != auditSnapshotTotal_;
        if (auditBaseChanged) {
            const auto events = service_.Audit().Snapshot();
            auditBaseChanged =
                !auditBaseSnapshot_ ||
                !SameAuditEvents(*auditBaseSnapshot_, events);
            if (auditBaseChanged) {
                auditBaseSnapshot_ = std::make_shared<
                    const std::vector<AuditEvent>>(events);
            }
            auditSnapshotTotal_ = total;
        }
        const std::vector<AuditEvent>& events = *auditBaseSnapshot_;
        PollDetachedWindowTasks(events);
        ApplyAuditView();

        SetLabelTextIfChanged(pidValue_,
                              std::to_wstring(GetCurrentProcessId()));
        SetLabelTextIfChanged(totalValue_, std::to_wstring(total));
        SetLabelTextIfChanged(successValue_, std::to_wstring(success));
        SetLabelTextIfChanged(problemsValue_,
                              std::to_wstring(denied) + L" / " +
                                  std::to_wstring(failure));
        const bool noticeVisible =
            !transientNotice_.empty() &&
            GetTickCount64() < transientNoticeUntil_;
        if (!noticeVisible) transientNotice_.clear();
        if (overviewNoticeLabel_) {
            const std::wstring overviewNotice =
                noticeVisible
                    ? transientNotice_
                    : L"提示：点击“服务进程”卡片可复制 PID；任务与最近审计请求已统一到“任务管理”页。";
            SetLabelTextIfChanged(overviewNoticeLabel_, overviewNotice);
            overviewNoticeLabel_->SetToolTip(overviewNotice);
        }
        if (summaryLabel_) {
            const bool filtered =
                (auditQuery_ && !auditQuery_->GetText().empty()) ||
                (auditOutcomeFilter_ &&
                 auditOutcomeFilter_->GetSelectedIndex() != 0);
            const std::wstring normalSummary =
                L"显示 " + std::to_wstring(auditSnapshot_->size()) +
                L" / " + std::to_wstring(auditBaseSnapshot_->size()) +
                L" 条" +
                (filtered ? L" · 已筛选"
                          : L" · 新请求自动置顶 · 右键可复制");
            const std::wstring summary =
                !fileError.empty()
                    ? L"警告：" + fileError
                    : (noticeVisible
                           ? transientNotice_
                           : normalSummary);
            SetLabelTextIfChanged(summaryLabel_, summary);
            summaryLabel_->SetToolTip(
                !fileError.empty()
                    ? fileError
                    : (noticeVisible ? transientNotice_ : summary));
        }

        RefreshTasks();
    }

    BrokerService& service_;
    Window window_;
    std::shared_ptr<TabView> tabs_;
    std::shared_ptr<Label> statusBadge_;
    std::shared_ptr<Label> auditPathLabel_;
    std::shared_ptr<Label> summaryLabel_;
    std::shared_ptr<Label> overviewNoticeLabel_;
    std::wstring transientNotice_;
    ULONGLONG transientNoticeUntil_ = 0;
    std::shared_ptr<Label> pidValue_;
    std::shared_ptr<Label> totalValue_;
    std::shared_ptr<Label> successValue_;
    std::shared_ptr<Label> problemsValue_;
    std::shared_ptr<TableView> table_;
    std::shared_ptr<TextBox> auditQuery_;
    std::shared_ptr<ComboBox> auditOutcomeFilter_;
    std::shared_ptr<const std::vector<AuditEvent>> auditBaseSnapshot_;
    std::shared_ptr<const std::vector<AuditEvent>> auditSnapshot_;
    std::uint64_t auditSnapshotTotal_ = 0;
    float auditTableWidth_ = -1.0f;
    float auditTableFixedWidth_ = -1.0f;
    bool auditTableVerticalBar_ = false;
    std::shared_ptr<ComboBox> runPrivilege_;
    std::shared_ptr<Label> privilegeDetailLabel_;
    std::shared_ptr<TextBox> runCommand_;
    std::shared_ptr<TextBox> runDirectory_;
    std::shared_ptr<SplitButton> runButton_;
    std::shared_ptr<Menu> runTaskMenu_;
    std::shared_ptr<Button> runConsoleButton_;
    std::shared_ptr<Label> runStatusLabel_;
    std::shared_ptr<SteadyCaretTextEdit> runOutput_;
    std::shared_ptr<ComboBox> runEncoding_;
    std::shared_ptr<TerminalEdit> runIoOutput_;
    std::shared_ptr<Label> runIoStatusLabel_;
    TerminalBuffer terminalBuffer_;
    StreamingTextDecoder stdoutDecoder_;
    StreamingTextDecoder stderrDecoder_;
    bool terminalRenderDirty_ = false;
    ULONGLONG lastTranscriptRefreshTick_ = 0;
    std::shared_ptr<RunUiState> runState_;
    std::vector<std::shared_ptr<NaturalConsoleUiState>>
        naturalConsoleTasks_;
    std::vector<std::uint64_t> detachedWindowTaskIds_;
    bool runBusy_ = false;
    bool inWindowTaskSuspended_ = false;
    std::shared_ptr<TableView> taskTable_;
    std::shared_ptr<Label> taskSummaryLabel_;
    std::shared_ptr<Label> taskStatusLabel_;
    bool taskIncludeTree_ = false;
    bool taskShowCompleted_ = true;
    std::shared_ptr<TextBox> taskQuery_;
    std::shared_ptr<ComboBox> taskStatusFilter_;
    std::shared_ptr<const std::vector<TaskSnapshot>> taskBaseSnapshot_;
    std::shared_ptr<const std::vector<TaskSnapshot>> taskSnapshot_;
    std::uint64_t selectedTaskId_ = 0;
    int taskContextRow_ = -1;
    int taskContextCol_ = -1;
    std::shared_ptr<ToggleSwitch> policyAllowAdmin_;
    std::shared_ptr<ToggleSwitch> policyAllowTi_;
    std::shared_ptr<ToggleSwitch> policyAllowStandard_;
    std::shared_ptr<ToggleSwitch> policyAllowGuest_;
    std::shared_ptr<ToggleSwitch> policyConfirmRun_;
    std::shared_ptr<ToggleSwitch> policyConfirmTi_;
    std::shared_ptr<ToggleSwitch> policyConfirmKill_;
    std::shared_ptr<ToggleSwitch> policyAllowCapture_;
    std::shared_ptr<ToggleSwitch> policyAllowWindow_;
    std::shared_ptr<ToggleSwitch> policyAllowConsole_;
    std::shared_ptr<ToggleSwitch> policyAllowSuspend_;
    std::shared_ptr<ComboBox> policyCallerMode_;
    std::shared_ptr<SteadyCaretTextEdit> policyCallerList_;
    std::shared_ptr<Label> policyStatusLabel_;
    bool policyLoading_ = false;
    DWORD uiThreadId_ = 0;
    std::shared_ptr<Menu> trayMenu_;
    TrayIcon tray_;
    std::shared_ptr<Timer> refreshTimer_;
    std::shared_ptr<Timer> runTimer_;
    bool trayAdded_ = false;
    bool exiting_ = false;
};

BrokerWindow::BrokerWindow(BrokerService& service)
    : impl_(std::make_unique<Impl>(service)) {}

BrokerWindow::~BrokerWindow() = default;

bool BrokerWindow::Start() {
    return impl_->Start();
}

void BrokerWindow::Run() {
    impl_->Run();
}

void BrokerWindow::RequestStop() {
    impl_->StopFromOwner();
}

}  // namespace zb
