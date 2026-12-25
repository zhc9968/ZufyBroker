#include "BrokerWindow.h"

#include "BrokerClient.h"
#include "BrokerService.h"
#include "Common.h"
#include "Privilege.h"

#include "ZDataViewer.h"
#include "ZufyUI.h"
#include "ZufyUIWidgets.h"
#include "ZufyUIWindowTool.h"

#include <shellapi.h>

#include <algorithm>
#include <memory>
#include <mutex>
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
};

}  // namespace

class BrokerWindow::Impl {
public:
    explicit Impl(BrokerService& service) : service_(service) {}

    bool Start() {
        ThemeManager::SetFollowSystem(true);
        std::wstring title = L"ZBroker 管理员服务";
        if (!ActiveInstance().IsDefault()) {
            title += L" · 实例 " + ActiveInstance().id;
        }
        if (!window_.Create(1120, 700, title)) return false;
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
            const bool invoked = RunProcessViaBroker(
                state->command, level, &reply, &error, state->directory);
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
    std::shared_ptr<TextEdit> runOutput_;
    std::shared_ptr<RunUiState> runState_;
    bool runBusy_ = false;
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
