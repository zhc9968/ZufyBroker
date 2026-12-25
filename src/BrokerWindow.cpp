#include "BrokerWindow.h"

#include "BrokerClient.h"
#include "BrokerService.h"
#include "Common.h"
#include "Policy.h"
#include "Privilege.h"

#include "ZDataViewer.h"
#include "ZufyUI.h"
#include "ZufyUIWidgets.h"
#include "ZufyUIWindowTool.h"

#include <shellapi.h>

#include <algorithm>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace ZufyUI;

namespace zb {
namespace {

constexpr int kAppIconResource = 101;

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

struct RunUiState {
    std::mutex mutex;
    bool done = false;
    bool invoked = false;
    Reply reply;
    std::wstring error;
    std::wstring command;
    std::wstring directory;
    std::wstring privilege;
    std::wstring displayName;
    std::wstring startedAt;
    bool capture = false;
    bool console = false;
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
        Refresh();
        window_.Show();
        return true;
    }

    void Run() { window_.Run(); }
    void StopFromOwner() { RequestStop(); }

private:
    bool ShowZufyConfirmation(const ConfirmationRequest& request) {
        MessageBox::SetLanguage(MessageBox::Lang::Chinese);
        MessageBox box(&window_, request.title, request.message,
                       MessageBox::Icon::Warning,
                       FastButton::Yes | FastButton::No, false);
        box.SetAccessibilityEnabled(false);
        box.RunModal(&window_);
        return box.GetResult() == FastButton::Yes;
    }

    bool ConfirmOnUi(const ConfirmationRequest& request) {
        if (GetCurrentThreadId() == uiThreadId_) {
            return ShowZufyConfirmation(request);
        }
        auto promise = std::make_shared<std::promise<bool>>();
        auto future = promise->get_future();
        const bool queued = detail::QueueToUIThread(
            [this, request, promise] {
                promise->set_value(ShowZufyConfirmation(request));
            });
        if (!queued) return false;
        return future.get();
    }

    std::shared_ptr<Card> MakeMetricCard(const std::wstring& title,
                                         std::shared_ptr<Label>* value,
                                         const std::wstring& hint) {
        auto card = std::make_shared<Card>();
        card->SetFillWidth(true);
        card->SetPadding(16.0f);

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
        return card;
    }

