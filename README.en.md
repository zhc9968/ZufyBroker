# ZBroker

[简体中文](README.md) | [English](README.en.md)

**A local Windows multi-privilege execution broker, task manager, and
interactive STDIO service.**

ZBroker combines an elevated Windows service, a tray management UI, and a
standard-user CLI client into one `ZBroker.exe`. After a single UAC approval,
scripts and automation can submit authenticated and policy-controlled command
requests over a local named pipe with structured auditing.

> **Security notice**
>
> ZBroker is a high-privilege execution tool, not a sandbox. The `admin` and
> `trustedinstaller` tiers are highly privileged. Callers must obtain explicit
> user approval before `run`, `kill`, or process-tree operations and should
> follow least privilege.

| Item | Value |
| --- | --- |
| Current version | 2.8.0 |
| Protocol | protocol 9 |
| Platform | Windows 10 / 11 x64 |
| Distribution | Single `ZBroker.exe` |
| Language | C++20 / MSVC |
| UI | ZufyUI 2.3.4 (MIT) |
| Detailed usage (Chinese) | [USAGE.md](USAGE.md) |
| MCP guide (Chinese) | [MCP.md](MCP.md) |
| Changelog (Chinese) | [CHANGELOG.md](CHANGELOG.md) |

## What ZBroker Does

- **One binary, two roles**: without arguments (or with `serve`) it starts the
  administrator tray service. With `ensure`, `status`, `capabilities`,
  `environment`, `system`, `run`, `kill`, or `tasks` it acts as the client.
- **One UAC, long-lived service**: `ensure` elevates once. Subsequent
  standard-user calls use an authenticated local named pipe.
- **Four real token tiers**: `admin`, `standard`, `guest`, and
  `trustedinstaller`. Every response and audit record includes the effective
  `privilege`.
- **Managed task lifecycle**: stable task IDs, PIDs, status, exit codes, wait,
  terminate, process-tree terminate, suspend, and resume.
- **Interactive STDIO and real consoles**: raw-byte bidirectional STDIO,
  `create` / `attach:<PID>` / `create-attach` console modes, and STDIO
  redirection of an already-running task to a new console.
- **Policy and audit**: per-instance HKLM policy, caller whitelist/blacklist,
  confirmation policy, bounded capture, structured JSON Lines audit.
- **Service pause gate**: the UI can pause the service, record/display a reason,
  keep basic queries and workload-reducing actions available, and block new or
  resumed tasks server-side. Disabling basic responses makes paused pipes go
  completely silent.
- **Agent system awareness**: `status`, `environment`, and `capabilities`
  return structured OS/runtime state, policy/pause/task health, and parameter
  schemas.
- **Structured system operations**: a fixed catalog runs through a same-EXE
  helper using stdin JSON instead of a shell, still under explicit privilege,
  policy, confirmation, pause gate, and audit.
- **Isolated instances**: `--instance=<id>` creates independent pipes,
  singleton, token store, and audit path for side-by-side validation.
- **Rich local UI**: service metrics, command runner, a unified task-and-request
  table, and security settings with live filters, semantic colors, tooltips,
  and context menus.
- **MCP server for agents**: `ZBroker.exe mcp --stdio` exposes twelve
  policy-controlled and audited tools to MCP hosts. It supports both modern
  `2026-07-28` and legacy `2025-11-25` protocol eras.

ZBroker is local to one Windows machine. It does not expose an HTTP/REST/gRPC
listener, cross-user broker, or remote-host execution interface.

## Requirements

### Runtime

- Windows 10 or Windows 11, x64.
- An administrator account for the initial UAC approval.
- The Release executable statically links the C++ runtime; a separate VC++
  Redistributable is not required.
- No Authenticode certificate is configured in this repository. Windows may
  show an "Unknown publisher" prompt for locally built or downloaded binaries.

### Build

- Visual Studio with the MSVC x64 C++20 toolchain.
- Windows SDK.
- PowerShell 5.1 or newer for `build.ps1` and `tools\run_tests.ps1`.

## Quick Start

### Build from source

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

