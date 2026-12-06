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
- **代码实现**：尚未开始
- **当前仓库**：只包含架构与模块文档，不含可运行源码
- **下一步**：按 M0 → M1 → M2 → M3 推进（详见架构树文档）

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

## 仓库目录

| 路径 | 状态 | 功能 |
|---|---|---|
| `docs/architecture-tree.md` | 已完成 | 架构树、设计原则、总体架构、模块索引、实现路线 |
| `docs/module-reference.md` | 已完成 | 逐模块详细说明（含各级节点与叶子模块）、数据模型、协议、存储、安全、部署 |
| `src/` | 规划中 | C++ 内核与本地入口，预计含 `core/`、`cli/`、`tui/` |
| `gui/` | 规划中 | Flutter 桌面 GUI 与 Android 远控端 |
| `webui/` | 规划中 | React + TypeScript WebUI |
| `protocol/` | 规划中 | protobuf schema、C ABI 头文件与代码生成 |
| `packaging/` | 规划中 | Windows / Linux 安装器与便携包、Android APK |
| `tests/` | 规划中 | 单元、集成、E2E、协议兼容与故障注入测试 |
| `LICENSE` | 已有 | 许可证 |
| `README.md` | 本文件 | 项目介绍、进度与目录说明 |

> `src/`、`gui/`、`webui/`、`protocol/`、`packaging/`、`tests/` 尚未创建，以上目录名为规划约定。

## 文档

- [架构树](docs/architecture-tree.md)
- [模块详细说明](docs/module-reference.md)
