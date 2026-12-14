#include "hmcsm/hmcsm.h"

#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/common.h"
#include "core/json.h"
#include "core/kernel.h"
#include "hmcsm/version.h"

struct hmcsm_kernel {
  std::unique_ptr<hmcsm::Kernel> core;
  std::string last_error;
  int last_error_code = HMCSM_OK;
  std::mutex error_mu;
  std::mutex sub_mu;
  uint64_t next_sub = 1;
  std::unordered_map<uint64_t, uint64_t> subscriptions;
};

namespace {

void set_last_error(hmcsm_kernel* kernel, int code,
                    const std::string& message) {
  std::lock_guard<std::mutex> lock(kernel->error_mu);
  kernel->last_error = message;
  kernel->last_error_code = code;
}

int code_from_exception(const std::exception& error) {
  if (dynamic_cast<const hmcsm::Error*>(&error) != nullptr) {
    return static_cast<const hmcsm::Error&>(error).code();
  }
  if (dynamic_cast<const hmcsm::json::ParseError*>(&error) != nullptr ||
      dynamic_cast<const hmcsm::json::TypeError*>(&error) != nullptr) {
    return hmcsm::kErrInvalidArgument;
  }
  return hmcsm::kErrInternal;
}

char* make_c_string(const std::string& text) {
  auto* buffer = static_cast<char*>(std::malloc(text.size() + 1));
  if (buffer == nullptr) return nullptr;
  std::memcpy(buffer, text.data(), text.size());
  buffer[text.size()] = '\0';
  return buffer;
}

char* string_result(hmcsm_kernel* kernel,
                    const std::function<std::string()>& operation) {
  if (kernel == nullptr || !kernel->core) return nullptr;
  try {
    return make_c_string(operation());
  } catch (const std::exception& error) {
    set_last_error(kernel, code_from_exception(error), error.what());
  } catch (...) {
    set_last_error(kernel, hmcsm::kErrInternal, "unknown internal error");
  }
  return nullptr;
}

int status_result(hmcsm_kernel* kernel,
                  const std::function<void()>& operation) {
  if (kernel == nullptr || !kernel->core) {
    return hmcsm::kErrInvalidArgument;
  }
  try {
    operation();
    return 0;
  } catch (const std::exception& error) {
    set_last_error(kernel, code_from_exception(error), error.what());
    return code_from_exception(error);
  } catch (...) {
    set_last_error(kernel, hmcsm::kErrInternal, "unknown internal error");
    return hmcsm::kErrInternal;
  }
}

std::string dump_array(const std::vector<hmcsm::json::Value>& items) {
  hmcsm::json::Value array = hmcsm::json::Value::array();
  for (const auto& item : items) array.push_back(item);
  return array.dump();
}

}  // namespace