The release artifact is `dist\ZBroker.exe`. To build without stopping a
running default instance:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1 -NoKill
```

The result is written under `tmp_fast\no-kill-<timestamp>\ZBroker.exe`.

### Start the service

```powershell
.\dist\ZBroker.exe ensure
.\dist\ZBroker.exe status
.\dist\ZBroker.exe capabilities
.\dist\ZBroker.exe environment
```

`ensure` starts the same executable through `runas` and requests one UAC
approval. You can also double-click `ZBroker.exe`. `status` returns one JSON
line whose `data` contains service/worker/pause state, task and audit counters,
policy, a Windows environment snapshot, and a capability summary.

Structured operations require an explicit tier and accept sensitive parameters
from a file or stdin:

```powershell
.\dist\ZBroker.exe system process.list --as=standard --params='{"limit":20}'
'{"path":"C:\\Windows"}' | .\dist\ZBroker.exe system filesystem.stat --as=standard --params-stdin
```

### Run commands

Omitting `--as` keeps legacy behavior and uses `admin`. Prefer explicit
`standard` or `guest` when elevation is not required:

```powershell
.\dist\ZBroker.exe run --as=standard -- 'cmd.exe /d /c whoami /groups'
.\dist\ZBroker.exe run --as=guest -- 'cmd.exe /d /c whoami /groups'
.\dist\ZBroker.exe run --as=admin -- 'cmd.exe /d /c whoami /all'
.\dist\ZBroker.exe run --as=trustedinstaller -- 'whoami.exe /user'
```

### Inspect tasks

```powershell
.\dist\ZBroker.exe tasks list
.\dist\ZBroker.exe tasks status --id=42
.\dist\ZBroker.exe tasks wait --id=42 --timeout-ms=30000
```

The CLI writes one line of UTF-8 JSON to standard output and uses the process
exit code for command-level success or failure.

## MCP for Agents

MCP (Model Context Protocol) is a standard that lets agent hosts discover and
invoke external tools. ZBroker includes an STDIO MCP server:

```powershell
.\dist\ZBroker.exe mcp --stdio
```

The MCP process runs with normal user privileges. It forwards tool calls over
the authenticated local named pipe to the already-running ZBroker service;
that service still enforces policy, user confirmations, same-path/token
authentication, and audit logging.

Current tools: `zbroker_status`, `zbroker_capabilities`, `zbroker_environment`,
`zbroker_system_operation`, `zbroker_run`, `zbroker_list_tasks`,
`zbroker_task_status`, `zbroker_wait_task`, `zbroker_terminate_task`,
`zbroker_suspend_task`, `zbroker_resume_task`, and `zbroker_kill_process`.
`zbroker_run` and `zbroker_system_operation` require an explicit privilege tier,
add no implicit shell, and do not default to `admin`. While paused, mutation
tools fail with `SERVICE_PAUSED` and include the pause reason.

See [MCP.md](MCP.md) for terminology, client configuration examples, tool
schemas, and security notes. MCP progress notifications, event subscriptions,
resources/prompts, and Streamable HTTP are not implemented yet.

### DSHNext / DeepSeek Harness Plugin

The verified DSHNext configuration bundle is in [dsh-plugin/](dsh-plugin/).
Its MCP row connects `@deepseek-ai/dsh-mcp-client` to
`ZBroker.exe mcp --stdio` and registers nine `mcp__zbroker__*` tools in the
DSH agent. It was installed and read-only tested on DSH Desktop Next
`2.0.22-next`; see [dsh-plugin/README.md](dsh-plugin/README.md) for setup and
verification details.

## Privilege Tiers

| Tier | Token source | Intended use |
| --- | --- | --- |
| `admin` | Elevated Broker administrator primary token | Administrator commands explicitly approved by the user |
| `standard` | Non-elevated primary token of the current interactive user's Explorer | Normal-user context without administrator capability |
| `guest` | Restricted primary token derived from `standard`, Low integrity | Unknown or untrusted commands with reduced write and privilege capability |
| `trustedinstaller` | TrustedInstaller primary token copied from an SCM-verified `TrustedInstaller.exe` service process | Operations that genuinely require component ownership |

`guest` is not the built-in Windows Guest account and does not create a new
user. It still represents the current user with reduced integrity and disabled
maximum privileges. It is not a kernel or network malware sandbox.

TrustedInstaller handling is deliberately conservative: ZBroker only queries
the service and starts it on demand. It never requests `SERVICE_STOP`, never
stops or reconfigures Windows Modules Installer, and exposes no generic SYSTEM
tier.

## Execution Modes

| Mode | Arguments | Behavior |
| --- | --- | --- |
| Hidden start class | default, `--window=hidden` | Uses `CREATE_NO_WINDOW` |
| Natural start class | `--window=auto` | Does not force a hidden or new console; controlled by `AllowWindow` |
| Bounded capture | `--capture` | Runs through `cmd.exe /d /s /c`; returns at most 8000 characters per stream |
| Interactive STDIO | `--interactive --encoding=<enc>` | Long-lived raw-byte stdin/stdout/stderr relay |
| Real console | `--console=create`, `attach:<PID>`, `create-attach` | New console, attach to an existing console, or allocate and bind a new console; controlled by `AllowConsole` |

`--capture`, `--window=auto`, `--interactive`, and real-console modes are
mutually exclusive. A running in-window interactive task can move its STDIO to
a newly allocated console through `BrokerInteractiveSession::RedirectToConsole`
or the UI without changing its PID, task ID, token, or process.

## Task Management

```powershell
.\dist\ZBroker.exe tasks list
.\dist\ZBroker.exe tasks status --id=42
.\dist\ZBroker.exe tasks wait --id=42
.\dist\ZBroker.exe tasks wait --id=42 --timeout-ms=30000
.\dist\ZBroker.exe tasks terminate --id=42 --reason="user requested"
.\dist\ZBroker.exe tasks terminate --id=42 --tree --reason="cleanup"
.\dist\ZBroker.exe tasks suspend --id=42 --tree
.\dist\ZBroker.exe tasks resume --id=42 --tree
```

The service retains active tasks and the most recent 500 completed tasks.
Suspend/resume use `NtSuspendProcess` / `NtResumeProcess` from ntdll and are
governed by `AllowSuspend`.

## Management UI

- **Service overview**: service PID, audit counters, copy-PID feedback, and
  basic actions. Clicking the service-process card copies its PID. A
  Pause/Resume button opens a ZufyUI reason dialog; the badge, tooltip, and
  notice display the active pause reason. In-process UI controls remain usable
  while paused for policy, log, terminate, and suspend work.
- **Run command**: privilege, command line and working directory selection;
  structured application execution log on the left and a single editable
  interactive terminal on the right.
- **Task manager**: one unified task-and-request table. Audit events carrying a
  structured `taskId` merge into their task row; requests without a task
  snapshot remain as request-only rows. Keyword search, status filters
  (active/running/suspended/completed/failed/denied/request-only), semantic
  colors, full-cell tooltips, context-menu copy, task actions, log opening,
  and refresh are all available in the same table.
- **Security settings**: privilege-tier switches, confirmation policy,
  capture/window/console/suspend capabilities, "allow basic responses while
  paused" (default on), and caller lists. Changes are written to the current
  instance's HKLM policy immediately.

New installations default `ConfirmRun=true`, `ConfirmTrustedInstaller=true`,
and `ConfirmKill=true`; explicitly saved existing policy is not overwritten.
With basic responses enabled, a paused service allows `status`, capabilities,
environment, task list/status, read-only operations, terminate, suspend, kill,
and instance shutdown. It rejects run/create, wait, resume, and mutating
operations with `SERVICE_PAUSED` plus the pause reason. With basic responses
disabled, every paused pipe connection is disconnected before reading a frame,
including `status`; only in-process UI controls continue to work.

The main window and ZufyUI confirmation dialogs explicitly disable UI
Automation. Use the CLI, named pipe, and audit log for automation.

## Isolation and Safe Updates

Each `--instance=<id>` creates independent pipe names, a singleton mutex,
token registry key, and audit path. Instance IDs are normalized to lowercase
`[a-z0-9][a-z0-9_-]*`, up to 32 characters.

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1 -NoKill
New-Item -ItemType Directory -Force .\standby
Copy-Item .\tmp_fast\no-kill-<timestamp>\ZBroker.exe .\standby\ZBroker.exe
.\standby\ZBroker.exe --instance=standby ensure
.\standby\ZBroker.exe --instance=standby status
.\standby\ZBroker.exe --instance=standby run --as=guest -- 'cmd.exe /d /c exit 0'
```

