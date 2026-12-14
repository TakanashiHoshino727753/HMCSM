# HMCSM（MSM-Rebuild）

HMCSM 是一套面向 Minecraft Java 版服务端的多端管理器：本机单程序直接控制，同时支持桌面远控端、Android 远控端、WebUI 与机器人接入。

## 功能介绍

- **实例管理**：创建、导入、启停、重启、强杀、控制台 / RCON、实例接管
- **服务端覆盖**：原版、Paper / Purpur / Spigot、Fabric、Forge、NeoForge
- **下载与依赖**：Java 运行时、服务端核心、Mod、插件、整合包；多源、镜像与备用源
- **配置与文件**：server.properties、白名单 / OP / 封禁、文本编辑、压缩包、快照与回滚
- **世界与备份**：世界管理、热备份、全量 / 增量 / 差异、按容量动态分级、本地 / NAS / S3
- **监控与修复**：TPS / MSPT、CPU / 内存 / 磁盘 / 网络、WatchDog、Auto Correction
- **多端接入**：CLI、TUI、Flutter 桌面 GUI、React WebUI、Android 远控、QQ 机器人
- **远程与安全**：WebSocket over TLS 1.3 + protobuf、账号会话 / API 令牌 / 可选 mTLS、二维码 / 手动 / mDNS 配对
- **隐私优先**：本地优先、SQLCipher、字段级加密、日志脱敏、无遥测、云端 AI 默认关闭
- **扩展能力**：独立进程插件 SDK、其他管理器适配（MCSManager / Pterodactyl / AMP）、Velocity / BungeeCord 群组

## 目前进行程度

- **架构阶段**：已定稿
- **代码实现**：M0 骨架、M1 单机核心、M1.5（Mod/插件、性能监控、WatchDog）、M2（WSS/TLS、配对与设备管理、多进程接管）已完成；M3 自动化进行中（已交付诊断与自动修复 doctor）；玩家管理（白名单 / OP / 封禁 / 封禁 IP / usercache）已完成
- **已完成**
  - C++20 内核：实例注册表、状态机、SQLite WAL 持久化、结构化日志、进程内事件总线（带事件热回放）
  - 进程监督：启动、优雅停止、强杀、退出码回收、崩溃识别、控制台输出捕获与 stdin 写入
  - 稳定 C ABI v1：实例增删查改、启停、重启、状态、日志、控制台发送、事件订阅与错误码
  - CLI：实例管理、前台控制台、日志、Job、下载、配置、文件、备份、Mod、性能、WatchDog、远程 API
  - Job Center：工作线程池、全局 / 每实例并发限制、进度、取消、幂等键、SQLite 持久化与重启恢复
  - Download Manager：HTTP / HTTPS、重定向、重试、进度、原子写入、SHA-256 校验、共享下载缓存
  - 源适配器：PaperMC Fill v3（服务端构建选择与 SHA-256）与 Adoptium（Java 运行时解析）；`create-from-source` 可直接下载 Paper 服务端并注册实例
  - Java Manager：Adoptium 运行时安装、下载校验、tar.gz 安全解压（拒绝路径逃逸与链接文件）、启动验证与本地持久化；从源创建实例时自动匹配已安装 Java
  - Settings Editor：`server.properties` 读取 / 更新，保留注释并原子写入
  - File Service：Path Guard 约束下的目录浏览、读取、写入、删除
  - Backup Manager：本地全量快照、一致性命令（save-off / save-all / save-on）、ZIP 打包、JSON 清单与列表
  - Mod / 插件管理：扫描 `mods/` 与 `plugins/`、读取 JAR 内 Fabric / Quilt / Forge / NeoForge / Bukkit / Paper 元数据、URL 安装、启用 / 停用（`.disabled`）、删除、SHA-256 与 JAR 结构安全校验
  - Performance Monitor：周期采集进程 CPU / RSS / 线程 / FD / 运行时长、系统负载 / 内存 / 磁盘，解析控制台 TPS / MSPT 与过载信息，保留内存环形历史并提供查询
  - WatchDog：崩溃循环检测、低 TPS 告警、控制台静默告警、窗口内自动重启上限与配置持久化（默认只告警、不自动重启）
  - 远程 API（M2）：本机 HTTP JSON API 与可选 TLS（自签 ECDSA P-256 证书，`serve --tls`）、WSS 端口复用（`/api/v1/ws`，请求 / 响应 + 事件主动推送）、Bearer Token 与设备 Token 鉴权、事件回放、WebUI 静态托管、`serve` 常驻控制进程与 `api` 远程客户端；默认仅监听 127.0.0.1
  - 配对与设备管理（M2）：一次性配对码（默认 600s，去歧义字符集）兑换设备 Token（仅展示一次、SHA-256 哈希存储）、设备信任列表与吊销；CLI `pair create/exchange/devices/revoke`，WSS 客户端可用设备 Token 连接
  - 多进程接管（M2）：`<data>/run/<id>.lock` PID 租约（含 `/proc` starttime 防 PID 复用）、控制器重启后 `reconcile` 自动接管存活实例、`instance attach` / C ABI 显式接管上一控制器留下的运行中实例
  - 诊断与自动修复（M3）：`hmcsm doctor ID [--fix] [--rule RULE]` 本地扫描并修复常见问题——未接受 EULA、堆内存低于下限、遗留 PID 租约、重复 Mod id（保留最新版本）；扫描只读，修复经 L2 审计并发布 `diagnostics.fixed` 事件；C ABI 与远程 `/api/v1/instances/{id}/doctor[/fix]` 同步提供
  - 玩家管理：读写实例根目录下的 `whitelist.json` / `ops.json` / `banned-players.json` / `banned-ips.json`（`usercache.json` 只读），Path Guard 防路径逃逸、原子写入；CLI `player whitelist|ops|bans|ipbans|cache`、C ABI 与远程 `/api/v1/instances/{id}/players` 同步提供；写入经 L2 审计（`level` 校验 0–4，`expires` 默认 `forever`，时间戳兼容 Minecraft 格式）
  - 最小 Management：L0-L2 自动执行并审计，L3 / L4 在审批链完成前直接拒绝（`device.revoke`、`instance.attach`、`diagnostics.fix`、`player.*` 为 L2）
  - WebUI：React + TypeScript + Vite 工程骨架，可构建、可预览
  - 测试：63 个单元 / 集成测试，覆盖真实进程启停、崩溃识别、stdin 控制台、下载校验、配置 / 文件 / 备份、Job 恢复、Java 安全解压、Mod 解析与安装、性能采样、WatchDog 决策、远程 API 鉴权与实例流程、TLS 握手、WSS 升级 / 帧 / 事件推送、配对生命周期、进程接管与租约校验、诊断扫描与自动修复、玩家管理白名单 / OP / 封禁 / IP 封禁读写与校验