extern "C" {

uint32_t hmcsm_abi_version(void) { return HMCSM_ABI_VERSION; }

const char* hmcsm_version_string(void) { return HMCSM_VERSION_STRING; }

hmcsm_kernel* hmcsm_kernel_create(const char* data_dir) {
  if (data_dir == nullptr || data_dir[0] == '\0') return nullptr;
  try {
    auto* kernel = new hmcsm_kernel();
    kernel->core = std::make_unique<hmcsm::Kernel>(std::string(data_dir));
    return kernel;
  } catch (...) {
    return nullptr;
  }
}

void hmcsm_kernel_destroy(hmcsm_kernel* kernel) {
  if (kernel == nullptr) return;
  delete kernel;
}

const char* hmcsm_kernel_last_error(const hmcsm_kernel* kernel) {
  if (kernel == nullptr) return "kernel is null";
  return kernel->last_error.c_str();
}

int hmcsm_kernel_last_error_code(const hmcsm_kernel* kernel) {
  if (kernel == nullptr) return hmcsm::kErrInvalidArgument;
  return kernel->last_error_code;
}

int hmcsm_kernel_set_console_log_level(hmcsm_kernel* kernel,
                                       const char* level) {
  if (kernel == nullptr || !kernel->core || level == nullptr) {
    return hmcsm::kErrInvalidArgument;
  }
  const std::string text(level);
  hmcsm::LogLevel parsed;
  if (text == "trace") {
    parsed = hmcsm::LogLevel::Trace;
  } else if (text == "debug") {
    parsed = hmcsm::LogLevel::Debug;
  } else if (text == "info") {
    parsed = hmcsm::LogLevel::Info;
  } else if (text == "warn") {
    parsed = hmcsm::LogLevel::Warn;
  } else if (text == "error") {
    parsed = hmcsm::LogLevel::Error;
  } else {
    set_last_error(kernel, hmcsm::kErrInvalidArgument,
                   "unknown log level: " + text);
    return hmcsm::kErrInvalidArgument;
  }
  kernel->core->set_console_log_level(parsed);
  return 0;
}

void hmcsm_string_free(char* value) { std::free(value); }

char* hmcsm_instance_create(hmcsm_kernel* kernel, const char* spec_json) {
  return string_result(kernel, [&] {
    if (spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance spec is required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->create_instance(spec).dump();
  });
}

char* hmcsm_instance_list(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return dump_array(kernel->core->list_instances()); });
}

char* hmcsm_instance_get(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->get_instance(id).dump();
  });
}

char* hmcsm_instance_status(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->instance_status(id).dump();
  });
}

int hmcsm_instance_delete(hmcsm_kernel* kernel, const char* id) {
  return status_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    kernel->core->delete_instance(id);
  });
}

int hmcsm_instance_start(hmcsm_kernel* kernel, const char* id) {
  return status_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    kernel->core->start_instance(id);
  });
}

int hmcsm_instance_stop(hmcsm_kernel* kernel, const char* id, int force) {
  return status_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    kernel->core->stop_instance(id, force != 0);
  });
}

char* hmcsm_instance_logs(hmcsm_kernel* kernel, const char* id,
                          int max_lines) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->instance_logs(id, max_lines);
  });
}

int hmcsm_instance_console_send(hmcsm_kernel* kernel, const char* id,
                                const char* line) {
  return status_result(kernel, [&] {
    if (id == nullptr || line == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and line are required");
    }
    kernel->core->send_console(id, line);
  });
}

char* hmcsm_download_submit(hmcsm_kernel* kernel, const char* spec_json) {
  return string_result(kernel, [&] {
    if (spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "download spec is required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->submit_download(spec).dump();
  });
}

char* hmcsm_instance_create_from_source(hmcsm_kernel* kernel,
                                        const char* spec_json) {
  return string_result(kernel, [&] {
    if (spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "create-from-source spec is required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->create_instance_from_source(spec).dump();
  });
}

char* hmcsm_job_list(hmcsm_kernel* kernel) {
  return string_result(kernel, [&] { return kernel->core->job_list().dump(); });
}

char* hmcsm_job_get(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "job id is required");
    }
    return kernel->core->job_get(id).dump();
  });
}

int hmcsm_job_cancel(hmcsm_kernel* kernel, const char* id) {
  return status_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "job id is required");
    }
    kernel->core->job_cancel(id);
  });
}

char* hmcsm_instance_properties_get(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->settings_get(id).dump();
  });
}

char* hmcsm_instance_properties_set(hmcsm_kernel* kernel, const char* id,
                                    const char* updates_json) {
  return string_result(kernel, [&] {
    if (id == nullptr || updates_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and updates are required");
    }
    const hmcsm::json::Value updates =
        hmcsm::json::Value::parse(updates_json);
    return kernel->core->settings_set(id, updates).dump();
  });
}

char* hmcsm_instance_files(hmcsm_kernel* kernel, const char* id,
                           const char* relative_path) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core
        ->files_list(id, relative_path == nullptr ? "" : relative_path)
        .dump();
  });
}

