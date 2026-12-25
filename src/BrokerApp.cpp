#include "pch.h"
#include "BrokerApp.h"

#include "BrokerProtocol.h"
#include "platform/PathUtil.h"
#include "platform/Elevation.h"
#include "platform/ShellActions.h"

#include <bcrypt.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#pragma comment(lib, "bcrypt.lib")

using namespace ZufyUI;

namespace ze::broker {

namespace {

struct AuditEvent {
    std::wstring time;
    std::wstring clientPid;
    std::wstring command;
    std::wstring target;
    std::wstring result;
};

std::wstring SelfPath() {
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return {};
    return path;
}

std::wstring ClientImagePath(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(process, 0, path, &size) != FALSE;
    CloseHandle(process);
    return ok ? std::wstring(path, size) : std::wstring();
}

bool SamePath(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && !b.empty() && _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> buffer(bytes);
    if (!bytes ||
        !GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes)) {
        CloseHandle(token);
        return {};
    }
    auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
    LPWSTR sid = nullptr;
    const bool ok = ConvertSidToStringSidW(user->User.Sid, &sid) != FALSE;
    std::wstring result = ok ? sid : L"";
    if (sid) LocalFree(sid);
    CloseHandle(token);
    return result;
}

std::wstring GenerateTokenHex() {
    unsigned char bytes[kTokenBytes]{};
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }
    static constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring out;
    out.reserve(kTokenBytes * 2);
    for (unsigned char b : bytes) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0F]);
    }
    return out;
}

bool StoreToken(const std::wstring& token) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegistryKey, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((token.size() + 1) * sizeof(wchar_t));
    const LSTATUS status = RegSetValueExW(
        key, kTokenValue, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(token.c_str()), bytes);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

std::string ToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                          static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

std::wstring Timestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buffer[64]{};
    swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
               st.wSecond, st.wMilliseconds);
    return buffer;
}

std::wstring AuditField(std::wstring text) {
    for (wchar_t& c : text) {
        if (c == L'\t' || c == L'\r' || c == L'\n') c = L' ';
    }
    return text;
}

class BrokerService {
public:
    ~BrokerService() { Stop(); }

    bool Start(std::wstring* error) {
        token_ = GenerateTokenHex();
        if (token_.size() != kTokenBytes * 2 || !StoreToken(token_)) {
            if (error) *error = L"无法生成或保存管理员服务令牌";
            return false;
        }

        wchar_t* local = nullptr;
        size_t localLength = 0;
        _wdupenv_s(&local, &localLength, L"LOCALAPPDATA");
        if (local) {
            std::filesystem::path dir(local);
            dir /= L"ZBroker";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            auditPath_ = (dir / L"broker-audit.log").wstring();
            free(local);
        }

        SECURITY_ATTRIBUTES sa{};
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        const std::wstring sid = CurrentUserSid();
        if (sid.empty()) {
            if (error) *error = L"无法读取当前用户 SID";
            return false;
        }
        const std::wstring sddl =
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;WD)"
            L"S:(ML;;NW;;;LW)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
            if (error) *error = L"无法创建管道安全描述符";
            return false;
        }
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = descriptor;

        pipe_ = CreateNamedPipeW(
            kPipeName, PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, static_cast<DWORD>(kMaxPayloadBytes + 8),
            static_cast<DWORD>(kMaxPayloadBytes + 8), 0, &sa);
        LocalFree(descriptor);
        if (pipe_ == INVALID_HANDLE_VALUE) {
            if (error) *error = L"无法创建管理员服务管道";
            return false;
        }

        running_ = true;
        startedAt_ = GetTickCount64();
        thread_ = std::thread([this]() { Loop(); });
        AddAudit(GetCurrentProcessId(), L"Service", L"started",
                 L"管理员服务已启动");
        return true;
    }

    void Stop() {
        if (!running_.exchange(false)) return;
        HANDLE wake = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
        if (thread_.joinable()) thread_.join();
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        AddAudit(GetCurrentProcessId(), L"Service", L"stopped",
                 L"管理员服务已停止");
    }

    std::vector<AuditEvent> Snapshot() const {
        std::lock_guard<std::mutex> lock(auditMutex_);
        return audit_;
    }

    int EventCount() const {
        std::lock_guard<std::mutex> lock(auditMutex_);
        return static_cast<int>(audit_.size());
    }

    const std::wstring& AuditPath() const { return auditPath_; }

