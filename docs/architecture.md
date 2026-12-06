# HMCSM（MSM-Rebuild）架构与模块说明

> 状态：架构定稿，暂不进入实现。  
> 范围：Windows / Linux 本地端，Android 远控端，WebUI，机器人；iOS / macOS 预留。  
> 目标：本文档作为后续设计、拆任务与实现的唯一架构基线。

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

## 5. Interface 层

### 5.1 Shared UI Core

- 设计系统与 Design Tokens、暗 / 亮主题、动效规范、图标集
- i18n、错误 / 空态 / 加载态、权限感知、断线重连提示
- 桌面通知、WebUI 通知中心、移动端适配
- 统一事件模型与状态同步策略

### 5.2 CLI

- 命令树、子命令、参数校验
- 输出格式（human / JSON / YAML）、稳定退出码
- Shell 补全、配置文件、非交互模式
- 目标选择（本地 / 远程）、令牌处理、脚本化

### 5.3 TUI（Text Line Interface）

- 全屏终端界面，与 CLI 分离
- 页面 / 面板布局、键位 / 鼠标、主题
- 实例列表 / 详情、控制台、日志搜索
- Job / 备份 / 性能面板、会话保持

### 5.4 Desktop GUI（Flutter）

- 应用壳 / 导航、实例仪表盘、控制台
- 文件编辑器、Mod 浏览器、世界 / 玩家
- 性能图表、Job / 备份、设置
- 首启向导、托盘 / 通知、深链
- Android 响应式、触控、后台连接适配

### 5.5 WebUI（React + TypeScript）

- 独立 Web 前端，由控制器内置 HTTP 服务托管
- 路由、登录流程、仪表盘、控制台
- 文件、Mod、世界、玩家、性能
- Job / 备份 / 设置 / 用户管理
- 通知中心、响应式 / PWA、WS 重连、主题 / i18n

### 5.6 Robot Reply

- 消息格式化（Markdown / 卡片）
- 命令解析、聊天用户映射、权限映射
- 限流、通知模板、交互按钮
- 多机器人 / 多群、状态探测
- 适配器接口（OneBot v11 / v12 / Webhook）

### 5.7 功能矩阵

| 能力 | CLI | TUI | GUI | WebUI | Android | Robot |
|---|---|---|---|---|---|---|
| 实例查看 / 状态 | ● | ● | ● | ● | ● | ● |
| 启停 / 重启 / 强杀 | ● | ● | ● | ● | ● | ◐ |
| 控制台查看 / 发送 | ● | ● | ● | ● | ◐ | ◐ |
| 日志查看 / 搜索 | ● | ● | ● | ● | ◐ | ◐ |
| 文件浏览 / 读取 | ● | ● | ● | ● | ◐ | ○ |
| 文件编辑 / 传输 | ● | ◐ | ● | ● | ● | ○ |
| Mod 搜索 / 安装 / 更新 | ◐ | ◐ | ● | ● | ◐ | ◐ |
| 世界 / 备份 / 恢复 | ● | ● | ● | ● | ◐ | ◐ |
| 玩家列表 / 操作 | ● | ● | ● | ● | ● | ● |
| 性能图表 | ◐ | ● | ● | ● | ● | ◐ |
| 配置编辑 | ● | ◐ | ● | ● | ◐ | ○ |
| Job 查看 / 取消 | ● | ● | ● | ● | ● | ● |
| 备份 / 定时任务 | ● | ● | ● | ● | ◐ | ◐ |
| 用户 / 令牌管理 | ● | ● | ● | ● | ○ | ○ |
| AI 对话 / 诊断 | ◐ | ◐ | ● | ● | ● | ● |
| 设置 | ● | ● | ● | ● | ● | ◐ |
| 其他管理器导入导出 | ● | ○ | ● | ● | ○ | ○ |
| 通知中心 | ○ | ○ | ● | ● | ● | ● |

● 完整　◐ 部分　○ 只读 / 无

---

## 6. Control 层

### 6.1 Local Direct（C ABI）

- ABI 版本与能力协商
- 不透明句柄 / 对象模型
- 功能组：instances / console / files / jobs / events / settings / ai
- 异步结果与 Future、事件回调注册
- 取消令牌、内存所有权规则
- 线程模型与亲和性
- 错误码映射、ABI 稳定性与弃用策略

### 6.2 Remote API