    void BuildLayout() {
        auto root = window_.GetRootColumnBox();
        root->SetMargin(Thickness(16.0f, 12.0f, 16.0f, 14.0f));
        root->SetSpacing(0.0f);

        tabs_ = std::make_shared<TabView>();
        tabs_->SetFillWidth(true);
        tabs_->SetFillHeight(true);
        tabs_->SetAnimationDuration(0.12f);

        auto page = std::make_shared<ColumnBox>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetSpacing(12.0f);
        page->SetMargin(Thickness(4.0f, 8.0f, 4.0f, 0.0f));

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
        page->AddChild(heroCard);

        auto metrics = std::make_shared<RowBox>();
        metrics->SetSpacing(12.0f);
        metrics->AddChild(MakeMetricCard(L"服务进程", &pidValue_,
                                         L"本机命名管道服务端"));
        metrics->AddChild(MakeMetricCard(L"本次审计事件", &totalValue_,
                                         L"界面保留最近 250 条"));
        metrics->AddChild(MakeMetricCard(L"已放行 / 成功", &successValue_,
                                         L"通过认证并完成处理"));
        metrics->AddChild(MakeMetricCard(L"拒绝 / 失败", &problemsValue_,
                                         L"认证拒绝、策略拒绝或执行失败"));
        page->AddChild(metrics);

        auto section = std::make_shared<RowBox>();
        section->SetSpacing(8.0f);
        auto sectionTitle = std::make_shared<Label>(L"最近请求");
        sectionTitle->SetFontSize(18.0f);
        sectionTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        section->AddChild(sectionTitle);
        auto spacer = std::make_shared<Label>(L"");
        spacer->SetFillWidth(true);
        section->AddChild(spacer);
        summaryLabel_ = std::make_shared<Label>(L"");
        summaryLabel_->SetFontSize(12.0f);
        summaryLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        section->AddChild(summaryLabel_);
        page->AddChild(section);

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
        page->AddChild(table_);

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
        page->AddChild(actions);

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
        page->SetSpacing(12.0f);
        page->SetMargin(Thickness(4.0f, 8.0f, 4.0f, 0.0f));

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(18.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"在 ZBroker 内运行命令");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto description = std::make_shared<Label>(
            L"每次执行都必须选择权限层。窗口只提交原始命令行，不隐式套 shell，"
            L"也不捕获 stdout/stderr；需要正文输出时请自行重定向到文件。");
        description->SetFontSize(13.0f);
        description->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(description);
        intro->SetContent(introColumn);
        page->AddChild(intro);

        auto editorCard = std::make_shared<Card>();
        editorCard->SetFillWidth(true);
        editorCard->SetPadding(18.0f);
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
        runDirectory_->SetPlaceholder(L"C:\\Windows\\System32");
        runDirectory_->SetText(CurrentDirectory());
        directoryRow->AddChild(runDirectory_);
        editorColumn->AddChild(directoryRow);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(36.0f);
        runButton_ = std::make_shared<Button>(L"以所选权限运行");
        runButton_->SetWidth(152.0f);
        runButton_->SetHeight(36.0f);
        runButton_->SetHorizontalStretchWeight(0.0f);
        runButton_->Clicked.connect([this] { StartRunFromWindow(); });
        actions->AddChild(runButton_);
        auto clear = std::make_shared<Button>(L"清空结果");
        clear->SetWidth(104.0f);
        clear->SetHeight(36.0f);
        clear->SetHorizontalStretchWeight(0.0f);
        clear->Clicked.connect([this] {
            if (runOutput_) runOutput_->Clear();
        });
        actions->AddChild(clear);
        runCapture_ = std::make_shared<ToggleSwitch>(false);
        runCapture_->SetSize(50.0f, 24.0f);
        runCapture_->SetToolTip(
            L"显式经 cmd.exe 执行并返回有界 stdout/stderr；受 AllowCapture 策略约束");
        auto captureOption = std::make_shared<RowBox>();
        captureOption->SetSpacing(6.0f);
        captureOption->SetCrossAlign(LayoutAlignment::Center);
        captureOption->AddChild(runCapture_);
        auto captureLabel = std::make_shared<Label>(L"捕获 stdout/stderr");
        captureLabel->SetToolTip(
            L"显式经 cmd.exe 执行并返回有界 stdout/stderr；受 AllowCapture 策略约束");
        captureOption->AddChild(captureLabel);
        actions->AddChild(captureOption);
        runConsole_ = std::make_shared<ToggleSwitch>(false);
        runConsole_->SetSize(50.0f, 24.0f);
        runConsole_->SetToolTip(
            L"请求 CREATE_NEW_CONSOLE；仅 AllowConsole 策略启用时生效");
        auto consoleOption = std::make_shared<RowBox>();
        consoleOption->SetSpacing(6.0f);
        consoleOption->SetCrossAlign(LayoutAlignment::Center);
        consoleOption->AddChild(runConsole_);
        auto consoleLabel = std::make_shared<Label>(L"弹出控制台");
        consoleLabel->SetToolTip(
            L"请求 CREATE_NEW_CONSOLE；仅 AllowConsole 策略启用时生效");
        consoleOption->AddChild(consoleLabel);
        actions->AddChild(consoleOption);
        runStatusLabel_ = std::make_shared<Label>(
            L"选择权限并输入命令。默认选中标准用户。");
        runStatusLabel_->SetFillWidth(true);
        runStatusLabel_->SetFontSize(12.0f);
        runStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        actions->AddChild(runStatusLabel_);
        editorColumn->AddChild(actions);
        editorCard->SetContent(editorColumn);
        page->AddChild(editorCard);

        auto outputTitle = std::make_shared<RowBox>();
        outputTitle->SetSpacing(8.0f);
        auto outputLabel = std::make_shared<Label>(L"执行记录");
        outputLabel->SetFontSize(17.0f);
        outputLabel->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        outputTitle->AddChild(outputLabel);
        auto outputSpacer = std::make_shared<Label>(L"");
        outputSpacer->SetFillWidth(true);
        outputTitle->AddChild(outputSpacer);
        auto outputHint = std::make_shared<Label>(
            L"显示权限、PID、退出码、结果与审计摘要");
        outputHint->SetFontSize(12.0f);
        outputTitle->AddChild(outputHint);
        page->AddChild(outputTitle);

        runOutput_ = std::make_shared<TextEdit>();
        runOutput_->SetFillWidth(true);
        runOutput_->SetFillHeight(true);
        runOutput_->SetReadOnly(true);
        runOutput_->SetShowLineNumbers(false);
        runOutput_->SetWrapMode(TextEdit::WrapMode::WidgetWidth);
        runOutput_->SetPlaceholder(L"命令执行结果将显示在这里");
        page->AddChild(runOutput_);
        UpdatePrivilegeDescription();
        return page;
    }