- **尚未开始 / 待补**
  - protobuf 远程协议、mDNS 自动发现、mTLS（当前为自签证书 + Bearer / 设备 token，首次连接需核验证书指纹）
  - Flutter 桌面 / Android GUI（当前环境未提供 Flutter SDK）
  - Mod 依赖解析 / 更新检查（Modrinth / CurseForge）、在线 Auto Correction 规则、世界管理、AI、插件 SDK、代理群组
  - 审批 UI、增量 / 差异备份、S3 / NAS 存储、下载 Range 续传与 ZIP64

> M1 / M1.5 的备份为 ZIP32 本地全量快照（单包上限 4 GiB）；运行中实例的备份要求该实例由当前内核进程托管。Java 运行时安装当前处理 Adoptium tar.gz（Linux / macOS），Windows zip 尚未接入。CLI 的 `instance start` 仍是前台运行模式；远程控制请使用 `hmcsm serve` 常驻进程配合 `hmcsm api`。`serve --tls` 提供 TLS/WSS，但证书为自签，跨机首次连接请核验 `<data>/certs/server.crt` 的 SHA-256 指纹；在完成 mTLS / 证书轮换前，请勿直接暴露到公网。

已确定的关键决策：

- C++20 首发，Rust 后续以同一 C ABI 与 protobuf 协议替换
- 本地单程序：GUI / CLI / TUI 与内核同进程，通过 C ABI 直连
- GUI 用 Flutter；WebUI 用 React + TypeScript，由控制器托管
- 远程统一 WebSocket over TLS 1.3 + protobuf
- 本地 SQLite WAL + SQLCipher，可完全离线运行
- **普通操作直接执行，敏感操作经 Management**
- 插件 / 扩展全部运行在独立进程，通过 IPC 通信
- 代理群组作为一等实体；实例内部内容照单全收、动态发现
- 程序更新只检查提示，不自动下载

## 构建与运行

