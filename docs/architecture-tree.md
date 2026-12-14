# HMCSM（MSM-Rebuild）架构树

> 状态：架构定稿；M0 骨架、M1 单机核心、M1.5（Mod/插件、性能监控、WatchDog）、M2（WSS/TLS、配对与设备管理、多进程接管）已实现；M3 自动化进行中（已交付诊断与自动修复 doctor）；玩家管理（白名单 / OP / 封禁 / 封禁 IP / usercache）已实现（C++ 内核 / C ABI / SQLite / CLI / 事件 / Job / 下载 / 配置 / 文件 / 备份 / Mod / 性能 / WatchDog / 远程 API / TLS / WSS / 配对 / 接管 / 诊断 / 玩家 / 测试）。
> 本文档只保留架构树、设计原则与总体架构；逐模块详细解释见 [module-reference.md](module-reference.md)。

---

## 1. 项目定位

HMCSM 是一套面向 Minecraft Java 版服务端的多端管理器，核心能力包括：

- 服务端实例的创建、导入、启停、配置、Mod / 插件、世界、备份、监控与自动修复
- 本机单程序直接控制，同时可被桌面远控端、Android 远控端、WebUI、机器人接入
- C++ 首发，Rust 作为同协议、同 C ABI 的可替换内核
- 本地优先、隐私优先，不依赖任何外部服务即可完整运行

非目标：

- 不做 Minecraft 客户端启动器
- 不做基岩版（BDS）
- v1 不做程序自动更新，只做版本检查提示
- v1 不做多控制器聚合，但协议与界面预留
- v1 不做 iOS / macOS，只预留

---


## 2. 设计原则

1. **内核是唯一能力源**：所有业务能力都在 Execution 层，Interface 只是壳。
2. **调用链固定**：外部入口统一为 Interface → Control → Management → Execution；内核内部普通操作可直接执行，敏感操作必须经过 Management。
3. **普通与敏感分级**：Storage、Logging、Tracing、Event Bus 等普通读写 / 发布直接执行；敏感数据访问与敏感动作统一经 Management 做策略、权限与审计。
4. **敏感清单明确**：鉴权与权限变更、进程杀停、文件删除 / 写入、配置写入、自动修复、备份恢复、实例 / 群组增删、令牌变更等，必须经过 Management 与审计。
5. **本地直连、远程统一协议**：本地 GUI / CLI / TUI 与内核同进程，通过 C ABI 调用；远程端统一走 WSS + TLS + protobuf。
6. **隐私优先、默认最小暴露**：默认只监听 127.0.0.1；身份与凭据字段加密；日志脱敏；无遥测；云端 AI 默认关闭。
7. **实例照单全收**：一个实例 = 一个目录 + 一个 `server.jar` + 运行时状态；内部世界 / Mod / 插件不做强 schema，动态发现。
8. **状态、任务、事件、身份、恢复优先**：这五类基础能力先于业务功能定义。
9. **可替换内核**：C++ / Rust 共用同一 C ABI 与 protobuf 协议，GUI 不感知内核语言。
10. **插件隔离**：所有插件 / 扩展运行在独立进程，通过 IPC 与控制内核交互。

---


## 3. 总体架构

### 3.1 分层