The default and standby instances do not stop, overwrite tokens for, or share
audits with each other. Exit the old default instance before switching the
default executable to a new version.

## CLI and C++ API

The public C++ client API is in [`src/BrokerClient.h`](src/BrokerClient.h):

- `StatusViaBroker` (`PingBroker` compatibility alias), `EnsureBroker`,
  `InvokeBroker`, `ListCapabilitiesViaBroker`, `GetEnvironmentViaBroker`,
  `RunSystemOperationViaBroker`
- `RunProcessViaBroker`, `KillProcessViaBroker`
- `ListTasksViaBroker`, `GetTaskStatusViaBroker`, `WaitTaskViaBroker`
- `TerminateTaskViaBroker`, `SuspendTaskViaBroker`, `ResumeTaskViaBroker`
- `ShutdownServiceViaBroker`
- `BrokerInteractiveSession` (`Start`, `SendInput`, `CloseInput`,
  `RedirectToConsole`, `Wait`, `Result`)
- CLI MCP entry point: `ZBroker.exe mcp --stdio`

There is no public HTTP/REST/gRPC API. Clients use local named pipes with
protocol 9. The server accepts only clients at the same full executable path
that possess the per-instance shared token. Frames are capped at a 64 KiB
payload and at most 64 command-line arguments.

