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
- **代码实现**：M0 骨架与 M1 单机核心纵向切片已完成
- **已完成**
  - C++20 内核：实例注册表、状态机、SQLite WAL 持久化、结构化日志、进程内事件总线
  - 进程监督：启动、优雅停止、强杀、退出码回收、崩溃识别、控制台输出捕获与 stdin 写入
  - 稳定 C ABI v1：实例增删查改、启停、状态、日志、控制台发送、事件订阅与错误码
  - CLI：实例管理、前台控制台、日志、Job、下载、配置、文件、备份命令
  - Job Center：工作线程池、全局 / 每实例并发限制、进度、取消、幂等键、SQLite 持久化与重启恢复
  - Download Manager：HTTP / HTTPS、重定向、重试、进度、原子写入、SHA-256 校验、共享下载缓存
  - 源适配器：PaperMC Fill v3（服务端构建选择与 SHA-256）与 Adoptium（Java 运行时解析）；`create-from-source` 可直接下载 Paper 服务端并注册实例
  - Java Manager：Adoptium 运行时安装、下载校验、tar.gz 安全解压（拒绝路径逃逸与链接文件）、启动验证与本地持久化；从源创建实例时自动匹配已安装 Java
  - Settings Editor：`server.properties` 读取 / 更新，保留注释并原子写入
  - File Service：Path Guard 约束下的目录浏览、读取、写入、删除
  - Backup Manager：本地全量快照、一致性命令（save-off / save-all / save-on）、ZIP 打包、JSON 清单与列表
  - 最小 Management：L0-L2 自动执行并审计，L3 / L4 在审批链完成前直接拒绝
  - WebUI：React + TypeScript + Vite 工程骨架，可构建、可预览
  - 测试：27 个单元 / 集成测试，包含真实进程启停、崩溃识别、stdin 控制台、下载校验、配置 / 文件 / 备份、Job 恢复与 Java 安全解压
- **尚未开始**
  - 远程 API、鉴权、配对与远程事件流（M2）
  - Flutter 桌面 / Android GUI（当前环境未提供 Flutter SDK）
  - 本地多进程控制与完整进程重连（当前仅同进程托管）
  - Mod / 插件、世界与玩家、性能监控、WatchDog（后续 M1 / M3）
  - 审批 UI、增量 / 差异备份、S3 / NAS 存储、下载 Range 续传与 ZIP64（后续里程碑）

> M1 的备份为 ZIP32 本地全量快照（单包上限 4 GiB）；运行中实例的备份要求该实例由当前进程托管。Java 运行时安装当前处理 Adoptium tar.gz（Linux / macOS），Windows zip 尚未接入。CLI 的 `instance start` 仍是前台运行模式：同进程托管内核并转发控制台，Ctrl-C 优雅停止。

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

# WebUI 骨架
cd webui && npm install && npm run build
```

## 仓库目录

| 路径 | 状态 | 功能 |
|---|---|---|
| `docs/architecture-tree.md` | 已完成 | 架构树、设计原则、总体架构、模块索引、实现路线 |
| `docs/module-reference.md` | 已完成 | 逐模块详细说明（含各级节点与叶子模块）、数据模型、协议、存储、安全、部署 |
| `include/hmcsm/hmcsm.h` | M0–M1 | 稳定 C ABI v1：实例、日志、控制台、事件、Job、下载、配置、文件、备份 |
| `include/hmcsm/version.h` | M0 已完成 | 版本宏 |
| `src/core/` | M0–M1 | 内核实现：Kernel、Registry、Storage、Event Bus、Process Supervisor、Logging、JSON、Job Center、Download、Source、Java Manager、Management、Settings、File、Backup、C ABI |
| `src/cli/` | M0–M1 | 本地 CLI，仅通过 C ABI 访问内核 |
| `tests/` | M0–M1 | JSON、事件总线、注册表、C ABI 启停 / stdin、Job、下载、源解析、配置、文件、备份测试 |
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