```bash
# 构建内核、C ABI、CLI 与测试
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# 运行测试
ctest --test-dir build --output-on-failure

# CLI 示例
./build/hmcsm --data-dir ~/.hmcsm version
./build/hmcsm --data-dir ~/.hmcsm instance create \
  --name paper-main --root ~/servers/paper-main --jar server.jar --memory 4096
./build/hmcsm --data-dir ~/.hmcsm java install --major 21 --wait
./build/hmcsm --data-dir ~/.hmcsm java list
./build/hmcsm --data-dir ~/.hmcsm instance create-from-source \
  --name paper-auto --root ~/servers/paper-auto \
  --source paper --mc-version 1.21.4 --memory 4096 --wait
./build/hmcsm --data-dir ~/.hmcsm instance list
./build/hmcsm --data-dir ~/.hmcsm instance start <instance-id>
./build/hmcsm --data-dir ~/.hmcsm instance send <instance-id> say hello
./build/hmcsm --data-dir ~/.hmcsm config set <instance-id> motd "Hello HMCSM"
./build/hmcsm --data-dir ~/.hmcsm file list <instance-id>
./build/hmcsm --data-dir ~/.hmcsm backup create <instance-id> --wait
./build/hmcsm --data-dir ~/.hmcsm backup list <instance-id>
./build/hmcsm --data-dir ~/.hmcsm download \
  --url https://example.com/server.jar --dest ./server.jar --sha256 <hex> --wait
./build/hmcsm --data-dir ~/.hmcsm job list

# Mod / 插件、性能与 WatchDog
./build/hmcsm --data-dir ~/.hmcsm mod list <instance-id>
./build/hmcsm --data-dir ~/.hmcsm mod install <instance-id> \
  --url https://example.com/plugin.jar --filename plugin.jar --kind plugin --wait
./build/hmcsm --data-dir ~/.hmcsm mod disable <instance-id> plugin.jar
./build/hmcsm --data-dir ~/.hmcsm perf show <instance-id>
./build/hmcsm --data-dir ~/.hmcsm perf system
./build/hmcsm --data-dir ~/.hmcsm watchdog status
./build/hmcsm --data-dir ~/.hmcsm watchdog set \
  --body '{"auto_restart_on_crash":true,"max_restarts":3}'

# M2：常驻控制进程 + 远程 API + TLS/WSS + 配对 + 多进程接管
./build/hmcsm --data-dir ~/.hmcsm serve --listen 127.0.0.1:8765 \
  --webui ./webui/dist
./build/hmcsm api GET /api/v1/health \
  --remote http://127.0.0.1:8765 --token <token>
./build/hmcsm api GET /api/v1/instances \
  --remote http://127.0.0.1:8765 --token <token>
./build/hmcsm api POST /api/v1/instances/<instance-id>/start \
  --remote http://127.0.0.1:8765 --token <token> --body '{}'

# TLS + WSS：首次启动自动生成自签 ECDSA 证书（<data>/certs/，权限 0600）
./build/hmcsm --data-dir ~/.hmcsm serve --tls --listen 0.0.0.0:8765 --token <token>
# WSS 端点：wss://<host>:8765/api/v1/ws?token=<token>
#   连接后服务端先发 {"type":"hello","version":...}
#   客户端发掩码文本帧 {"id":"1","method":"GET","path":"/api/v1/health","body":""}
#   服务端回 {"id":"1","status":200,"body":...}；事件以 {"type":"event","event":...} 推送

# 配对：生成配对码 → 客户端兑换得到一次性设备 token → 用设备 token 连 WSS
./build/hmcsm --data-dir ~/.hmcsm pair create --name phone --qr
./build/hmcsm --data-dir ~/.hmcsm pair exchange <CODE> --name phone
./build/hmcsm --data-dir ~/.hmcsm pair devices
./build/hmcsm --data-dir ~/.hmcsm pair revoke <DEVICE_ID>

# 多进程接管：接管上一控制器留下的运行中实例（需存在 <data>/run/<id>.lock 租约）
./build/hmcsm --data-dir ~/.hmcsm instance attach <instance-id>

# M3：诊断与自动修复（doctor）
./build/hmcsm --data-dir ~/.hmcsm doctor <instance-id>            # 只读扫描
./build/hmcsm --data-dir ~/.hmcsm doctor <instance-id> --fix      # 修复全部可修复项
./build/hmcsm --data-dir ~/.hmcsm doctor <instance-id> --fix --rule eula_not_accepted

# WebUI 骨架
cd webui && npm install && npm run build
```

### 远程 API 主要端点（M2）