- 传输：WSS、TLS 1.3、protobuf 长度前缀帧、心跳、背压
- 证书管理：自签 / 导入 / 轮换
- 连接与会话管理、最大连接 / 消息限制
- 反向代理支持：X-Forwarded-*、路径前缀、可信代理
- 健康 / 就绪端点
- WebUI 静态资源托管
- 安全头、CORS、CSRF

### 6.3 Auth & Session

- 账号密码登录，Argon2id 哈希
- 短期会话 + 刷新令牌
- API 令牌（可撤销、可限权）
- 可选 mTLS 双向证书
- 首启管理员初始化，无默认密码
- 限流、锁定、退避
- IP 白名单
- 会话撤销、设备管理
- 审计钩子

### 6.4 Enrollment / Pairing

- 二维码：地址、端口、一次性令牌、证书指纹、过期时间
- 手动：地址 + 令牌 + 指纹确认
- mDNS：广播 `_hmcsm._tcp`，TXT 带控制器 ID、版本、指纹
- Trust Store：证书固定、吊销、重新配对
- 设备 / 会话列表与撤销
- 多控制器 Profile 预留

### 6.5 Adapters

- OneBot v11 / v12、NapCat、Webhook
- 入站消息解析、出站消息格式化
- 机器人状态探测
- 适配器身份与聊天身份提取
- 与 Risk & Approval Engine、Robot Access Control 集成

### 6.6 API 命名空间

`auth` / `instances` / `groups` / `console` / `files` / `downloads` / `mods` / `worlds` / `players` / `performance` / `jobs` / `events` / `settings` / `ai` / `backup` / `scheduler` / `notifications` / `other-managers` / `system`

每个命名空间定义 command / query / event 三类接口。

### 6.7 命令路由与错误

- 请求 ID / 关联 ID、方法分发、Schema 校验
- 权限钩子、幂等键、超时 / 取消
- 流式响应、错误分类、可重试标记
- 协议版本协商与兼容策略

---

## 7. Management 层

### 7.1 Process Supervisor

- 每实例 OS 身份、降权、Capabilities
- Windows 受限令牌 / AppContainer / Job Object
- PID + 启动时间 + 命令行指纹
- 孤儿进程、重启接管、信号映射、退出码语义、崩溃处理
- 拒绝降级时阻止启动；允许降级时显著标注风险

### 7.2 Path Guard

- 允许根目录、路径规范化
- openat2 / Landlock / ACL
- 符号链接 / Junction / zip-slip / TOCTOU 防护
- 长路径 / UNC / 大小写差异
- 配额与访问审计

### 7.3 Resource Governor

- CPU 配额 / 亲和、内存 / 交换、磁盘配额、IO 优先级、网络 QoS、进程数
- cgroups v2 / Job Object
- 默认软限制（只告警不强制），可按实例切换硬限制
- OOM 策略、超限监控、降级模式

### 7.4 Invocation Bus

- 模块注册表、能力声明、依赖图、生命周期
- 调用上下文：调用者、用户、实例、trace_id
- 策略缓存、超时 / 取消 / 熔断 / 限流 / 并发上限
- 循环检测、审计与用量、版本协商

### 7.5 Policy Engine

- ACL、配额、限流、风险钩子
- RBAC 预留
- 按实例 / 用户 / 渠道的策略覆盖

### 7.6 Port Allocator

- 端口范围、冲突检测、预留 / 释放
- 默认从 25565 起自动递增，创建时允许手改
- 可选 UPnP

### 7.7 Risk & Approval Engine

- 统一风险等级：L0 只读、L1 低、L2 中、L3 高、L4 严重
- 默认策略：L0 / L1 自动 + 审计；L2 按实例策略；L3 / L4 必须审批；L4 可要求双人审批
- 动作来源：自动修复、机器人命令、AI 工具调用、文件删除 / 写入、实例删除、备份恢复、核心切换、配置写入
- 审批单：动作、目标、风险、计划 / diff、回滚方案、发起人、审批人、过期时间
- 审批渠道：WebUI、桌面、机器人卡片、CLI
- 超时默认拒绝；执行幂等键；全程审计

---

## 8. Kernel 基础服务

### 8.1 Instance & Group Registry

**实例定义**：一个实例 = 一个目录 + 一个 `server.jar` + 运行时状态；内部世界 / Mod / 插件不做强 schema，动态发现；允许自定义启动命令。