    void UpdatePrivilegeDescription() {
        if (!runPrivilege_ || !privilegeDetailLabel_) return;
        const int index = std::clamp(runPrivilege_->GetSelectedIndex(), 0, 3);
        const auto level = static_cast<PrivilegeLevel>(index);
        privilegeDetailLabel_->SetText(PrivilegeDescription(level));
        privilegeDetailLabel_->SetToolTip(PrivilegeDescription(level));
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
        state->capture = runCapture_ && runCapture_->IsOn();
        state->console = runConsole_ && runConsole_->IsOn();
        runState_ = state;
        runBusy_ = true;
        runButton_->SetEnabled(false);
        runStatusLabel_->SetText(L"正在以 " + state->displayName +
                                 L" 权限执行，等待子进程退出…");
        runStatusLabel_->SetTextColor(Argb(255, 26, 111, 173));
        runOutput_->AppendPlainText(
            L"[" + state->startedAt + L"] [" + state->displayName + L"] " +
            command + L"\n    工作目录：" + directory);
        runOutput_->SetCursorPosition(
            static_cast<int>(runOutput_->GetText().size()));

        std::thread([state, level] {
            Reply reply;
            std::wstring error;
            RunOptions options;
            options.capture = state->capture;
            options.console = state->console;
            const bool invoked = RunProcessViaBroker(
                state->command, level, options, &reply, &error,
                state->directory);
            std::lock_guard<std::mutex> lock(state->mutex);
            state->invoked = invoked;
            state->reply = std::move(reply);
            state->error = std::move(error);
            state->done = true;
        }).detach();
    }