```text
┌──────────────────────────────────────────────────────────────┐
│ Interface                                                    │
│  CLI / TUI / Desktop GUI / WebUI / Robot Reply               │
└───────────────┬──────────────────────────────────────────────┘
                │ 本机 C ABI 直连 ｜ 远程 WSS + TLS + protobuf
┌───────────────▼──────────────────────────────────────────────┐
│ Control                                                      │
│  Local Direct Connection                                     │
│  Remote Connection Interface (API)                           │
│    ├─ WebUI                                                  │
│    ├─ Remote（桌面 / Android）                               │
│    └─ Adapters（NapCat / OneBot / Webhook）                   │
└───────────────┬──────────────────────────────────────────────┘
┌───────────────▼──────────────────────────────────────────────┐
│ Management                                                   │
│  Process Supervisor / Path Guard / Resource Governor         │
│  Invocation Bus / Policy Engine / Port Allocator             │
│  Risk & Approval Engine                                      │
└───────────────┬──────────────────────────────────────────────┘
┌───────────────▼──────────────────────────────────────────────┐
│ Execution                                                    │
│  Download / Server / Settings / Performance / File           │
│  AI / Other Managers / Proxy & Network                       │
└──────────────────────────────────────────────────────────────┘

横向基础服务（被以上各层注入使用）：
Instance & Group Registry / Job Center / Event Bus / Identity
Logging & Audit & Tracing / Storage / Secrets / Shared Cache
Backup / Scheduler / Notification / Trash & GC / Plugin Host
Update Checker
```

### 3.2 进程形态

- **本机单程序**：GUI / CLI / TUI 与内核在同一进程；跨语言时通过 C ABI 链接。
- **远程前端**：桌面远控端、Android 远控端、WebUI、机器人都作为独立客户端，通过远程 API 接入。
- **headless**：Linux 服务端可无 GUI 运行，仅提供远程 API。
- **插件进程**：所有插件 / 扩展运行在独立进程，通过 IPC 与内核通信。
- **代理解耦**：插件、机器人适配器、下载源适配器等外部集成均以进程或适配器形式隔离。

### 3.3 调用与事件

- 外部命令 / 查询：Interface → Control → Management → Execution。
- 内核内部：普通操作直接执行；敏感操作必须经过 Management 的策略、权限与审计。
- 事件：Execution 发布到 Event Bus；普通事件直接推送订阅者，敏感事件先经 Management 策略与审计。
- 审计：敏感命令与敏感事件都写入 Audit Store。
- 长任务：统一提交到 Job Center，返回 Job ID，通过事件推送进度。

---


## 4. 模块总览

```text
HMCSM
├─ Interface
│  ├─ Shared UI Core
│  ├─ CLI
│  ├─ TUI
│  ├─ Desktop GUI（Flutter）
│  ├─ WebUI（React + TypeScript）
│  └─ Robot Reply
├─ Control
│  ├─ Local Direct（C ABI）
│  ├─ Remote API
│  │  ├─ Transport
│  │  ├─ Auth & Session
│  │  ├─ Command Router
│  │  ├─ Event Stream
│  │  ├─ File Transfer
│  │  ├─ Static Hosting
│  │  └─ Enrollment / Pairing
│  └─ Adapters（OneBot / NapCat / Webhook）
├─ Management
│  ├─ Process Supervisor
│  ├─ Path Guard
│  ├─ Resource Governor
│  ├─ Invocation Bus
│  ├─ Policy Engine
│  ├─ Port Allocator
│  └─ Risk & Approval Engine
├─ Kernel Base Services
│  ├─ Instance & Group Registry
│  ├─ Job Center
│  ├─ Event Bus
│  ├─ Identity / Auth / Session
│  ├─ Logging / Audit / Tracing
│  ├─ Storage Service
│  ├─ Secrets & Certificate Manager
│  ├─ Shared Artifact Cache
│  ├─ Backup Manager
│  ├─ Scheduler
│  ├─ Notification Center
│  ├─ Trash & GC
│  ├─ Plugin Host
│  └─ Update Checker
├─ Execution
│  ├─ Download Manager
│  ├─ Server Manager
│  ├─ Settings Editor
│  ├─ Performance Monitor
│  ├─ File Service
│  ├─ AI Integration
│  ├─ Other Manager Adapters
│  └─ Proxy / Network Manager
└─ Platform
   ├─ Service Installer
   ├─ Packaging & Release
   └─ Diagnostics
```

---


## 5. 模块索引

