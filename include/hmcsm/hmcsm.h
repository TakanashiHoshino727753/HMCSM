/**
 * HMCSM 稳定 C ABI（版本 1）
 *
 * 设计要点：
 * - 所有字符串参数为 UTF-8、以 NUL 结尾；返回的字符串由调用方通过
 *   hmcsm_string_free 释放。
 * - 返回 char* 的函数失败时返回 NULL，并可读取 hmcsm_kernel_last_error。
 * - 返回 int 的函数返回 0 表示成功，其余为 hmcsm_error_code。
 * - JSON 输出字段为稳定接口的一部分，新增字段属于兼容变更。
 * - 事件回调在事件总线分发线程执行，不得在回调中执行阻塞操作。
 */
#ifndef HMCSM_H
#define HMCSM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HMCSM_ABI_VERSION 1u

#if defined(_WIN32)
#define HMCSM_API __declspec(dllexport)
#else
#define HMCSM_API __attribute__((visibility("default")))
#endif

typedef struct hmcsm_kernel hmcsm_kernel;

typedef enum hmcsm_error_code {
  HMCSM_OK = 0,
  HMCSM_ERR_INVALID_ARGUMENT = 1,
  HMCSM_ERR_NOT_FOUND = 2,
  HMCSM_ERR_CONFLICT = 3,
  HMCSM_ERR_PROCESS = 4,
  HMCSM_ERR_STORAGE = 5,
  HMCSM_ERR_INTERNAL = 6,
  HMCSM_ERR_NETWORK = 7
} hmcsm_error_code;

typedef void (*hmcsm_event_cb)(const char* event_json, void* user_data);

HMCSM_API uint32_t hmcsm_abi_version(void);
HMCSM_API const char* hmcsm_version_string(void);

HMCSM_API hmcsm_kernel* hmcsm_kernel_create(const char* data_dir);
HMCSM_API void hmcsm_kernel_destroy(hmcsm_kernel* kernel);
HMCSM_API const char* hmcsm_kernel_last_error(const hmcsm_kernel* kernel);
/* 最近一次失败的错误码（hmcsm_error_code），无错误时为 HMCSM_OK。 */
HMCSM_API int hmcsm_kernel_last_error_code(const hmcsm_kernel* kernel);
/* 调整 stderr 日志阈值：trace / debug / info / warn / error。 */
HMCSM_API int hmcsm_kernel_set_console_log_level(hmcsm_kernel* kernel,
                                                 const char* level);

HMCSM_API void hmcsm_string_free(char* value);

/* 实例：spec_json 至少包含 name 与 root_dir。 */
HMCSM_API char* hmcsm_instance_create(hmcsm_kernel* kernel,
                                      const char* spec_json);