    void PollRunFromWindow() {
        if (!runBusy_ || !runState_) return;
        RunUiState snapshot;
        {
            std::lock_guard<std::mutex> lock(runState_->mutex);
            if (!runState_->done) return;
            snapshot.invoked = runState_->invoked;
            snapshot.reply = runState_->reply;
            snapshot.error = runState_->error;
            snapshot.command = runState_->command;
            snapshot.directory = runState_->directory;
            snapshot.privilege = runState_->privilege;
            snapshot.displayName = runState_->displayName;
            snapshot.startedAt = runState_->startedAt;
            snapshot.capture = runState_->capture;
            snapshot.console = runState_->console;
        }
        runState_.reset();
        runBusy_ = false;
        if (runButton_) runButton_->SetEnabled(true);

        std::wstring report;
        bool ok = snapshot.invoked && snapshot.reply.ok;
        if (!snapshot.invoked) {
            report = L"    客户端错误：" + snapshot.error;
        } else {
            const Reply& reply = snapshot.reply;
            report = L"    " + std::wstring(reply.ok ? L"成功" : L"失败") +
                     L" · code=" + reply.code;
            if (reply.pid) report += L" · PID=" + std::to_wstring(*reply.pid);
            if (reply.exitCode) {
                report += L" · 退出码=" +
                          std::to_wstring(*reply.exitCode);
            }
            if (!reply.privilege.empty()) {
                report += L" · 权限=" + reply.privilege;
            }
            report += L"\n    " + reply.message;
            if (reply.captureRequested) {
                report += L"\n    stdout:\n" +
                          (reply.stdoutText.empty() ? L"      <空>"
                                                    : L"      " +
                                                          reply.stdoutText);
                report += L"\n    stderr:\n" +
                          (reply.stderrText.empty() ? L"      <空>"
                                                    : L"      " +
                                                          reply.stderrText);
            }
        }
        if (runOutput_) {
            runOutput_->AppendPlainText(report);
            runOutput_->SetCursorPosition(
                static_cast<int>(runOutput_->GetText().size()));
        }
        if (runStatusLabel_) {
            runStatusLabel_->SetText(
                snapshot.displayName +
                (ok ? L" 执行成功" : L" 执行未成功，详见下方记录"));
            runStatusLabel_->SetTextColor(
                ok ? Argb(255, 24, 125, 75) : Argb(255, 170, 35, 24));
            runStatusLabel_->SetToolTip(snapshot.error);
        }
    }