- Instance Record：id、名称、根目录、jar、状态、Java、内存、端口、标签、自启、创建时间
- Runtime Binding：PID、启动时间、进程组 / Job Object、端口、最近退出码、崩溃次数
- Discovery / Adoption：扫描目录、定位 server.jar、识别核心 / 加载器 / 版本
- State Machine：created → provisioning → stopped → starting → running → stopping → stopped；含 crashed、updating、backing_up、quarantined
- Operation Locks：每实例操作锁、读写锁、Job 互斥
- Persistence：SQLite + 运行时状态文件 + PID 租约
- Reattach：校验 PID + 启动时间 + 命令行 + jar 哈希 + 端口；询问，默认接管；拒绝则终止
- Lifecycle Hooks：on_create / on_start / on_stop / on_crash / on_delete
- Deletion：默认软删除，标记 `deleted_at`、隐藏、释放运行时；小实例先自动备份，大实例只标记；回收站默认保留 7 天

**代理群组**：群组是一等实体，与单实例并列。

- Group Record：id、名称、代理类型（Velocity / BungeeCord）、代理实例、后端成员、端口、转发密钥、创建时间
- Group Member：实例 id、权重、默认服、回退服
- 组级权限、组级备份、组级通知

### 8.2 Job Center

- Job Model：id、类型、目标实例 / 群组、状态、进度 / 步骤、优先级、发起人、结果 / 错误、可取消、幂等键
- Queue & Scheduling：全局 / 每实例并发上限、优先级、DAG 依赖、公平调度
- Execution Engine：工作线程池、异步 IO、取消令牌、检查点续跑、原子提交、失败回滚
- Job Types：下载、Java 安装、新建、导入、依赖解析 / 安装、备份、恢复、更新、扫描、诊断、AI 任务
- Persistence & Recovery：重启后续跑、孤儿任务回收
- API & Events：提交 / 查询 / 取消 / 重试、进度事件、去重
- Policy & Quota、Retention

### 8.3 Event Bus

- Event Model：id、类型、来源、实例 / 群组、严重级别、时间戳、trace_id、payload、序号
- Categories：状态、控制台 / 日志、指标、Job 进度、通知、审计、安全敏感
- Transport：进程内发布订阅 + 本地回调 + 远程 WS 订阅
- Subscription：主题 / 通配过滤、按实例 / 级别过滤、从序号重放、断线续传
- Routing：普通事件旁路；敏感事件强制进入 Management
- Backpressure：有界队列、指标 / 日志聚合采样、慢消费者降级
- Ordering：每实例有序、全局尽力有序、序号去重
- Persistence：热环形缓冲 + 可选落盘重放窗口
- Security：发布前脱敏、按订阅者鉴权
- Delivery：日志类至多一次，关键事件至少一次

### 8.4 Identity / Auth / Session

- User Model：账号、显示名、Argon2id 哈希、状态、创建时间、最近登录、角色（预留）
- First Run：管理员初始化、无默认密码、headless 一次性 setup token
- Password Policy、Session、Refresh Token、API Token、mTLS
- Auth Flows：密码、令牌、mTLS、本机直连受信、机器人聊天用户映射
- Authorization：默认单管理员；RBAC 预留；路由 / 模块 / 实例级检查挂接点
- Brute-force Guard、Secrets、Audit、Recovery（本地 CLI 重置密码）

### 8.5 Logging / Audit / Tracing

- 结构化日志：时间、级别、模块、实例、trace / span、消息、结构化字段
- Sinks：stderr、轮转文件、SQLite / 追加文件、UI 实时流
- Rotation & Retention：按大小 / 时间切分、压缩、保留、磁盘上限
- Redaction：令牌、密码、密钥、IP / 身份按规则与 schema 脱敏，写入前执行
- Console Capture：MC stdout / stderr、ANSI 清理、编码识别、环形缓冲、多行堆栈
- Crash Dumps：崩溃栈、环境信息、最近日志片段
- Audit Record：操作者、动作、目标、结果、IP / 设备、trace、时间
- Sensitive Action Catalog：鉴权、权限、杀进程、文件删写、配置变更、自动修复、备份恢复、Mod 装卸、实例增删、令牌变更
- Tamper Evidence：追加写、可选哈希链、只读归档
- Tracing：trace / span 跨 C ABI、远程 API、Job、事件、模块调用传播
- Diagnostics Bundle：日志 + 脱敏配置 + 系统信息 + 最近错误