## Native System API Roadmap

> This section is a roadmap, not a claim that everything is already available
> in 2.8.0. The current release ships `capabilities`, `environment`, and the
> fixed `RunSystemOperation` catalog: `environment.get`, `process.list`,
> `process.get`, `service.query`, `filesystem.stat`, and
> `filesystem.create_directory`.

The next stage is not to expose every Win32 API as an MCP tool. The goal is a
**domain-level, fixed-allowlist, auditable Native System API**: agents receive
stable operations while ZBroker composes one or more native APIs internally and
enforces schemas, the selected token tier, pause gate, confirmation policy,
timeouts, cancellation, result validation, and auditing in one place.

Design rules:

- Model domains such as `process.inspect`, `security.inspect_token`,
  `service.inspect`, and `filesystem.inspect_security`, not raw API function
  names.
- Keep read-only inspection separate from mutation. The capability registry is
  code-defined; callers cannot register arbitrary Win32 calls or load elevated
  plug-ins.
- Execute under the chosen real `admin` / `standard` / `guest` /
  `trustedinstaller` token. Policy, confirmation, pause decisions, and audit are
  enforced by the Broker, never trusted from the client.
- Distinguish not-found, access-denied, unsupported, exited, and unknown fields.
  Process identity uses PID plus creation time to detect PID reuse. Large ACL,
  group, and process results need pagination or cursors rather than exceeding the
  64 KiB protocol limit.

Recommended order:

1. Extend operation metadata with domain, fine-grained risk, pause class,
   confirmation class, per-operation timeout, result limits, redaction, and
   stable error codes, generated from one source for validation, CLI, and MCP.
2. Add Windows Job Objects for kernel-owned process-tree and lifecycle control.
   New tasks can be created suspended, assigned to the job, and resumed, avoiding
   snapshot-only parent/PID weaknesses.
3. Ship read-only inspectors first: Process (image, parent, creation time,
   session, basic token summary, integrity), Token (SID, groups, privileges,
   elevation/restricted state), Service (state, config, dependencies, account
   summary), and File Security (owner, DACL/SACL where readable, inheritance,
   reparse point, and `AccessCheck` for an explicit access mask).
4. Build file, registry, service, device, and process monitoring on the existing
   event-subscription API and Task IDs, including cancellation, timeouts,
   backpressure, and explicit overflow signals.
5. Add mutations last. Service control needs a protected-service deny list and
   must never touch TrustedInstaller, Windows Update, Defender, or other critical
   services. Registry writes and ACL changes need separate policy classes,
   default-off configuration, and strong confirmation.

Explicitly out of scope for the first phase:

- Exposing `SetThreadToken`, `ImpersonateLoggedOnUser`, or
  `AdjustTokenPrivileges` to callers. Token creation, duplication, and elevation
  remain internal Broker privilege machinery.
- Treating `NtQueryInformationProcess` command-line/PEB reads as a general
  feature. They are version-, architecture-, protection-, and access-sensitive,
  and command lines often contain secrets.
- Early arbitrary registry writes, `RegSetKeySecurity`, or `SetFileSecurityW`;
  also do not label an open-probe as a definitive “file is locked” answer.
- Desktop/window automation in the first phase. Window handles belong to a
  specific window station and logon session, ZBroker disables UIA, and existence,
  visibility, and interactability are different properties.