private:
    void AddAudit(DWORD pid, const std::wstring& command,
                  const std::wstring& target, const std::wstring& result) {
        AuditEvent event{ Timestamp(), std::to_wstring(pid), command, target, result };
        event.command = AuditField(event.command);
        event.target = AuditField(event.target);
        event.result = AuditField(event.result);
        {
            std::lock_guard<std::mutex> lock(auditMutex_);
            audit_.insert(audit_.begin(), event);
            if (audit_.size() > 250) audit_.resize(250);
        }
        if (!auditPath_.empty()) {
            std::ofstream log(std::filesystem::path(auditPath_),
                              std::ios::binary | std::ios::app);
            if (log) {
                const std::string line =
                    ToUtf8(event.time + L"\t" + event.clientPid + L"\t" +
                           event.command + L"\t" + event.target + L"\t" +
                           event.result + L"\r\n");
                log.write(line.data(), static_cast<std::streamsize>(line.size()));
            }
        }
    }

    void Loop() {
        while (running_) {
            const BOOL connected = ConnectNamedPipe(pipe_, nullptr)
                                       ? TRUE
                                       : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (!connected || !running_) {
                DisconnectNamedPipe(pipe_);
                continue;
            }

            DWORD clientPid = 0;
            GetNamedPipeClientProcessId(pipe_, &clientPid);
            std::vector<char> request(kMaxPayloadBytes + 8);
            DWORD read = 0;
            std::vector<std::wstring> reply{ L"0", L"请求读取失败" };
            if (ReadFile(pipe_, request.data(),
                         static_cast<DWORD>(request.size()), &read, nullptr)) {
                reply = Handle(clientPid, request.data(), read);
            }

            const auto frame = Encode(Command::Ping, reply);
            DWORD written = 0;
            WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()),
                      &written, nullptr);
            FlushFileBuffers(pipe_);
            DisconnectNamedPipe(pipe_);
        }
    }

    std::vector<std::wstring> Handle(DWORD clientPid, const char* data,
                                     std::size_t bytes) {
        Command command{};
        std::vector<std::wstring> args;
        if (!Decode(data, bytes, &command, &args) || args.empty()) {
            AddAudit(clientPid, L"Protocol", L"invalid",
                     L"帧格式错误");
            return { L"0", L"帧格式错误" };
        }

        const std::wstring expectedImage = SelfPath();
        const std::size_t slash = expectedImage.find_last_of(L"\\/");
        const std::wstring clientImageExpected = slash == std::wstring::npos
            ? std::wstring()
            : expectedImage.substr(0, slash + 1) + L"ZBrokerClient.exe";
        const std::wstring clientImage = ClientImagePath(clientPid);
        if (!SamePath(expectedImage, clientImage) &&
            !SamePath(clientImageExpected, clientImage)) {
            AddAudit(clientPid, CommandName(command), clientImage,
                     L"拒绝：客户端路径不匹配");
            return { L"0", L"客户端进程未获授权" };
        }
        if (!ConstantTimeEquals(args[0], token_)) {
            AddAudit(clientPid, CommandName(command), L"",
                     L"拒绝：令牌不匹配");
            return { L"0", L"认证失败" };
        }

        if (command == Command::Ping) {
            const ULONGLONG seconds = (GetTickCount64() - startedAt_) / 1000;
            AddAudit(clientPid, L"Ping", L"", L"成功");
            wchar_t detail[160]{};
            swprintf_s(detail, L"管理员服务运行中 · PID %lu · 已运行 %llu 秒",
                       GetCurrentProcessId(), seconds);
            return { L"1", L"ok", detail };
        }

        if (command == Command::KillProcess) {
            if (args.size() < 2) return { L"0", L"缺少 PID" };
            const DWORD pid = static_cast<DWORD>(_wtoi(args[1].c_str()));
            const std::wstring targetPath = ClientImagePath(pid);
            const std::wstring target = targetPath.empty()
                ? L"PID " + std::to_wstring(pid)
                : targetPath;
            if (pid == 0 || pid == 4 || pid == GetCurrentProcessId()) {
                AddAudit(clientPid, L"KillProcess", target, L"拒绝：受保护 PID");
                return { L"0", L"拒绝结束受保护进程" };
            }

            HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (!process) {
                const DWORD code = GetLastError();
                AddAudit(clientPid, L"KillProcess", target,
                         L"失败：" + platform::FormatWin32Error(code));
                return { L"0", L"无法打开进程：" + platform::FormatWin32Error(code) };
            }
            const BOOL killed = TerminateProcess(process, 0);
            const DWORD code = killed ? ERROR_SUCCESS : GetLastError();
            CloseHandle(process);
            if (!killed) {
                AddAudit(clientPid, L"KillProcess", target,
                         L"失败：" + platform::FormatWin32Error(code));
                return { L"0", L"结束进程失败：" + platform::FormatWin32Error(code) };
            }
            AddAudit(clientPid, L"KillProcess", target, L"成功");
            return { L"1", L"ok", L"已结束 " + target };
        }

        if (command == Command::RunProcess) {
            if (args.size() < 2 || args[1].empty())
                return { L"0", L"缺少命令行" };
            const std::wstring commandLine = args[1];
            std::vector<wchar_t> mutableLine(commandLine.begin(), commandLine.end());
            mutableLine.push_back(L'\0');

            STARTUPINFOW si{ sizeof(si) };
            PROCESS_INFORMATION pi{};
            const BOOL created = CreateProcessW(
                nullptr, mutableLine.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                nullptr, nullptr, &si, &pi);
            if (!created) {
                const DWORD code = GetLastError();
                AddAudit(clientPid, L"RunProcess", commandLine,
                         L"失败：" + platform::FormatWin32Error(code));
                return { L"0", L"创建进程失败：" + platform::FormatWin32Error(code) };
            }

            CloseHandle(pi.hThread);
            const DWORD wait = WaitForSingleObject(pi.hProcess, 120000);
            if (wait == WAIT_TIMEOUT) {
                AddAudit(clientPid, L"RunProcess", commandLine,
                         L"超时，进程仍在运行 PID " + std::to_wstring(pi.dwProcessId));
                CloseHandle(pi.hProcess);
                return { L"1", L"已启动，120 秒内未退出",
                         L"PID " + std::to_wstring(pi.dwProcessId) };
            }

            DWORD exitCode = static_cast<DWORD>(-1);
            GetExitCodeProcess(pi.hProcess, &exitCode);
            CloseHandle(pi.hProcess);
            AddAudit(clientPid, L"RunProcess", commandLine,
                     L"退出码 " + std::to_wstring(exitCode));
            if (exitCode != 0) {
                return { L"0", L"进程退出码 " + std::to_wstring(exitCode),
                         L"PID " + std::to_wstring(pi.dwProcessId) };
            }
            return { L"1", L"执行成功",
                     L"PID " + std::to_wstring(pi.dwProcessId) };
        }

        AddAudit(clientPid, CommandName(command), L"", L"拒绝：未知命令");
        return { L"0", L"未知命令" };
    }

    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::atomic<bool> running_{ false };
    std::thread thread_;
    std::wstring token_;
    ULONGLONG startedAt_ = 0;
    std::wstring auditPath_;
    mutable std::mutex auditMutex_;
    std::vector<AuditEvent> audit_;
};