**保留策略**：审计永久保留（只归档压缩，不自动删）；普通日志 30 天；指标 7 天；超过全局磁盘上限时先清理最旧的非审计数据。

### 8.6 Storage Service

- Repository 抽象、SQLite WAL 引擎、SQLCipher 全库加密
- 密钥管理：OS 凭据库、轮换
- Schema & Migrations、事务管理、查询 / Repository 层
- 完整性检查、Vacuum / Checkpoint、数据库备份 / 恢复
- 可选外部数据库驱动（MySQL / PostgreSQL）
- 时序存储：追加文件 + rollup
- 日志存储：分段 + 索引
- 保留 / GC、导入 / 导出、崩溃恢复

### 8.7 Secrets & Certificate Manager

- OS 凭据库托管主密钥
- 敏感字段加密、令牌哈希存储
- TLS 证书生成 / 导入 / 轮换
- SMTP、S3、CurseForge API Key、机器人令牌等凭据
- 内存清零、日志脱敏

### 8.8 Shared Artifact Cache

- 仅共享 Java 运行时与 Libraries；Mod 与服务端核心按实例独立
- 目录：`cache/java/`、`cache/libraries/`、`cache/downloads/`
- Cache Index：哈希、来源、版本、大小、最近使用、引用实例
- Refcount + LRU GC、Single-flight、完整性校验、离线模式、容量上限

### 8.9 Backup Manager

- Scope：世界、配置、Mod / 插件、整个实例、数据库、程序设置
- Types：全量、增量、差异；更新 / 导入 / 自动修复前自动快照
- 动态分级：按实例大小 + 目标盘剩余空间 + 压缩预估选择全量 / 排除缓存 / 仅关键文件
- 一致性：save-off → save-all → 静默期 → 打包
- 存储：本地目录、NAS / 挂载盘、S3 兼容对象存储
- 加密、校验和、分块去重、清单（manifest）、保留策略
- 恢复：校验、dry-run、冲突处理、恢复到新路径、回滚
- 完整性定期校验、损坏检测、修复

### 8.10 Scheduler

- 触发器：cron、固定间隔、一次性；时区与夏令时
- 任务类型：启停 / 重启、备份、执行命令、更新检查、清理、自定义 Job
- 错过执行策略：跳过 / 补跑一次 / 全部补跑
- 重叠策略：跳过 / 排队 / 终止上一次
- 持久化、启停、下次运行时间、历史
- 维护窗口、静音时段、依赖实例状态、失败通知

### 8.11 Notification Center

- 渠道：桌面 / WebUI、机器人、Webhook、邮件
- 事件订阅：崩溃、启停、备份结果、Job 失败、磁盘不足、鉴权失败、更新可用、看门狗重启、自动修复
- 路由：级别 / 实例 / 渠道、静音时段、去重节流、升级策略
- 模板：i18n、Markdown / 卡片按渠道渲染
- 投递：重试 / 退避、死信、历史、测试发送
- 交互动作：机器人按钮批准 / 重试 / 停止，接 Risk & Approval Engine
- 隐私：脱敏、禁止密钥外发

### 8.12 Trash & GC

- 软删除标记、隐藏、运行时释放
- 回收站保留 7 天（可配置）
- 小实例删除前自动备份；超过容量阈值只标记
- 到期物理删除、磁盘配额清理、审计

### 8.13 Plugin Host

- 所有插件 / 扩展运行在独立进程，通过 IPC 通信
- Manifest：id、版本、API 版本、能力、权限、入口、依赖、签名
- 扩展类型：内核模块、下载源、管理器适配器、通知渠道、AI 工具、UI 扩展、主题
- 能力 / 权限声明、用户授权、风险等级
- 生命周期：安装、启用、禁用、更新、卸载、加载 / 卸载
- 沙箱、资源配额、崩溃隔离
- 签名校验、本地安装、后续市场
- SDK：稳定 C ABI、protobuf、C++ / Rust
- 事件订阅、命令注册、UI 插槽、AI 工具注册
- API 版本 / 弃用 / 兼容性

### 8.14 Update Checker

- 仅检查提示，不自动下载
- 手动触发检查；请求携带当前版本号
- Release Feed / 签名 manifest、稳定 / 测试通道
- 语义化版本比较、签名 / 校验和验证
- 桌面 / WebUI / 机器人提示，展示变更说明与下载链接
- 隐私：不上报设备信息；离线不报错
- 协议 / ABI 版本不匹配提示

