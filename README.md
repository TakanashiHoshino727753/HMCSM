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
- **代码实现**：M0 骨架已完成，进入 M1 前的基础打磨
- **已完成**
  - C++20 内核：实例注册表、状态机、SQLite WAL 持久化、结构化日志、进程内事件总线
  - 进程监督：启动、优雅停止、强杀、退出码回收、崩溃识别、控制台输出捕获
  - 稳定 C ABI v1：实例增删查改、启停、状态、日志、事件订阅与错误码
  - CLI：`version`、`instance list/create/get/status/start/stop/delete`、`logs`
  - WebUI：React + TypeScript + Vite 工程骨架，可构建、可预览
  - 测试：10 个单元 / 集成测试，包含真实进程启停与崩溃识别
- **尚未开始**
  - 远程 API、鉴权、配对与远程事件流（M2）
  - Flutter 桌面 / Android GUI（当前环境未提供 Flutter SDK）
  - 本地多进程控制与完整进程重连（M0 仅做 PID 存活检测）
  - 下载、Mod、备份、AI、插件、代理群组等业务模块（M1 / M3）

> CLI 的 `instance start` 在 M0 中为前台运行模式：同进程托管内核并转发控制台，Ctrl-C 优雅停止。跨进程长期托管与远程控制将在 Control 层完成后提供。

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
./build/hmcsm --data-dir ~/.hmcsm instance list
./build/hmcsm --data-dir ~/.hmcsm instance start <instance-id>

# WebUI 骨架
cd webui && npm install && npm run build
```

## 仓库目录

| 路径 | 状态 | 功能 |
|---|---|---|
| `docs/architecture-tree.md` | 已完成 | 架构树、设计原则、总体架构、模块索引、实现路线 |
| `docs/module-reference.md` | 已完成 | 逐模块详细说明（含各级节点与叶子模块）、数据模型、协议、存储、安全、部署 |
| `include/hmcsm/hmcsm.h` | M0 已完成 | 稳定 C ABI v1：版本、错误码、实例、日志、事件订阅 |
| `include/hmcsm/version.h` | M0 已完成 | 版本宏 |
| `src/core/` | M0 已完成 | 内核实现：Kernel、Registry、Storage、Event Bus、Process Supervisor、Logging、JSON、C ABI 实现 |
| `src/cli/` | M0 已完成 | 本地 CLI，仅通过 C ABI 访问内核 |
| `tests/` | M0 已完成 | JSON、事件总线、注册表、C ABI 真实启停集成测试 |
| `webui/` | M0 骨架 | React + TypeScript + Vite WebUI；远程 API 尚未接入 |
| `gui/` | 规划中 | Flutter 桌面 GUI 与 Android 远控端 |
| `protocol/` | 规划中 | protobuf schema、C ABI 头文件与代码生成 |
| `packaging/` | 规划中 | Windows / Linux 安装器与便携包、Android APK |
| `CMakeLists.txt` | M0 已完成 | C++20 构建入口 |
| `.gitignore` | 已完成 | 忽略构建产物、数据库、日志与依赖目录 |
| `LICENSE` | 已有 | 许可证 |
| `README.md` | 本文件 | 项目介绍、进度与目录说明 |

## 文档

- [架构树](docs/architecture-tree.md)
- [模块详细说明](docs/module-reference.md)