class BrokerApp {
public:
    bool Start() {
        std::wstring error;
        if (!service_.Start(&error)) {
            MessageBox(static_cast<HWND>(nullptr), L"ZBroker 启动失败", error,
                       MessageBox::Icon::Error, FastButton::OK, true);
            return false;
        }

        if (!win_.Create(860, 560, L"ZBroker 管理员处理服务")) return false;
        win_.SetMinSize(680, 420);
        win_.SetIcon(platform::LoadAppIcon(GetSystemMetrics(SM_CXICON),
                                           GetSystemMetrics(SM_CXSMICON)),
                     platform::LoadAppIcon(GetSystemMetrics(SM_CXSMICON),
                                           GetSystemMetrics(SM_CXSMICON)));

        auto root = win_.GetRootColumnBox();
        root->SetMargin(Thickness(18, 16, 18, 16));
        root->SetSpacing(12.0f);

        auto hero = std::make_shared<ColumnBox>();
        hero->SetSpacing(4.0f);
        hero->AddChild(std::make_shared<Label>(L"ZBroker 管理员处理服务"));
        status_ = std::make_shared<Label>(L"正在运行 · 固定命令白名单 · 全程审计");
        hero->AddChild(status_);
        auto auditLabel = std::make_shared<Label>(L"审计日志：" + service_.AuditPath());
        auditLabel->SetTextOverflow(Label::TextOverflow::Ellipsis);
        auditLabel->SetToolTip(service_.AuditPath());
        hero->AddChild(auditLabel);
        auto heroCard = std::make_shared<Card>();
        heroCard->SetContent(hero);
        heroCard->SetFillWidth(true);
        root->AddChild(heroCard);

        root->AddChild(std::make_shared<Label>(L"最近请求"));
        table_ = std::make_shared<TableView>();
        table_->SetFillHeight(true);
        table_->SetColumnCount(5);
        table_->SetHorizontalHeaderLabels({ L"时间", L"客户端 PID", L"命令", L"目标", L"结果" });
        table_->SetColumnWidth(0, 150.0f);
        table_->SetColumnWidth(1, 90.0f);
        table_->SetColumnWidth(2, 110.0f);
        table_->SetColumnWidth(3, 260.0f);
        table_->SetColumnWidth(4, 180.0f);
        root->AddChild(table_);

        auto actions = std::make_shared<RowBox>();
        actions->SetSpacing(8.0f);
        actions->SetHeight(30.0f);
        auto spacer = std::make_shared<Label>(L"");
        spacer->SetFillWidth(true);
        actions->AddChild(spacer);
        auto hide = std::make_shared<Button>(L"隐藏到托盘");
        hide->SetWidth(110.0f);
        hide->SetHeight(28.0f);
        hide->Connect(hide->Clicked, [this]() { win_.Hide(); });
        actions->AddChild(hide);
        auto refresh = std::make_shared<Button>(L"刷新");
        refresh->SetWidth(80.0f);
        refresh->SetHeight(28.0f);
        refresh->Connect(refresh->Clicked, [this]() { RefreshTable(); });
        actions->AddChild(refresh);
        auto exit = std::make_shared<Button>(L"退出服务");
        exit->SetWidth(92.0f);
        exit->SetHeight(28.0f);
        exit->Connect(exit->Clicked, [this]() { RequestStop(); });
        actions->AddChild(exit);
        root->AddChild(actions);

        win_.Connect(win_.Closing, [this](bool* cancel) {
            if (!exiting_) {
                if (cancel) *cancel = true;
                win_.Hide();
            }
        });

        trayMenu_ = std::make_shared<Menu>();
        trayMenu_->AddItem(L"显示管理员服务", [this]() {
            win_.Show();
            win_.ShowActivate(Window::ActivateMode::All);
        });
        trayMenu_->AddItem(L"退出管理员服务", [this]() { RequestStop(); });
        tray_.Add(platform::LoadAppIcon(16, 16), L"ZBroker 管理员服务");
        tray_.SetMenu(trayMenu_);
        tray_.DoubleClicked.connect([this]() {
            win_.Show();
            win_.ShowActivate(Window::ActivateMode::All);
        });

        refreshTimer_ = win_.CreateTimer(400);
        refreshTimer_->Tick.connect([this]() { RefreshTable(); });
        refreshTimer_->Start(400);
        RefreshTable();
        win_.Show();
        return true;
    }