### 8.15 Robot Access Control（QQ 权限体系）

- Adapter Identity：机器人账号、OneBot 连接状态、平台能力
- Chat Identity：QQ 用户、群号、群角色、昵称
- Binding：可选 QQ 用户 ↔ HMCSM 账号绑定、验证码、解绑
- Permission Profiles：按用户 / 群配置；命令白名单、实例范围、默认拒绝
- Policy Resolution：用户 > 群 > 全局，支持继承
- Command Catalog：机器人命令 → API 映射，标注风险等级
- Confirmation Flow：交互按钮确认，接 Risk & Approval Engine
- Rate Limit / Quota：按用户 / 群冷却、频率限制、防刷屏
- Blocklist / Allowlist：用户、群、命令
- Notification Subscriptions：按群 / 用户订阅事件
- Audit：谁在哪个群通过什么命令做了什么
- 初始管理员：预配置 QQ 白名单、一次性绑定码、群主自动管理员，组合可配置

---

## 9. Execution 层

### 9.1 Download Manager

- Source Adapter 契约：`capabilities` / `search` / `versions` / `resolve` / `downloadUrl` / `checksums` / `license` / `health`
- 适配器：Adoptium、Mojang、PaperMC、Fabric、Forge、NeoForge、Modrinth、CurseForge、Generic URL / 镜像
- Metadata Cache：版本清单、ETag / Last-Modified、TTL、离线快照
- Version Resolver：MC 版本 × 加载器 × Mod 约束、稳定 / 测试通道、Java 要求、依赖图、lockfile
- Search & Filter：关键词、加载器、游戏版本、分类、排序、分页
- Link Acquisition：URL 解析、重定向、签名 URL、API Key、镜像优先级、健康检查、失败回退、缓存兜底
- Download Engine：队列、按主机并发、限速、Range 续传、重试 / 退避、原子写入、Single-flight、去重、优先级、暂停 / 取消、代理
- 默认并发 + 全局带宽上限；支持按源覆盖与手动限速
- Integrity Verifier：SHA1 / SHA256 / MD5、签名、jar / zip 结构校验、Mod 指纹、损坏隔离
- Packer：服务端 / 客户端 / 两者可选；zip / CurseForge manifest / Modrinth mrpack；side 判定、依赖闭包、包含 / 排除、覆盖文件、元数据、可复现哈希、签名
- 集成：Shared Artifact Cache、Job Center、Event Bus、Settings

### 9.2 Server Manager

**Server Control**

- Lifecycle State Machine、Operation Queue
- Start / Stop / Restart / Kill Executor
- Console I/O、RCON Client
- Signal & Exit Handler、Graceful Shutdown Coordinator
- Attach / Detach、PID Lease

**Server Information Processing**

- Status Query Adapter（Server List Ping / Query）
- Log Tail Collector、Log Event Parser
- Crash Signature Extractor
- TPS / MSPT Estimator
- Core / Version Detector
- Runtime Snapshot Builder、Info Normalizer & Cache

**Server Configuration File Management**

- Config Schema Registry
- server.properties Editor
- whitelist / ops / bans Manager
- EULA Manager
- Plugin / Mod Config Editor（YAML / JSON / TOML / HOCON）
- Validation Engine、Diff & Preview、Migration
- Restart-Required Marker、File Lock & Atomic Write

**Process Construction**

- Launch Command Builder（jar 或自定义脚本）
- Java Runtime Selector、JVM Args Presets、Memory Calculator
- Port Assignment、Environment Sanitizer、Working Directory Resolver
- Identity Binding、Resource Limit Binding
- EULA & Preflight Checks、Command Preview & Validation

**Command Tools**

- MC Instruction Set Registry（版本感知）
- Console / RCON Dispatcher、Response Matcher
- Completion Provider、Fuzzy & Correction
- Safety Guard、Macro / Alias Engine
- Scheduled Command Adapter、History & Audit

**Server Creation**

- Creation Workflow、Core / Loader / Version Selection
- Java Requirement Resolver、Resource Defaults
- Mod / Plugin Preset Selection
- Dependency Resolver、Download Plan Builder
- Preflight Checks、Provisioning Executor、Rollback on Failure
- Template / Preset Registry

**Package Import**