HMCSM_API char* hmcsm_instance_list(hmcsm_kernel* kernel);
HMCSM_API char* hmcsm_instance_get(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_instance_status(hmcsm_kernel* kernel, const char* id);
HMCSM_API int hmcsm_instance_delete(hmcsm_kernel* kernel, const char* id);
HMCSM_API int hmcsm_instance_start(hmcsm_kernel* kernel, const char* id);
HMCSM_API int hmcsm_instance_stop(hmcsm_kernel* kernel, const char* id,
                                  int force);
/* 返回实例控制台日志文本，最多 max_lines 行。 */
HMCSM_API char* hmcsm_instance_logs(hmcsm_kernel* kernel, const char* id,
                                    int max_lines);
/* 向实例控制台发送一行命令（不含换行，内核自动补齐）。 */
HMCSM_API int hmcsm_instance_console_send(hmcsm_kernel* kernel, const char* id,
                                          const char* line);

/* M1：下载、从源创建、Job、配置、文件与备份。 */
HMCSM_API char* hmcsm_download_submit(hmcsm_kernel* kernel,
                                     const char* spec_json);
HMCSM_API char* hmcsm_instance_create_from_source(hmcsm_kernel* kernel,
                                                 const char* spec_json);
HMCSM_API char* hmcsm_job_list(hmcsm_kernel* kernel);
HMCSM_API char* hmcsm_job_get(hmcsm_kernel* kernel, const char* id);
HMCSM_API int hmcsm_job_cancel(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_instance_properties_get(hmcsm_kernel* kernel,
                                             const char* id);
HMCSM_API char* hmcsm_instance_properties_set(hmcsm_kernel* kernel,
                                             const char* id,
                                             const char* updates_json);
HMCSM_API char* hmcsm_instance_files(hmcsm_kernel* kernel, const char* id,
                                    const char* relative_path);
HMCSM_API char* hmcsm_instance_file_read(hmcsm_kernel* kernel, const char* id,
                                        const char* relative_path);
HMCSM_API int hmcsm_instance_file_write(hmcsm_kernel* kernel, const char* id,
                                       const char* relative_path,
                                       const char* content);
HMCSM_API int hmcsm_instance_file_delete(hmcsm_kernel* kernel, const char* id,
                                        const char* relative_path);
HMCSM_API char* hmcsm_backup_create(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_backup_list(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_java_install(hmcsm_kernel* kernel,
                                   const char* spec_json);
HMCSM_API char* hmcsm_java_list(hmcsm_kernel* kernel);

/* M1：玩家管理（白名单 / OP / 封禁 / 封禁 IP / 用户缓存）。
   category: whitelist | ops | banned_players | banned_ips | usercache
   update_json 必须含 action，取值见 PlayerManager::update。 */
HMCSM_API char* hmcsm_instance_player_list(hmcsm_kernel* kernel,
                                           const char* id,
                                           const char* category);
HMCSM_API char* hmcsm_instance_player_update(hmcsm_kernel* kernel,
                                             const char* id,
                                             const char* update_json);

/* M1.5：Mod / 插件、性能监控与 WatchDog。 */
HMCSM_API char* hmcsm_instance_mods(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_instance_mod_install(hmcsm_kernel* kernel,
                                          const char* id,
                                          const char* spec_json);
HMCSM_API char* hmcsm_instance_mod_toggle(hmcsm_kernel* kernel, const char* id,
                                          const char* file_name, int enabled);
HMCSM_API int hmcsm_instance_mod_delete(hmcsm_kernel* kernel, const char* id,
                                        const char* file_name);
HMCSM_API char* hmcsm_instance_metrics(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_instance_metrics_history(hmcsm_kernel* kernel,
                                               const char* id, int limit);
HMCSM_API char* hmcsm_system_metrics(hmcsm_kernel* kernel);
HMCSM_API char* hmcsm_watchdog_get(hmcsm_kernel* kernel);
HMCSM_API char* hmcsm_watchdog_set(hmcsm_kernel* kernel,
                                   const char* updates_json);
HMCSM_API char* hmcsm_watchdog_status(hmcsm_kernel* kernel);

/* M2 切片：本地远程 API（默认 127.0.0.1，Bearer Token，支持 TLS/WSS）。 */
HMCSM_API char* hmcsm_remote_start(hmcsm_kernel* kernel,
                                   const char* spec_json);
HMCSM_API void hmcsm_remote_stop(hmcsm_kernel* kernel);
HMCSM_API char* hmcsm_remote_status(hmcsm_kernel* kernel);

/* M2：多进程控制 —— 接管上一控制器进程留下的运行中实例。 */
HMCSM_API char* hmcsm_instance_attach(hmcsm_kernel* kernel, const char* id);

/* M2：配对与设备信任列表。pairing_create 返回含 code 的 JSON；
   pairing_exchange 用码换取长期设备令牌（明文仅返回一次）。 */
HMCSM_API char* hmcsm_pairing_create(hmcsm_kernel* kernel,
                                     const char* device_name, int ttl_seconds);
HMCSM_API char* hmcsm_pairing_exchange(hmcsm_kernel* kernel,
                                       const char* code,
                                       const char* device_name);
HMCSM_API char* hmcsm_pairing_devices(hmcsm_kernel* kernel);
HMCSM_API int hmcsm_pairing_revoke(hmcsm_kernel* kernel,
                                   const char* device_id);

/* M3：实例诊断与自动修复（doctor）。scan 返回发现列表；fix 修复指定 rule，
   rule 为空表示修复全部可修复项，返回 { applied, findings }。 */
HMCSM_API char* hmcsm_instance_doctor(hmcsm_kernel* kernel, const char* id);
HMCSM_API char* hmcsm_instance_doctor_fix(hmcsm_kernel* kernel, const char* id,
                                          const char* rule);

/* 事件订阅：返回非 0 句柄；0 表示失败。 */
HMCSM_API uint64_t hmcsm_event_subscribe(hmcsm_kernel* kernel,
                                         hmcsm_event_cb callback,
                                         void* user_data);
HMCSM_API void hmcsm_event_unsubscribe(hmcsm_kernel* kernel,
                                       uint64_t handle);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* HMCSM_H */