`serve` 首次启动会在数据目录生成 `remote.json`（权限 0600）保存监听地址与随机令牌，也可用 `--token` 指定。
除 `/api/v1/health` 与静态资源外，所有请求都需要 `Authorization: Bearer <token>` 或 `X-API-Token`。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/health` | 健康检查（无需鉴权） |
| GET/POST | `/api/v1/instances` | 实例列表 / 创建 |
| GET/DELETE | `/api/v1/instances/{id}` | 实例详情 / 删除 |
| POST | `/api/v1/instances/{id}/start\|stop\|restart` | 启停 / 重启（stop 支持 `{"force":true}`） |
| POST | `/api/v1/instances/{id}/console` | 发送控制台命令 `{"line":"..."}` |
| GET | `/api/v1/instances/{id}/logs?lines=200` | 控制台日志 |
| GET/POST | `/api/v1/instances/{id}/properties` | `server.properties` 读取 / 更新 |
| GET/POST | `/api/v1/instances/{id}/mods` | Mod / 插件列表 / 安装 |
| DELETE | `/api/v1/instances/{id}/mods/{file}` | 删除 Mod / 插件 |
| POST | `/api/v1/instances/{id}/mods/{file}/toggle` | 启用 / 停用 `{"enabled":true}` |
| GET | `/api/v1/instances/{id}/metrics` | 最新性能指标 |
| GET | `/api/v1/instances/{id}/metrics/history?limit=120` | 指标历史 |
| GET | `/api/v1/system/metrics` | 系统与实例汇总指标 |
| GET/PUT | `/api/v1/watchdog` | WatchDog 状态 / 配置更新 |
| GET | `/api/v1/jobs`、`/api/v1/jobs/{id}` | Job 列表 / 详情 |
| POST | `/api/v1/jobs/{id}/cancel` | 取消 Job |
| GET | `/api/v1/events?since=<seq>&limit=100` | 事件热回放 |
| GET | `/api/v1/instances/{id}/doctor` | 诊断扫描（发现列表） |
| POST | `/api/v1/instances/{id}/doctor/fix` | 自动修复（`{"rule":...}` 可空表示全部） |
| GET | `/api/v1/instances/{id}/players` | 玩家管理汇总（白名单 / OP / 封禁 / 封禁 IP / usercache） |
| GET | `/api/v1/instances/{id}/players/{category}` | 单类玩家列表（`whitelist`\|`ops`\|`banned_players`\|`banned_ips`\|`usercache`） |
| POST/PUT | `/api/v1/instances/{id}/players` | 玩家写入（`{"action":...}`，L2 审计） |
| GET | `/api/v1/ws?token=<token>` | WSS 升级：文本帧 RPC（`{id,method,path,body}` → `{id,status,body}`）+ 事件主动推送；支持 Bearer / 设备 Token |

> HTTP JSON 与 WSS 共享同一端口；`serve --tls` 可开启 TLS（自签证书，首次连接请核验指纹）。鉴权除 Bearer / `X-API-Token` 外，WSS 也接受配对得到的设备 Token。protobuf、mDNS 与 mTLS 仍在后续实现。

## 仓库目录

| 路径 | 状态 | 功能 |
|---|---|---|
| `docs/architecture-tree.md` | 已完成 | 架构树、设计原则、总体架构、模块索引、实现路线 |
| `docs/module-reference.md` | 已完成 | 逐模块详细说明（含各级节点与叶子模块）、数据模型、协议、存储、安全、部署 |
| `include/hmcsm/hmcsm.h` | M0–M3 | 稳定 C ABI v1：实例、日志、控制台、事件、Job、下载、配置、文件、备份、Mod、性能、WatchDog、远程 API、配对、多进程接管、诊断修复、玩家管理 |
| `include/hmcsm/version.h` | M3 | 版本宏（当前 0.5.0） |
| `src/core/` | M0–M3 | 内核实现：Kernel、Registry、Storage、Event Bus、Process Supervisor、Logging、JSON、Job Center、Download、Source、Java Manager、Management、Settings、File、Backup、Mod、Performance、WatchDog、Remote、TLS Manager、WS Transport、Pairing、Run Lock、Diagnostics、Player、C ABI |
| `src/cli/` | M0–M3 | 本地 CLI 与远程 `api` 客户端；`serve --tls`、`pair`、`instance attach`、`doctor`、`player`；本地能力仅通过 C ABI 访问内核 |
| `tests/` | M0–M3 | JSON、事件、注册表、C ABI、Job、下载、源解析、配置、文件、备份、Java、Mod、性能、WatchDog、远程 API、TLS、WSS、配对、进程接管、诊断修复、玩家管理测试（63 个） |
| `webui/` | M0 骨架 | React + TypeScript + Vite WebUI；远程 API 尚未接入 |
| `gui/` | 规划中 | Flutter 桌面 GUI 与 Android 远控端 |
| `protocol/` | 规划中 | protobuf schema、C ABI 头文件与代码生成 |
| `packaging/` | 规划中 | Windows / Linux 安装器与便携包、Android APK |
| `CMakeLists.txt` | M0 已完成 | C++20 构建入口 |
| `.gitignore` | 已完成 | 忽略构建产物、数据库、日志与依赖目录 |
| `LICENSE` | 已有 | 许可证 |
| `README.md` | 本文件 | 项目介绍、进度与目录说明 |

## 开发工作流

- 每个阶段性推进在独立分支 `trae/agent-*` 上完成
- 合并前必须通过 Release 构建与全量测试
- 提交后创建 PR，并以 squash merge 合入 `main`
- 合并后同步本地 `main`，清理已合并的远程分支

## 文档

- [架构树](docs/architecture-tree.md)
- [模块详细说明](docs/module-reference.md)