- Package Type Detector、Kernel Recognizer
- Manifest Parser（CurseForge / Modrinth / 自定义）
- Import Planner、Dependency Matching / Completion
- Conflict Resolution、Other Manager Adapter Invocation
- Dry-Run / Preview、Import Executor、Rollback & Validation

**Player**

- Online Query、Player Registry
- Whitelist / OP / Ban Managers
- Player Actions、Session / Playtime Tracking
- Player Detail Aggregator、Privacy Guard、Action Audit

**World**

- World Discovery、level.dat NBT Parser、Region Inspector
- World Settings、World Actions
- Hot Backup Coordinator、Backup / Restore Integration
- Validation / Repair、Metadata Cache

**Mods**

- Mod / Plugin Detector、Jar Metadata Parser
- Compatibility Checker、Side Detection
- Installed List Builder、Remote Search Adapter（Modrinth / CurseForge）
- Update Checker、Dependency Resolver Integration
- Conflict Detector / Resolver、Lifecycle Actions
- Fingerprint / Verifier、Modpack Export / Import

**WatchDog**

- Heartbeat Monitor、Console Silence Monitor
- TPS / MSPT Threshold Monitor、Crash Loop Detector
- Restart Policy、Safe Mode Trigger、Last-Known-Good Selector
- Maintenance Mode、Notification Hook、Restart Executor

**Auto Correction**

- Rule Registry、Detectors（进程 / 启动 / 配置 / 依赖）
- Diagnosis Engine、Fix Planner、Approval Gate
- Fix Executor、Verification、Safe Mode / Quarantine
- Audit & Notification
- 规则目录：EULA、属性、端口、Java、缺失 / 错误 / 客户端 Mod、重复、冲突
- 默认低风险自动执行，高风险走 Risk & Approval Engine

### 9.3 Settings Editor

- Schema Registry：全局 / 实例 / 模块 / UI
- Layered Resolution：默认 → 全局 → 实例 → 运行时覆盖
- Validation、Form Metadata、Import / Export / Reset
- Migration、Secrets Masking、Change Events & Audit
- User Preferences 与系统设置分离、Feature Flags

### 9.4 Performance Monitor

- Collector Registry、System / Process / MC / JVM Collector
- Metric Registry、Sampling & Rollup
- Time-Series Store、Query API
- Alert Rule Engine、Crash Snapshot、Export
- Self-Monitoring（控制器自身 CPU / 内存、队列延迟、DB 大小）

### 9.5 File Service

- Path Model、Path Guard Integration
- Streaming Read / Write、Locking
- Format / Encoding Detection、Editor Metadata
- Diff / Snapshot / History
- Archive：zip / tar / gz 浏览、解压、打包、zip-slip 防护
- Transfer：分块上传下载、续传、校验和、进度
- Search & Batch、File Watching
- Risk & Audit：删除 / 覆盖按风险等级审批与审计

### 9.6 AI Integration

- Model Router：轻量版接外部 Ollama / OpenAI 兼容；完整版分内置模型版与下载模型版
- 云端默认关闭，用户显式开启；发送前强制脱敏
- Tool Registry：每个能力映射为带类型的工具
- Tool Permission / Approval Levels
- Intent Instruction Set、AI Command Completion
- Context Builder：实例、配置、日志、Mod、历史
- Token Budget / Truncation、Privacy Filter、Safety Guardrails
- Dry-Run / Simulation、Audit / Trace、Prompt Templates
- 模型缓存 / 下载（下载模型版）

### 9.7 Other Manager Adapters

- Adapter Contract：能力发现、导入、导出、控制
- MCSManager、Pterodactyl / Pelican、AMP、Generic Package
- Field Mapping：路径、端口、Java、内存、启动命令、用户
- Import Pipeline：发现 → 预览 → 映射 → dry-run → 执行 → 校验 → 回滚
- Export Pipeline、Conflict / Dedup、Credentials
- Bidirectional API：对外暴露 HMCSM API
- Compatibility Matrix

### 9.8 Proxy / Network Manager

- Group Registry 与拓扑
- Proxy Provisioning：Velocity / BungeeCord 版本、插件、初始配置
- Config Generation：velocity.toml、server list、forwarding secret、online-mode、MOTD
- Backend Registration、Startup Orchestration
- Player Routing、Cross-server Commands
- Forwarding Security：modern forwarding、BungeeGuard、防火墙
- Network Monitoring、Updates & Backup、UI Topology