## Audit and Security Boundaries

Default audit log:

```text
%LOCALAPPDATA%\ZBroker\broker-audit.log
```

Standby instance audit log:

```text
%LOCALAPPDATA%\ZBroker\instances\<instance>\broker-audit.log
```

Each line is a UTF-8 JSON object containing sequence, time, an optional
structured `taskId`, caller PID and full image path, command, privilege, target,
outcome class, and result. The UI retains the recent 250 audit records and the
recent 500 completed tasks, merging task-linked audit events by `taskId` and
showing remaining requests as request-only rows. The audit file is append-only
in normal operation but is not rotated or tamper-evident; archive it according
to your operational requirements.

Important boundaries:

- High-privilege code running as the same user with access to the same
  executable path and token can still abuse the broker.
- `admin` and `trustedinstaller` tasks inherit high privilege.
- `guest` is a Low-integrity restricted token, not a Windows Guest login or
  kernel sandbox.
- The audit log is an audit trail, not a tamper-proof ledger. The same user can
  modify or delete files under `%LOCALAPPDATA%`.
- Release binaries have no Authenticode certificate configured.
- `--window=auto` is only a natural launch class and does not guarantee console
  STDIO binding.

## Build and Test

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1
```

`build.ps1` creates `dist\ZBroker.exe`. `-NoKill` avoids stopping running
instances and `-SkipTests` builds without running tests. Normal builds only
check encoding and fail on mismatches; `-FixEncoding` is the explicit repair
mode. The test script uses `/W4 /WX`, C++20, and x64. The latest 2.8.0 Release
build completed with `674 passed, 0 failed`.
`.github/workflows/ci.yml` builds/tests main and pull requests; pushing a `v*`
tag runs `release.yml` to build, test, generate `ZBroker.exe.sha256`, and create
the GitHub Release.

## Repository Layout

```text
src/                   Service, client, protocol, policy, audit, UI, terminal model
tests/                 Core unit and loopback tests
tools/run_tests.ps1    Warning-clean test build and execution
third_party/ZufyUI/    Pinned ZufyUI 2.3.4 headers (MIT)
build.ps1              Release/Debug build entry point
ZBroker.vcxproj        MSVC x64 C++20 project
USAGE.md               Detailed CLI/UI/policy/error documentation (Chinese)
CHANGELOG.md           Version history (Chinese)
AGENTS.md              Engineering constraints and validation gates (Chinese)
MCP.md                 MCP terminology, client setup, tools, and boundaries
dsh-plugin/            DSHNext/DeepSeek Harness plugin bundle and verification
README.md              Chinese project homepage
README.en.md           English project homepage
```

## Contributing

1. Read [AGENTS.md](AGENTS.md) for engineering, security, and validation
   requirements.
2. Preserve the single-EXE distribution model and the named-pipe
   authentication, shared-token, same-path, policy, and audit boundaries.
3. Update [USAGE.md](USAGE.md) and tests when protocol, privilege, policy,
   task-management, or terminal behavior changes.
4. Run `powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1` and
   `git diff --check` before submitting changes.
5. Include Windows version, `ZBroker.exe version`, reproduction steps, expected
   and actual results, and redacted logs in issue reports. Never publish tokens,
   passwords, or sensitive command lines in a public issue.
6. Report security issues privately through the hosting platform's security
   reporting channel when available instead of posting exploit details in a
   public issue.

## Third-Party Components

- **ZufyUI 2.3.4**: upstream
  [zhc9968/ZufyUI](https://github.com/zhc9968/ZufyUI), commit
  `2df7afb501d89e2474a9ae3f1b9f0a7ed7754c43`. See
  [third_party/ZufyUI/LICENSE](third_party/ZufyUI/LICENSE) and
  [third_party/ZufyUI/UPSTREAM.md](third_party/ZufyUI/UPSTREAM.md).
- Other build dependencies are listed in [ZBroker.vcxproj](ZBroker.vcxproj).

## License

This project is licensed under the **MIT License**.

Copyright (c) 2026 **zhc9968**. The full license text is in the repository-root
[LICENSE](LICENSE).

The bundled ZufyUI component is covered by its own MIT license at
[third_party/ZufyUI/LICENSE](third_party/ZufyUI/LICENSE).