| 层 / 部分 | 内容 | 详细说明 |
|---|---|---|
| Interface | CLI / TUI / Desktop GUI / WebUI / Robot、功能矩阵 | [module-reference.md](module-reference.md) 第 1 章 |
| Control | Local Direct（C ABI）、Remote API、鉴权、配对、适配器 | 第 2 章 |
| Management | 进程 / 路径 / 资源管控、调用总线、策略、风险审批 | 第 3 章 |
| Kernel 基础服务 | 实例与群组、Job、事件、身份、日志、存储、备份、调度、通知、插件、更新 | 第 4 章 |
| Execution | Download、Server、Settings、Performance、File、AI、其他管理器、代理群组 | 第 5 章 |
| 数据与协议 | 数据模型、C ABI、远程协议、存储、安全、部署、非功能 | 第 6–11 章 |
| 待定与术语 | 待定项、术语 | 第 12–13 章 |

## 6. 建议实现路线

- **M0 骨架**：C++ 内核 + C ABI + SQLite + 单实例生命周期 + CLI / 日志 / 事件 + 最小 Flutter / React
  - 已完成：C++ 内核、C ABI、SQLite、单实例生命周期、CLI、日志、事件、React WebUI 骨架、单元 / 集成测试
  - 待补：Flutter 骨架（当前构建环境未提供 Flutter SDK）
- **M1 单机可用**：Download / Server Creation / 启停 / 控制台 / 配置 / 文件 / 备份 + 权限 / 审批
  - 已完成：Job Center、Download Manager、PaperMC Fill v3 / Adoptium 源适配器、从源创建实例、Java 运行时安装与自动选择、控制台 stdin、`server.properties` 编辑、Path Guard 文件服务、本地全量备份与清单、L0-L2 自动审计 / L3-L4 阻断
  - 已完成（M1.5）：Mod / 插件发现与元数据解析、URL 安装、启停 / 删除；性能采集与 TPS / MSPT 解析；WatchDog 崩溃循环、低 TPS、控制台静默与可选自动重启
  - 已完成：玩家管理——读写实例根目录 `whitelist.json` / `ops.json` / `banned-players.json` / `banned-ips.json`（`usercache.json` 只读），Path Guard 防路径逃逸 + 原子写入；CLI `player`、C ABI、远程 `/api/v1/instances/{id}/players` 同步提供；写入经 L2 审计（`level` 0–4 校验、`expires` 默认 `forever`、Minecraft 兼容时间戳）
  - 待补：世界、审批 UI、增量备份、Range 续传
- **M2 多实例与远程**：Instance & Group Registry、Job Center、WSS / TLS / 配对、Android / WebUI、Performance Monitor
  - 已完成：本地 HTTP JSON 远程 API、Bearer Token、事件热回放、WebUI 静态托管、`serve` 常驻控制进程与 `api` 多进程控制客户端；TLS（自签 ECDSA 证书，`serve --tls`）、WSS 端口复用（`/api/v1/ws` 请求 / 响应 + 事件推送）、设备 Token 鉴权；配对（一次性配对码 → 设备 Token，信任列表与吊销）；多进程接管（`<data>/run/<id>.lock` PID 租约含 starttime 防复用、重启 reconcile 自动接管、`instance attach` 显式接管）
  - 待补：protobuf 远程协议、mDNS 自动发现、mTLS（当前自签证书 + Bearer / 设备 token）、Android 远控端
- **M3 自动化与生态**：Mod 依赖 / Auto Correction / WatchDog、AI、Plugin SDK、Proxy Group、Other Manager Adapters
  - 已完成（M1.5）：WatchDog 基础告警与自动重启策略
  - 已完成（M3）：实例诊断与自动修复（`doctor`）——EULA、堆内存下限、遗留 PID 租约、重复 Mod id；只读扫描 + L2 审计修复 + `diagnostics.fixed` 事件；C ABI 与远程端点同步提供
  - 待补：Mod 依赖解析 / 更新、在线 Auto Correction 规则、AI、插件 SDK、代理群组

模块全部保留，只排实现顺序。

---