---

## 10. 核心数据模型

| 实体 | 关键字段 |
|---|---|
| instances | id、name、root、jar、state、java、memory、ports、tags、autostart、deleted_at、created_at |
| instance_runtime | instance_id、pid、start_time、process_group、ports、last_exit_code、crash_count |
| network_groups | id、name、proxy_type、proxy_instance_id、forwarding_secret、created_at |
| group_members | group_id、instance_id、weight、default_server、fallback_server |
| jobs | id、type、target、state、progress、steps、priority、creator、result、error、idempotency_key |
| job_steps | job_id、seq、name、state、started_at、finished_at、error |
| events | id、type、source、instance_id、severity、payload、trace_id、seq、created_at |
| audit_log | id、actor、action、target、result、ip、device、trace_id、created_at、hash_chain |
| metrics | instance_id、name、value、unit、tags、timestamp |
| users | id、username、display_name、password_hash、status、created_at、last_login |
| sessions | id、user_id、device、ip、created_at、last_seen、expires_at、revoked |
| api_tokens | id、name、user_id、scopes、token_hash、expires_at、last_used、revoked |
| mtls_certs | id、subject、serial、fingerprint、user_id、status、expires_at |
| backups | id、instance_id、scope、type、tier、format、encryption、checksum、destination、created_at |
| backup_files | backup_id、path、hash、size |
| mods | instance_id、name、version、loader、side、dependencies、file_hash、source、enabled |
| plugins | instance_id、name、version、loader、file_hash、enabled |
| worlds | instance_id、name、dimension、path、seed、size、last_backup_at |
| files | instance_id、path、type、size、mtime、hash、encoding、locked |
| ports | port、protocol、instance_id、state、reserved |
| schedules | id、name、trigger、task_type、payload、enabled、next_run_at |
| notifications | id、channel、type、payload、state、created_at |
| notification_channels | id、type、config_encrypted、enabled |
| approvals | id、action、target、risk_level、plan、diff、requester、approver、expires_at、state |
| settings | scope、key、value、updated_at |
| secrets_meta | key、provider、created_at、rotated_at |
| extensions | id、version、api_version、permissions、entry、signature、state |
| extension_permissions | extension_id、capability、granted |
| privacy_inventory | data_type、location、retention、encryption、redaction |
| update_state | current_version、latest_version、channel、checked_at |

---

## 11. 协议与接口

### 11.1 C ABI

- 稳定 C 函数表，不透明句柄
- 版本号 + 能力协商
- 同步调用 + 异步结果 / Future
- 事件回调注册与生命周期
- 取消令牌、内存所有权规则
- 线程模型与亲和性
- 错误码与消息键分离

### 11.2 远程协议

- WebSocket over TLS 1.3
- protobuf 长度前缀帧
- 命令 / 查询 / 事件三类消息
- 请求 ID / 关联 ID、幂等键
- 流式响应、背压、心跳
- 断线重连、事件从序号续传
- 协议版本协商与弃用策略
- 文件分块上传 / 下载、续传、校验和

### 11.3 事件

- 普通事件：Event Bus 直接推送
- 敏感事件：强制经过 Management 策略与审计
- 事件分类：状态、日志、指标、Job、通知、审计、安全
- 投递语义：日志类至多一次；关键事件至少一次

### 11.4 配对

- 二维码 / 手动 / mDNS 三种方式
- 一次性令牌 + 证书指纹 + 过期时间
- Trust Store 固定证书
- 设备 / 会话撤销

---

## 12. 存储与加密

- 默认 SQLite WAL + SQLCipher 全库加密
- 指标 / 日志走追加式分段文件，按 1s / 10s / 1m / 1h rollup
- 可选外部 MySQL / PostgreSQL，通过 Repository 抽象切换
- 主密钥存 OS 凭据库；敏感字段字段级加密；令牌只存哈希
- 备份加密、校验和、manifest
- 保留策略：审计永久（归档压缩）、日志 30 天、指标 7 天、全局容量上限
- 完全离线可运行，不依赖任何外部服务

---

## 13. 安全与隐私