    void Run() { win_.Run(); }

private:
    void RefreshTable() {
        const auto events = service_.Snapshot();
        auto snapshot = std::make_shared<const std::vector<AuditEvent>>(events);
        table_->SetCellLabelProvider(
            static_cast<int>(snapshot->size()), 5,
            [snapshot](int row, int col, Label& label) {
                if (row < 0 || row >= static_cast<int>(snapshot->size())) return;
                const auto& event = (*snapshot)[static_cast<size_t>(row)];
                switch (col) {
                case 0: label.SetTextFast(event.time); break;
                case 1: label.SetTextFast(event.clientPid); break;
                case 2: label.SetTextFast(event.command); break;
                case 3: label.SetTextFast(event.target); break;
                case 4: label.SetTextFast(event.result); break;
                default: break;
                }
                label.SetTextOverflow(Label::TextOverflow::Ellipsis);
            });
        if (status_) {
            status_->SetText(L"正在运行 · 请求 " + std::to_wstring(events.size()) +
                             L" 条 · 固定命令白名单 · 全程审计");
        }
    }

    void RequestStop() {
        if (exiting_) return;
        exiting_ = true;
        if (refreshTimer_) refreshTimer_->Stop();
        service_.Stop();
        win_.Close();
    }

    Window win_;
    std::shared_ptr<Label> status_;
    std::shared_ptr<TableView> table_;
    std::shared_ptr<Menu> trayMenu_;
    TrayIcon tray_;
    std::shared_ptr<Timer> refreshTimer_;
    BrokerService service_;
    bool exiting_ = false;
};

} // namespace

int RunBrokerMode() {
    if (!platform::IsElevated()) {
        if (platform::RelaunchElevated()) return 0;
        return 1;
    }

    static HANDLE singleton = CreateMutexW(
        nullptr, TRUE, L"Local\\ZBroker.Service.Singleton");
    if (singleton && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ThemeManager::SetFollowSystem(true);

    bool ok = false;
    {
        BrokerApp app;
        ok = app.Start();
        if (ok) app.Run();
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
    ExitProcess(ok ? 0 : 1);
}

} // namespace ze::broker