char* hmcsm_instance_file_read(hmcsm_kernel* kernel, const char* id,
                               const char* relative_path) {
  return string_result(kernel, [&] {
    if (id == nullptr || relative_path == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and path are required");
    }
    return kernel->core->file_read(id, relative_path);
  });
}

int hmcsm_instance_file_write(hmcsm_kernel* kernel, const char* id,
                              const char* relative_path, const char* content) {
  return status_result(kernel, [&] {
    if (id == nullptr || relative_path == nullptr || content == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id, path and content are required");
    }
    kernel->core->file_write(id, relative_path, content);
  });
}

int hmcsm_instance_file_delete(hmcsm_kernel* kernel, const char* id,
                               const char* relative_path) {
  return status_result(kernel, [&] {
    if (id == nullptr || relative_path == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and path are required");
    }
    kernel->core->file_delete(id, relative_path);
  });
}

char* hmcsm_backup_create(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->create_backup(id).dump();
  });
}

char* hmcsm_backup_list(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->list_backups(id).dump();
  });
}

char* hmcsm_java_install(hmcsm_kernel* kernel, const char* spec_json) {
  return string_result(kernel, [&] {
    if (spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "java install spec is required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->java_install(spec).dump();
  });
}

char* hmcsm_java_list(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return kernel->core->java_list().dump(); });
}

char* hmcsm_instance_player_list(hmcsm_kernel* kernel, const char* id,
                                 const char* category) {
  return string_result(kernel, [&] {
    if (id == nullptr || category == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and category are required");
    }
    return kernel->core->player_list(id, category).dump();
  });
}

char* hmcsm_instance_player_update(hmcsm_kernel* kernel, const char* id,
                                   const char* update_json) {
  return string_result(kernel, [&] {
    if (id == nullptr || update_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and update spec are required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(update_json);
    return kernel->core->player_update(id, spec).dump();
  });
}

char* hmcsm_instance_mods(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->mod_list(id).dump();
  });
}

char* hmcsm_instance_mod_install(hmcsm_kernel* kernel, const char* id,
                                 const char* spec_json) {
  return string_result(kernel, [&] {
    if (id == nullptr || spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and install spec are required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->mod_install(id, spec).dump();
  });
}

char* hmcsm_instance_mod_toggle(hmcsm_kernel* kernel, const char* id,
                                const char* file_name, int enabled) {
  return string_result(kernel, [&] {
    if (id == nullptr || file_name == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and file name are required");
    }
    return kernel->core->mod_toggle(id, file_name, enabled != 0).dump();
  });
}

int hmcsm_instance_mod_delete(hmcsm_kernel* kernel, const char* id,
                              const char* file_name) {
  return status_result(kernel, [&] {
    if (id == nullptr || file_name == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "instance id and file name are required");
    }
    kernel->core->mod_delete(id, file_name);
  });
}

char* hmcsm_instance_metrics(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->instance_metrics(id).dump();
  });
}

char* hmcsm_instance_metrics_history(hmcsm_kernel* kernel, const char* id,
                                     int limit) {
  return string_result(kernel, [&] {
    if (id == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    const size_t count = limit > 0 ? static_cast<size_t>(limit) : 120;
    return kernel->core->instance_metrics_history(id, count).dump();
  });
}

char* hmcsm_system_metrics(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return kernel->core->system_metrics().dump(); });
}

char* hmcsm_watchdog_get(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return kernel->core->watchdog_get().dump(); });
}

char* hmcsm_watchdog_set(hmcsm_kernel* kernel, const char* updates_json) {
  return string_result(kernel, [&] {
    if (updates_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "watchdog updates are required");
    }
    const hmcsm::json::Value updates =
        hmcsm::json::Value::parse(updates_json);
    return kernel->core->watchdog_set(updates).dump();
  });
}

char* hmcsm_watchdog_status(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return kernel->core->watchdog_status().dump(); });
}