    std::shared_ptr<UIElement> BuildTasksPage() {
        auto page = std::make_shared<ColumnBox>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetSpacing(12.0f);
        page->SetMargin(Thickness(4.0f, 8.0f, 4.0f, 0.0f));

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(18.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"任务管理");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto description = std::make_shared<Label>(
            L"列出 Broker 启动且仍在运行的任务。挂起与恢复使用 ntdll 的 "
            L"NtSuspendProcess / NtResumeProcess；树操作会覆盖当前快照中的全部后代进程。");
        description->SetFontSize(13.0f);
        description->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(description);
        intro->SetContent(introColumn);
        page->AddChild(intro);

        auto heading = std::make_shared<RowBox>();
        heading->SetSpacing(8.0f);
        auto headingTitle = std::make_shared<Label>(L"运行中的任务");
        headingTitle->SetFontSize(17.0f);
        headingTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        heading->AddChild(headingTitle);
        auto headingSpacer = std::make_shared<Label>(L"");
        headingSpacer->SetFillWidth(true);
        heading->AddChild(headingSpacer);
        taskSummaryLabel_ = std::make_shared<Label>(L"");
        taskSummaryLabel_->SetFontSize(12.0f);
        heading->AddChild(taskSummaryLabel_);
        page->AddChild(heading);

        taskTable_ = std::make_shared<TableView>();
        taskTable_->SetFillWidth(true);
        taskTable_->SetFillHeight(true);
        taskTable_->SetSelectionMode(TableView::SelectionMode::Row);
        taskTable_->SetColumnCount(7);
        taskTable_->SetHorizontalHeaderLabels(
            {L"任务", L"PID", L"状态", L"权限", L"命令", L"调用者", L"开始时间"});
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
                selectedTaskId_ = (*taskSnapshot_)[static_cast<std::size_t>(row)].id;
            } else {
                selectedTaskId_ = 0;
            }
        });
        page->AddChild(taskTable_);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(36.0f);
        taskTree_ = std::make_shared<ToggleSwitch>(false);
        taskTree_->SetSize(174.0f, 28.0f);
        taskTree_->SetLabel(L"包含子进程树");
        actions->AddChild(taskTree_);
        auto addAction = [&](const std::wstring& text, float width,
                             std::function<void()> callback,
                             Color normal = Argb(255, 0, 120, 212),
                             Color hover = Argb(255, 0, 103, 192),
                             Color pressed = Argb(255, 0, 88, 168)) {
            auto button = std::make_shared<Button>(text);
            button->SetWidth(width);
            button->SetHeight(34.0f);
            button->SetHorizontalStretchWeight(0.0f);
            button->SetColors(normal, hover, pressed);
            button->Clicked.connect(std::move(callback));
            actions->AddChild(button);
        };
        addAction(L"终止任务", 100.0f, [this] { TaskAction(0); },
                  Argb(255, 196, 43, 28), Argb(255, 173, 35, 22),
                  Argb(255, 143, 28, 18));
        addAction(L"挂起", 82.0f, [this] { TaskAction(1); });
        addAction(L"恢复", 82.0f, [this] { TaskAction(2); });
        auto refresh = std::make_shared<Button>(L"刷新");
        refresh->SetWidth(82.0f);
        refresh->SetHeight(34.0f);
        refresh->SetHorizontalStretchWeight(0.0f);
        refresh->Clicked.connect([this] { RefreshTasks(); });
        actions->AddChild(refresh);
        taskStatusLabel_ = std::make_shared<Label>(
            L"选择任务后执行操作；默认只作用于主进程。");
        taskStatusLabel_->SetFillWidth(true);
        taskStatusLabel_->SetFontSize(12.0f);
        taskStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        actions->AddChild(taskStatusLabel_);
        page->AddChild(actions);
        RefreshTasks();
        return page;
    }

    void RefreshTasks() {
        if (!taskTable_) return;
        const auto tasks = service_.ListTasks();
        taskSnapshot_ =
            std::make_shared<const std::vector<TaskInfo>>(tasks);
        taskTable_->SetCellLabelProvider(
            static_cast<int>(taskSnapshot_->size()), 7,
            [snapshot = taskSnapshot_](int row, int column, Label& label) {
                if (row < 0 ||
                    row >= static_cast<int>(snapshot->size())) {
                    return;
                }
                const TaskInfo& task =
                    (*snapshot)[static_cast<std::size_t>(row)];
                label.SetTextOverflow(Label::TextOverflow::Ellipsis);
                label.SetToolTip(L"");
                switch (column) {
                    case 0: label.SetTextFast(L"#" + std::to_wstring(task.id)); break;
                    case 1: label.SetTextFast(std::to_wstring(task.pid)); break;
                    case 2: label.SetTextFast(task.suspended ? L"已挂起" : L"运行中"); break;
                    case 3: label.SetTextFast(task.privilege); break;
                    case 4:
                        label.SetTextFast(SanitizeOneLine(task.command));
                        label.SetToolTip(task.command);
                        break;
                    case 5:
                        label.SetTextFast(SanitizeOneLine(task.callerImage));
                        label.SetToolTip(task.callerImage);
                        break;
                    case 6:
                        label.SetTextFast(task.startedAt);
                        label.SetToolTip(task.startedAt);
                        break;
                    default: break;
                }
            });
        if (selectedTaskId_ != 0) {
            int row = -1;
            for (int i = 0; i < static_cast<int>(tasks.size()); ++i) {
                if (tasks[static_cast<std::size_t>(i)].id == selectedTaskId_) {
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
        if (taskSummaryLabel_) {
            taskSummaryLabel_->SetText(
                L"运行中 " + std::to_wstring(tasks.size()) +
                L" 个 · 每 400ms 刷新");
        }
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
        const bool tree = taskTree_ && taskTree_->IsOn();
        if (action == 0) {
            const std::wstring prompt =
                L"确认终止任务 #" + std::to_wstring(selectedTaskId_) +
                (tree ? L" 及其子进程树吗？" : L" 吗？") +
                L"\n该操作不可恢复。";
            if (!ShowZufyConfirmation(
                    {L"终止任务确认", prompt})) {
                SetTaskStatus(L"用户取消终止任务", false);
                return;
            }
        }
        std::wstring error;
        bool ok = false;
        if (action == 0) {
            ok = service_.TerminateTask(selectedTaskId_, tree, &error);
        } else if (action == 1) {
            ok = service_.SuspendTask(selectedTaskId_, tree, &error);
        } else {
            ok = service_.ResumeTask(selectedTaskId_, tree, &error);
        }
        const wchar_t* verb =
            action == 0 ? L"终止" : action == 1 ? L"挂起" : L"恢复";
        SetTaskStatus(
            ok ? std::wstring(verb) + (tree ? L"任务树成功" : L"任务成功")
               : std::wstring(verb) + L"失败：" + error,
            ok);
        RefreshTasks();
    }

    void AddPolicyRow(const std::shared_ptr<ColumnBox>& parent,
                      const std::wstring& title,
                      const std::wstring& description,
                      std::shared_ptr<ToggleSwitch>* target) {
        auto row = std::make_shared<RowBox>();
        row->SetSpacing(12.0f);
        row->SetHeight(42.0f);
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
        row->AddChild(toggle);
        parent->AddChild(row);
        *target = toggle;
    }

    std::shared_ptr<UIElement> BuildSettingsPage() {
        auto page = std::make_shared<ColumnBox>();
        page->SetFillWidth(true);
        page->SetFillHeight(true);
        page->SetSpacing(12.0f);
        page->SetMargin(Thickness(4.0f, 8.0f, 4.0f, 0.0f));

        auto intro = std::make_shared<Card>();
        intro->SetFillWidth(true);
        intro->SetPadding(18.0f);
        auto introColumn = std::make_shared<ColumnBox>();
        introColumn->SetSpacing(5.0f);
        auto title = std::make_shared<Label>(L"安全策略与调用者名单");
        title->SetFontSize(22.0f);
        title->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        introColumn->AddChild(title);
        auto text = std::make_shared<Label>(
            L"本页保存到当前实例独立的 HKLM 持久策略，提升后的服务每次请求重新读取。"
            L"普通调用参数只能缩小本次行为，不能绕过这里的权限、捕获、控制台和确认限制。");
        text->SetFontSize(13.0f);
        text->SetTextOverflow(Label::TextOverflow::Wrap);
        introColumn->AddChild(text);
        intro->SetContent(introColumn);
        page->AddChild(intro);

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
        permissions->SetPadding(18.0f);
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
        behavior->SetPadding(18.0f);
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
        AddPolicyRow(behaviorColumn, L"允许 --capture",
                     L"允许显式经 cmd.exe 捕获有界 stdout/stderr",
                     &policyAllowCapture_);
        AddPolicyRow(behaviorColumn, L"允许 --console",
                     L"允许调用者申请 CREATE_NEW_CONSOLE", &policyAllowConsole_);
        AddPolicyRow(behaviorColumn, L"允许任务挂起/恢复",
                     L"允许通过 ntdll 的 NtSuspendProcess / NtResumeProcess "
                     L"操作任务及进程树",
                     &policyAllowSuspend_);
        behavior->SetContent(behaviorColumn);
        content->AddChild(behavior);

        auto callerCard = std::make_shared<Card>();
        callerCard->SetFillWidth(true);
        callerCard->SetPadding(18.0f);
        auto callerColumn = std::make_shared<ColumnBox>();
        callerColumn->SetSpacing(8.0f);
        auto callerTitle = std::make_shared<Label>(L"调用者父进程名单");
        callerTitle->SetFontSize(17.0f);
        callerTitle->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD);
        callerColumn->AddChild(callerTitle);
        auto callerNote = std::make_shared<Label>(
            L"每行一个条目。只写文件名（如 powershell.exe）按镜像名匹配；"
            L"含目录分隔符则按完整规范化路径匹配。窗口自身豁免，列表不是替代令牌认证。");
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
        callerModeRow->AddChild(policyCallerMode_);
        callerColumn->AddChild(callerModeRow);
        policyCallerList_ = std::make_shared<TextEdit>();
        policyCallerList_->SetFillWidth(true);
        policyCallerList_->SetHeight(130.0f);
        policyCallerList_->SetPlaceholder(
            L"powershell.exe\npwsh.exe\nC:\\Windows\\explorer.exe");
        policyCallerList_->SetShowLineNumbers(false);
        callerColumn->AddChild(policyCallerList_);
        callerCard->SetContent(callerColumn);
        content->AddChild(callerCard);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(36.0f);
        auto save = std::make_shared<Button>(L"保存策略");
        save->SetWidth(112.0f);
        save->SetHeight(34.0f);
        save->SetHorizontalStretchWeight(0.0f);
        save->Clicked.connect([this] { SavePolicyFromUi(); });
        actions->AddChild(save);
        auto reload = std::make_shared<Button>(L"重新加载");
        reload->SetWidth(112.0f);
        reload->SetHeight(34.0f);
        reload->SetHorizontalStretchWeight(0.0f);
        reload->Clicked.connect([this] { LoadPolicyIntoUi(); });
        actions->AddChild(reload);
        policyStatusLabel_ = std::make_shared<Label>(L"");
        policyStatusLabel_->SetFillWidth(true);
        policyStatusLabel_->SetFontSize(12.0f);
        policyStatusLabel_->SetTextOverflow(Label::TextOverflow::Ellipsis);
        actions->AddChild(policyStatusLabel_);
        content->AddChild(actions);

        scroll->SetContent(content);
        page->AddChild(scroll);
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
        policyAllowAdmin_->SetOn(policy.allowAdmin);
        policyAllowTi_->SetOn(policy.allowTrustedInstaller);
        policyAllowStandard_->SetOn(policy.allowStandard);
        policyAllowGuest_->SetOn(policy.allowGuest);
        policyConfirmRun_->SetOn(policy.confirmRun);
        policyConfirmTi_->SetOn(policy.confirmTrustedInstaller);
        policyConfirmKill_->SetOn(policy.confirmKill);
        policyAllowCapture_->SetOn(policy.allowCapture);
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
        if (policyStatusLabel_) {
            policyStatusLabel_->SetText(
                L"已加载当前实例的 HKLM 持久策略");
            policyStatusLabel_->SetTextColor(Argb(255, 24, 125, 75));
            policyStatusLabel_->SetToolTip(L"");
        }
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
            L"策略已保存并立即生效（每个请求重新读取）");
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

    void Refresh() {
        if (exiting_) {
            if (!service_.IsStopped()) {
                if (summaryLabel_) summaryLabel_->SetText(L"正在停止管道工作线程…");
                return;
            }
            if (refreshTimer_) refreshTimer_->Stop();
            tray_.Remove();
            trayAdded_ = false;
            window_.Close();
            return;
        }

        PollRunFromWindow();

        const auto events = service_.Audit().Snapshot();
        const std::uint64_t total = service_.Audit().TotalCount();
        const std::uint64_t success = service_.Audit().SuccessCount();
        const std::uint64_t denied = service_.Audit().DeniedCount();
        const std::uint64_t failure = service_.Audit().FailureCount();
        const std::wstring fileError = service_.Audit().LastFileError();

        if (pidValue_) pidValue_->SetText(std::to_wstring(GetCurrentProcessId()));
        if (totalValue_) totalValue_->SetText(std::to_wstring(total));
        if (successValue_) successValue_->SetText(std::to_wstring(success));
        if (problemsValue_) {
            problemsValue_->SetText(std::to_wstring(denied) + L" / " +
                                    std::to_wstring(failure));
        }
        if (summaryLabel_) {
            summaryLabel_->SetText(
                fileError.empty()
                    ? L"显示最近 " + std::to_wstring(events.size()) +
                          L" 条 · 新请求自动置顶"
                    : L"警告：" + fileError);
            summaryLabel_->SetToolTip(fileError);
        }

        auto snapshot =
            std::make_shared<const std::vector<AuditEvent>>(events);
        table_->SetCellLabelProvider(
            static_cast<int>(snapshot->size()), 5,
            [snapshot](int row, int column, Label& label) {
                if (row < 0 ||
                    row >= static_cast<int>(snapshot->size())) {
                    return;
                }
                const AuditEvent& event =
                    (*snapshot)[static_cast<std::size_t>(row)];
                label.SetTextOverflow(Label::TextOverflow::Ellipsis);
                label.SetToolTip(L"");
                switch (column) {
                    case 0:
                        label.SetTextFast(event.time);
                        break;
                    case 1: {
                        const std::wstring image =
                            event.clientImage.empty() ? L"未知镜像"
                                                      : FileNameOf(event.clientImage);
                        label.SetTextFast(L"PID " +
                                          std::to_wstring(event.clientPid) +
                                          L" · " + image);
                        label.SetToolTip(event.clientImage);
                        break;
                    }
                    case 2: {
                        const std::wstring command =
                            event.privilege.empty()
                                ? event.command
                                : event.command + L" · " + event.privilege;
                        label.SetTextFast(command);
                        label.SetToolTip(command);
                        break;
                    }
                    case 3: {
                        const std::wstring target =
                            SanitizeOneLine(event.target);
                        label.SetTextFast(target.empty() ? L"—" : target);
                        label.SetToolTip(event.target);
                        break;
                    }
                    case 4: {
                        const std::wstring result =
                            SanitizeOneLine(event.result);
                        label.SetTextFast(result);
                        label.SetToolTip(event.result);
                        break;
                    }
                    default:
                        break;
                }
            });
        RefreshTasks();
    }

    BrokerService& service_;
    Window window_;
    std::shared_ptr<TabView> tabs_;
    std::shared_ptr<Label> statusBadge_;
    std::shared_ptr<Label> auditPathLabel_;
    std::shared_ptr<Label> summaryLabel_;
    std::shared_ptr<Label> pidValue_;
    std::shared_ptr<Label> totalValue_;
    std::shared_ptr<Label> successValue_;
    std::shared_ptr<Label> problemsValue_;
    std::shared_ptr<TableView> table_;
    std::shared_ptr<ComboBox> runPrivilege_;
    std::shared_ptr<Label> privilegeDetailLabel_;
    std::shared_ptr<TextBox> runCommand_;
    std::shared_ptr<TextBox> runDirectory_;
    std::shared_ptr<Button> runButton_;
    std::shared_ptr<Label> runStatusLabel_;
    std::shared_ptr<ToggleSwitch> runCapture_;
    std::shared_ptr<ToggleSwitch> runConsole_;
    std::shared_ptr<TextEdit> runOutput_;
    std::shared_ptr<RunUiState> runState_;
    bool runBusy_ = false;
    std::shared_ptr<TableView> taskTable_;
    std::shared_ptr<Label> taskSummaryLabel_;
    std::shared_ptr<Label> taskStatusLabel_;
    std::shared_ptr<ToggleSwitch> taskTree_;
    std::shared_ptr<const std::vector<TaskInfo>> taskSnapshot_;
    std::uint64_t selectedTaskId_ = 0;
    std::shared_ptr<ToggleSwitch> policyAllowAdmin_;
    std::shared_ptr<ToggleSwitch> policyAllowTi_;
    std::shared_ptr<ToggleSwitch> policyAllowStandard_;
    std::shared_ptr<ToggleSwitch> policyAllowGuest_;
    std::shared_ptr<ToggleSwitch> policyConfirmRun_;
    std::shared_ptr<ToggleSwitch> policyConfirmTi_;
    std::shared_ptr<ToggleSwitch> policyConfirmKill_;
    std::shared_ptr<ToggleSwitch> policyAllowCapture_;
    std::shared_ptr<ToggleSwitch> policyAllowConsole_;
    std::shared_ptr<ToggleSwitch> policyAllowSuspend_;
    std::shared_ptr<ComboBox> policyCallerMode_;
    std::shared_ptr<TextEdit> policyCallerList_;
    std::shared_ptr<Label> policyStatusLabel_;
    DWORD uiThreadId_ = 0;
    std::shared_ptr<Menu> trayMenu_;
    TrayIcon tray_;
    std::shared_ptr<Timer> refreshTimer_;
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