- **默认暴露面**：仅监听 127.0.0.1；远程需显式开启并配 TLS；支持反向代理 / 隧道
- **认证**：密码 + 会话、API 令牌、可选 mTLS；Argon2id；限流 / 锁定 / 审计
- **数据分级**：身份、凭据、令牌、玩家 IP / UUID、聊天 / 日志、配置、世界、指标、备份、AI 对话
- **脱敏**：日志、通知、AI 上下文、诊断包写入前脱敏
- **路径安全**：Path Guard、Landlock / openat2 / ACL、zip-slip / 符号链接防护
- **插件安全**：独立进程、能力声明、用户授权、签名校验、资源配额、崩溃隔离
- **机器人安全**：只信任适配器提供的已认证身份，防伪造；消息转义；回复不含密钥
- **AI 隐私**：本地优先；云端默认关闭，显式开启；发送前脱敏；无遥测
- **供应链**：下载签名 / 校验和、依赖扫描、SBOM
- **审计**：敏感操作全程记录，追加写，可选哈希链
- **更新检查**：手动触发，携带当前版本号；不上报设备信息

---

## 14. 运行与部署

### 14.1 平台

- Windows 10/11：本地 GUI + TUI + CLI + 内核，安装器 + 便携包
- Linux：本地 GUI + TUI + CLI + headless，安装包 + 便携 tar
- Android：远控 GUI，APK，功能对齐桌面（含文件编辑 / 传输）
- iOS / macOS：预留，复用 Flutter
- 多控制器：v1 单控制器，协议与 UI 预留

### 14.2 单程序形态

- GUI / CLI / TUI 与内核同进程，通过 C ABI 链接
- 远程端独立进程，通过 WSS + TLS + protobuf
- 插件独立进程，通过 IPC
- 控制器内置 HTTP 服务托管 WebUI

### 14.3 生命周期

- 首启向导：管理员、数据目录、端口、TLS
- systemd / Windows 服务、开机自启
- 升级迁移、回滚、卸载清理
- 诊断包、健康 / 就绪端点
- 更新检查：手动 + 版本号查询，只提示不下载

---

## 15. 非功能要求

- **性能**：Management 热路径只做缓存策略判断；审计 / 用量异步；下载 / 指标 / 日志全部流式；GUI 不阻塞主线程
- **可靠性**：Job 持久化与续跑；控制器重启可接管运行中的 MC 进程；配置原子写；备份校验
- **可观测性**：结构化日志、trace_id、指标、审计、诊断包
- **安全**：最小权限、默认最小暴露、字段加密、插件隔离、审计
- **可维护性**：模块边界清晰、协议版本化、C ABI 稳定
- **可测试性**：单元、集成、进程生命周期、故障注入、协议兼容测试
- **国际化**：UI 与机器人文案支持多语言（v1 建议中英）

---

## 16. 建议实现路线（本文档不进入实现）

- **M0 骨架**：C++ 内核 + C ABI + SQLite + 单实例生命周期 + CLI / 日志 / 事件 + 最小 Flutter / React
- **M1 单机可用**：Download / Server Creation / 启停 / 控制台 / 配置 / 文件 / 备份 + 权限 / 审批
- **M2 多实例与远程**：Instance & Group Registry、Job Center、WSS / TLS / 配对、Android / WebUI、Performance Monitor
- **M3 自动化与生态**：Mod 依赖 / Auto Correction / WatchDog、AI、Plugin SDK、Proxy Group、Other Manager Adapters

模块全部保留，只排实现顺序。

---

## 17. 待定项

- C ABI 具体函数表与 protobuf schema
- 插件 IPC 协议、沙箱能力边界、签名与分发细节
- 代理群组的 UI 拓扑与组级操作粒度
- AI 模型规格、量化版本、下载源与镜像
- 多控制器聚合的协议与 UI
- RBAC 细粒度权限点
- iOS / macOS 适配细节
- 程序自动更新（v1 不做）
- 数据导出 / 删除的具体格式与流程
- 各平台安装器与签名流程

---

## 18. 术语

- **Instance**：一个 Minecraft 服务端实例，一个目录 + 一个 `server.jar` + 运行时状态
- **Group**：一个代理网络群组，包含一个 Velocity / BungeeCord 代理和若干后端实例
- **Job**：一个可追踪、可取消、可恢复的长任务
- **Event**：状态 / 日志 / 指标 / 通知等单向消息
- **Management**：调用总线、策略与资源管控层
- **Execution**：业务能力模块
- **Plugin / Extension**：运行在独立进程中的第三方扩展
- **Risk & Approval**：统一风险分级与审批引擎