char* hmcsm_remote_start(hmcsm_kernel* kernel, const char* spec_json) {
  return string_result(kernel, [&] {
    if (spec_json == nullptr) {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument,
                         "remote spec is required");
    }
    const hmcsm::json::Value spec = hmcsm::json::Value::parse(spec_json);
    return kernel->core->start_remote(spec).dump();
  });
}

void hmcsm_remote_stop(hmcsm_kernel* kernel) {
  if (kernel == nullptr || !kernel->core) return;
  kernel->core->stop_remote();
}

char* hmcsm_remote_status(hmcsm_kernel* kernel) {
  return string_result(kernel,
                       [&] { return kernel->core->remote_status().dump(); });
}

char* hmcsm_instance_attach(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr || id[0] == '\0') {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->attach_instance(id).dump();
  });
}

char* hmcsm_instance_doctor(hmcsm_kernel* kernel, const char* id) {
  return string_result(kernel, [&] {
    if (id == nullptr || id[0] == '\0') {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    return kernel->core->instance_doctor(id).dump();
  });
}

char* hmcsm_instance_doctor_fix(hmcsm_kernel* kernel, const char* id,
                                const char* rule) {
  return string_result(kernel, [&] {
    if (id == nullptr || id[0] == '\0') {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "instance id is required");
    }
    const std::string rule_text = rule != nullptr ? std::string(rule) : "";
    return kernel->core->instance_doctor_fix(id, rule_text).dump();
  });
}

char* hmcsm_pairing_create(hmcsm_kernel* kernel, const char* device_name,
                           int ttl_seconds) {
  return string_result(kernel, [&] {
    return kernel->core
        ->pairing_create(device_name == nullptr ? "" : device_name,
                         ttl_seconds)
        .dump();
  });
}

char* hmcsm_pairing_exchange(hmcsm_kernel* kernel, const char* code,
                             const char* device_name) {
  return string_result(kernel, [&] {
    if (code == nullptr || code[0] == '\0') {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "pairing code is required");
    }
    return kernel->core
        ->pairing_exchange(code, device_name == nullptr ? "" : device_name)
        .dump();
  });
}

char* hmcsm_pairing_devices(hmcsm_kernel* kernel) {
  return string_result(kernel, [&] {
    hmcsm::json::Value array = hmcsm::json::Value::array();
    for (const auto& device : kernel->core->pairing_devices()) {
      array.push_back(device);
    }
    return array.dump();
  });
}

int hmcsm_pairing_revoke(hmcsm_kernel* kernel, const char* device_id) {
  return status_result(kernel, [&] {
    if (device_id == nullptr || device_id[0] == '\0') {
      throw hmcsm::Error(hmcsm::kErrInvalidArgument, "device_id is required");
    }
    kernel->core->pairing_revoke(device_id);
  });
}

uint64_t hmcsm_event_subscribe(hmcsm_kernel* kernel, hmcsm_event_cb callback,
                               void* user_data) {
  if (kernel == nullptr || !kernel->core || callback == nullptr) return 0;
  uint64_t handle = 0;
  uint64_t bus_id = 0;
  try {
    bus_id = kernel->core->events().subscribe(
        [callback, user_data](const hmcsm::Event& event) {
          const std::string text = event.dump_json();
          callback(text.c_str(), user_data);
        });
  } catch (...) {
    return 0;
  }
  {
    std::lock_guard<std::mutex> lock(kernel->sub_mu);
    handle = kernel->next_sub++;
    kernel->subscriptions.emplace(handle, bus_id);
  }
  return handle;
}

void hmcsm_event_unsubscribe(hmcsm_kernel* kernel, uint64_t handle) {
  if (kernel == nullptr || !kernel->core || handle == 0) return;
  uint64_t bus_id = 0;
  {
    std::lock_guard<std::mutex> lock(kernel->sub_mu);
    const auto it = kernel->subscriptions.find(handle);
    if (it == kernel->subscriptions.end()) return;
    bus_id = it->second;
    kernel->subscriptions.erase(it);
  }
  kernel->core->events().unsubscribe(bus_id);
}

}  // extern "C"
