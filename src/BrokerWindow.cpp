#include "BrokerWindow.h"

#include "BrokerService.h"
#include "Common.h"

#include "ZDataViewer.h"
#include "ZufyUI.h"
#include "ZufyUIWidgets.h"
#include "ZufyUIWindowTool.h"

#include <shellapi.h>

#include <algorithm>
#include <memory>
#include <string>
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

}  // namespace

class BrokerWindow::Impl {
public:
    explicit Impl(BrokerService& service) : service_(service) {}

    bool Start() {
        ThemeManager::SetFollowSystem(true);
        if (!window_.Create(1120, 700, L"ZBroker 管理员服务")) return false;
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
        root->SetMargin(Thickness(22.0f, 18.0f, 22.0f, 18.0f));
        root->SetSpacing(12.0f);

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
        auto subtitle = std::make_shared<Label>(
            L"单文件 Windows 管理员处理服务 · 8 路本机管道 · 请求全程审计");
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
        root->AddChild(heroCard);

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
        root->AddChild(metrics);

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
        root->AddChild(section);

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
        root->AddChild(table_);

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
        root->AddChild(actions);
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

        trayAdded_ = tray_.Add(LoadAppIcon(16, 16), L"ZBroker 管理员服务");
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
                    case 2:
                        label.SetTextFast(event.command);
                        break;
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
    std::shared_ptr<Label> statusBadge_;
    std::shared_ptr<Label> auditPathLabel_;
    std::shared_ptr<Label> summaryLabel_;
    std::shared_ptr<Label> pidValue_;
    std::shared_ptr<Label> totalValue_;
    std::shared_ptr<Label> successValue_;
    std::shared_ptr<Label> problemsValue_;
    std::shared_ptr<TableView> table_;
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
