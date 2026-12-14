#include <chrono>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/common.h"
#include "core/http.h"
#include "core/json.h"
#include "hmcsm/hmcsm.h"

namespace {

volatile std::sig_atomic_t g_signal_count = 0;

extern "C" void handle_stop_signal(int) {
  g_signal_count = static_cast<std::sig_atomic_t>(g_signal_count + 1);
}

const std::set<std::string> kValueOptions = {
    "data-dir", "name", "root", "jar", "java", "memory", "port",
    "tags",    "command", "lines", "url", "dest", "sha256", "source",
    "mc-version", "build", "java-major", "os", "arch", "key", "content",
    "from", "idempotency-key", "priority", "major", "vendor", "filename",
    "kind", "limit", "body", "listen", "token", "webui", "remote",
    "ttl", "cert", "rule", "level", "reason", "expires"};
const std::set<std::string> kFlagOptions = {"json", "force", "autostart",
                                            "wait", "help", "no-static",
                                            "qr", "tls", "fix"};

struct Options {
  std::string data_dir;
  bool json = false;
  bool help = false;
  std::vector<std::string> positional;
  std::map<std::string, std::string> values;
  std::set<std::string> flags;
};

std::string default_data_dir() {
  const char* env = std::getenv("HMCSM_DATA_DIR");
  if (env != nullptr && env[0] != '\0') return env;
  const char* home = std::getenv("HOME");
  if (home != nullptr && home[0] != '\0') {
    return std::string(home) + "/.hmcsm";
  }
  return "./.hmcsm";
}

Options parse_options(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "-h") {
      options.help = true;
      continue;
    }
    if (arg.rfind("--", 0) == 0) {
      std::string name = arg.substr(2);
      const auto eq = name.find('=');
      if (eq != std::string::npos) {
        const std::string value = name.substr(eq + 1);
        name = name.substr(0, eq);
        if (kValueOptions.count(name) == 0) {
          throw std::runtime_error("unknown option: --" + name);
        }
        options.values[name] = value;
        continue;
      }
      if (kValueOptions.count(name) != 0) {
        if (i + 1 >= argc) {
          throw std::runtime_error("option --" + name + " requires a value");
        }
        options.values[name] = argv[++i];
        continue;
      }
      if (kFlagOptions.count(name) != 0) {
        options.flags.insert(name);
        if (name == "help") options.help = true;
        if (name == "json") options.json = true;
        continue;
      }
      throw std::runtime_error("unknown option: " + arg);
    }
    options.positional.push_back(arg);
  }
  const auto data_dir = options.values.find("data-dir");
  options.data_dir = data_dir != options.values.end() ? data_dir->second
                                                      : default_data_dir();
  return options;
}

int parse_int(const std::string& text, const std::string& name) {
  try {
    size_t consumed = 0;
    const int value = std::stoi(text, &consumed, 10);
    if (consumed != text.size()) throw std::invalid_argument("trailing");
    return value;
  } catch (const std::exception&) {
    throw std::runtime_error("invalid integer for " + name + ": " + text);
  }
}

std::vector<std::string> tokenize_command(const std::string& text) {
  std::vector<std::string> tokens;
  std::string current;
  bool in_single = false;
  bool in_double = false;
  bool started = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (in_single) {
      if (ch == '\'') {
        in_single = false;
      } else {
        current.push_back(ch);
      }
      started = true;
      continue;
    }
    if (in_double) {
      if (ch == '"') {
        in_double = false;
      } else if (ch == '\\' && i + 1 < text.size()) {
        current.push_back(text[++i]);
      } else {
        current.push_back(ch);
      }
      started = true;
      continue;
    }
    if (ch == '\'') {
      in_single = true;
      started = true;
    } else if (ch == '"') {
      in_double = true;
      started = true;
    } else if (ch == ' ' || ch == '\t') {
      if (started) {
        tokens.push_back(current);
        current.clear();
        started = false;
      }
    } else {
      current.push_back(ch);
      started = true;
    }
  }
  if (started) tokens.push_back(current);
  return tokens;
}

struct StringDeleter {
  void operator()(char* value) const { hmcsm_string_free(value); }
};
using UniqueString = std::unique_ptr<char, StringDeleter>;

void print_usage() {
  std::cout
      << "HMCSM 0.4.0 - Minecraft server manager (M3: doctor, diagnostics & repair)\n\n"
      << "Usage:\n"
      << "  hmcsm [global options] <command> [arguments]\n\n"
      << "Global options:\n"
      << "  --data-dir DIR   数据目录（默认 $HMCSM_DATA_DIR 或 ~/.hmcsm）\n"
      << "  --json           以 JSON 输出结果\n\n"
      << "Commands:\n"
      << "  version\n"
      << "  instance list\n"
      << "  instance create --name NAME --root DIR [--jar FILE] [--java PATH]\n"
      << "                  [--memory MB] [--port PORT] [--command \"...\"]\n"
      << "                  [--tags a,b] [--autostart]\n"
      << "  instance get ID\n"
      << "  instance status ID\n"
      << "  instance start ID   前台启动并转发控制台，Ctrl-C 停止\n"
      << "  instance stop ID [--force]\n"
      << "  instance delete ID\n"
      << "  instance attach ID   接管上一控制器进程留下的运行中实例\n"
      << "  instance send ID TEXT...   向实例控制台发送命令\n"
      << "  instance create-from-source --name NAME --root DIR\n"
      << "                  --source paper [--mc-version V] [--build N]\n"
      << "                  [--memory MB] [--wait]\n"
      << "  logs ID [--lines N]\n"
      << "  download --url URL --dest PATH [--sha256 HEX] [--wait]\n"
      << "  config get ID [--key KEY]\n"
      << "  config set ID KEY VALUE\n"
      << "  file list ID [PATH]\n"
      << "  file read ID PATH\n"
      << "  file write ID PATH (--content TEXT | --from FILE)\n"
      << "  file delete ID PATH\n"
      << "  backup create ID [--wait]\n"
      << "  backup list ID\n"
      << "  job list\n"
      << "  job get ID\n"
      << "  job cancel ID\n"
      << "  java list\n"
      << "  java install --major N [--os linux] [--arch x64] [--wait]\n\n"
      << "  mod list ID\n"
      << "  mod install ID --url URL [--filename NAME] [--kind mod|plugin]\n"
      << "                  [--sha256 HEX] [--wait]\n"
      << "  mod enable ID FILE\n"
      << "  mod disable ID FILE\n"
      << "  mod delete ID FILE\n"
      << "  player whitelist ID [add UUID NAME | remove UUID]\n"
      << "  player ops ID [add UUID NAME [--level N] | remove UUID]\n"
      << "  player bans ID [add UUID NAME [--reason R] [--expires E] | remove UUID]\n"
      << "  player ipbans ID [add IP [--reason R] [--expires E] | remove IP]\n"
      << "  player cache ID   查看 usercache（只读）\n"
      << "  perf show ID | perf history ID [--limit N] | perf system\n"
      << "  watchdog status | watchdog get\n"
      << "  watchdog set --body JSON\n\n"
      << "  pair create [--name NAME] [--ttl SEC] [--qr]\n"
      << "  pair exchange CODE [--name NAME]\n"
      << "  pair devices | pair revoke DEVICE_ID\n"
      << "  device list\n"
      << "  doctor ID [--fix] [--rule RULE]   实例诊断与自动修复\n"
      << "  serve [--listen 127.0.0.1:8765] [--token TOKEN] [--webui DIR]\n"
      << "        [--no-static] [--tls] [--cert FILE --key FILE]\n"
      << "  api METHOD PATH [--body JSON] [--remote URL] [--token TOKEN]\n\n"
      << "Exit codes: 0 ok, 1 invalid argument, 2 not found, 3 conflict,\n"
      << "            4 process, 5 storage, 6 internal, 7 network\n";
}

int fail(hmcsm_kernel* kernel, const std::string& context, int code = 0) {
  std::cerr << "error: " << context;
  const char* message = hmcsm_kernel_last_error(kernel);
  if (message != nullptr && message[0] != '\0') {
    std::cerr << ": " << message;
  }
  std::cerr << '\n';
  if (code == 0) code = hmcsm_kernel_last_error_code(kernel);
  return code == 0 ? 1 : code;
}

void print_instance_human(const hmcsm::json::Value& value) {
  std::cout << "id:             " << value.get_string("id") << '\n'
            << "name:           " << value.get_string("name") << '\n'
            << "status:         " << value.get_string("status") << '\n'
            << "pid:            " << value.get_int("pid") << '\n'
            << "port:           " << value.get_int("port") << '\n'
            << "root:           " << value.get_string("root_dir") << '\n'
            << "jar:            " << value.get_string("jar") << '\n'
            << "java:           " << value.get_string("java") << '\n'
            << "memory_mb:      " << value.get_int("memory_mb") << '\n'
            << "autostart:      " << (value.get_bool("autostart") ? "yes" : "no")
            << '\n'
            << "last_exit_code: " << value.get_int("last_exit_code") << '\n'
            << "crash_count:    " << value.get_int("crash_count") << '\n';
  const auto& command = value.find("command");
  if (command != nullptr && command->is_array() &&
      !command->as_array().empty()) {
    std::cout << "command:        ";
    bool first = true;
    for (const auto& item : command->as_array()) {
      if (!first) std::cout << ' ';
      first = false;
      if (item.is_string()) std::cout << item.as_string();
    }
    std::cout << '\n';
  }
}

hmcsm::json::Value instance_json(hmcsm_kernel* kernel, const std::string& id) {
  UniqueString text(hmcsm_instance_status(kernel, id.c_str()));
  if (!text) return hmcsm::json::Value();
  return hmcsm::json::Value::parse(text.get());
}

struct ConsolePrinter {
  std::mutex mutex;

  static void on_event(const char* event_json, void* user_data) {
    auto* self = static_cast<ConsolePrinter*>(user_data);
    try {
      const auto value = hmcsm::json::Value::parse(event_json);
      const std::string type = value.get_string("type");
      std::lock_guard<std::mutex> lock(self->mutex);
      if (type == "instance.console") {
        const auto* payload = value.find("payload");
        if (payload == nullptr) return;
        const std::string line = payload->get_string("line");
        if (payload->get_string("stream", "stdout") == "stderr") {
          std::cerr << "[stderr] " << line << '\n';
        } else {
          std::cout << line << '\n';
          std::cout.flush();
        }
      } else if (type == "instance.started" || type == "instance.stopping" ||
                 type == "instance.stopped" || type == "instance.crashed" ||
                 type == "instance.start_failed") {
        std::cerr << "[event] " << type;
        const auto* payload = value.find("payload");
        if (payload != nullptr && payload->contains("exit_code")) {
          std::cerr << " (exit " << payload->get_int("exit_code") << ")";
        }
        std::cerr << '\n';
      }
    } catch (...) {
    }
  }
};

// M0 的本地 CLI 是单进程宿主：start 在前台运行并转发控制台，Ctrl-C 优雅停止。
int cmd_instance_start_attached(hmcsm_kernel* kernel, const Options& options,
                                const std::string& id) {
  ConsolePrinter printer;
  const uint64_t subscription =
      hmcsm_event_subscribe(kernel, ConsolePrinter::on_event, &printer);
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);

  const int code = hmcsm_instance_start(kernel, id.c_str());
  if (code != 0) {
    if (subscription != 0) hmcsm_event_unsubscribe(kernel, subscription);
    return fail(kernel, "failed to start " + id, code);
  }

  bool stop_issued = false;
  bool graceful_failed = false;
  std::string status;
  while (true) {
    const auto value = instance_json(kernel, id);
    status = value.get_string("status");
    if (status == "stopped" || status == "crashed") break;
    if (g_signal_count > 0 && !stop_issued) {
      const bool force = graceful_failed || g_signal_count >= 2;
      const int rc = hmcsm_instance_stop(kernel, id.c_str(), force ? 1 : 0);
      stop_issued = true;
      if (rc != 0) {
        if (force) {
          if (subscription != 0) hmcsm_event_unsubscribe(kernel, subscription);
          return fail(kernel, "failed to stop " + id, rc);
        }
        std::cerr << "graceful stop failed; press Ctrl-C again to force\n";
        graceful_failed = true;
        stop_issued = false;
        g_signal_count = 0;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  if (subscription != 0) hmcsm_event_unsubscribe(kernel, subscription);
  const auto value = instance_json(kernel, id);
  if (options.json) {
    std::cout << value.dump() << '\n';
  } else {
    print_instance_human(value);
  }
  return status == "crashed" ? 4 : 0;
}

int cmd_instance_list(hmcsm_kernel* kernel, const Options& options) {
  UniqueString text(hmcsm_instance_list(kernel));
  if (!text) return fail(kernel, "failed to list instances");
  if (options.json) {
    std::cout << text.get() << '\n';
    return 0;
  }
  const auto list = hmcsm::json::Value::parse(text.get());
  const auto& items = list.as_array();
  if (items.empty()) {
    std::cout << "no instances\n";
    return 0;
  }
  std::cout << std::left << std::setw(40) << "ID" << std::setw(20) << "NAME"
            << std::setw(12) << "STATUS" << std::setw(8) << "PID"
            << std::setw(8) << "PORT" << "ROOT\n";
  for (const auto& item : items) {
    std::cout << std::left << std::setw(40) << item.get_string("id")
              << std::setw(20) << item.get_string("name") << std::setw(12)
              << item.get_string("status") << std::setw(8)
              << item.get_int("pid") << std::setw(8) << item.get_int("port")
              << item.get_string("root_dir") << '\n';
  }
  return 0;
}

int cmd_instance_create(hmcsm_kernel* kernel, const Options& options) {
  const auto name = options.values.find("name");
  const auto root = options.values.find("root");
  if (name == options.values.end() || name->second.empty()) {
    return fail(kernel, "--name is required (create)");
  }
  if (root == options.values.end() || root->second.empty()) {
    return fail(kernel, "--root is required (create)");
  }
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value(name->second));
  spec.set("root_dir", hmcsm::json::Value(root->second));

  for (const auto& key : {"jar", "java"}) {
    const auto it = options.values.find(key);
    if (it != options.values.end()) {
      spec.set(key, hmcsm::json::Value(it->second));
    }
  }
  const auto memory = options.values.find("memory");
  if (memory != options.values.end()) {
    spec.set("memory_mb",
             hmcsm::json::Value(parse_int(memory->second, "--memory")));
  }
  const auto port = options.values.find("port");
  if (port != options.values.end()) {
    spec.set("port", hmcsm::json::Value(parse_int(port->second, "--port")));
  }
  const auto command = options.values.find("command");
  if (command != options.values.end()) {
    const auto tokens = tokenize_command(command->second);
    if (tokens.empty()) return fail(kernel, "--command is empty");
    hmcsm::json::Value array = hmcsm::json::Value::array();
    for (const auto& token : tokens) array.push_back(hmcsm::json::Value(token));
    spec.set("command", std::move(array));
  }
  const auto tags = options.values.find("tags");
  if (tags != options.values.end()) {
    hmcsm::json::Value array = hmcsm::json::Value::array();
    for (const auto& tag : hmcsm::split_string(tags->second, ',')) {
      if (!tag.empty()) array.push_back(hmcsm::json::Value(tag));
    }
    spec.set("tags", std::move(array));
  }
  if (options.flags.count("autostart") != 0) {
    spec.set("autostart", hmcsm::json::Value(true));
  }

  const std::string spec_text = spec.dump();
  UniqueString text(hmcsm_instance_create(kernel, spec_text.c_str()));
  if (!text) return fail(kernel, "failed to create instance");
  if (options.json) {
    std::cout << text.get() << '\n';
  } else {
    print_instance_human(hmcsm::json::Value::parse(text.get()));
  }
  return 0;
}

void print_job_human(const hmcsm::json::Value& job) {
  double progress = 0.0;
  if (const auto* value = job.find("progress");
      value != nullptr && value->is_number()) {
    progress = value->as_number();
  }
  std::cout << "id:       " << job.get_string("id") << '\n'
            << "type:     " << job.get_string("type") << '\n'
            << "status:   " << job.get_string("status") << '\n'
            << "progress: " << static_cast<int>(progress * 100) << "%\n";
  if (!job.get_string("step").empty()) {
    std::cout << "step:     " << job.get_string("step") << '\n';
  }
  if (!job.get_string("error").empty()) {
    std::cout << "error:    " << job.get_string("error") << '\n';
  }
  const auto* result = job.find("result");
  if (result != nullptr && result->is_object()) {
    if (result->contains("path")) {
      std::cout << "artifact: " << result->get_string("path") << '\n';
    }
    if (result->contains("file_name")) {
      std::cout << "file:     " << result->get_string("file_name") << '\n';
      std::cout << "kind:     " << result->get_string("kind") << '\n';
    }
    const auto* instance = result->find("instance");
    if (instance != nullptr && instance->is_object()) {
      print_instance_human(*instance);
    }
  }
}

int report_job(hmcsm_kernel* kernel, const Options& options,
               const std::string& job_text, bool wait) {
  hmcsm::json::Value job;
  try {
    job = hmcsm::json::Value::parse(job_text);
  } catch (const std::exception& error) {
    return fail(kernel, std::string("invalid job response: ") + error.what());
  }
  const std::string id = job.get_string("id");
  if (wait) {
    while (true) {
      const std::string status = job.get_string("status");
      if (status == "succeeded" || status == "failed" ||
          status == "canceled") {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      UniqueString next(hmcsm_job_get(kernel, id.c_str()));
      if (!next) return fail(kernel, "failed to poll job " + id);
      job = hmcsm::json::Value::parse(next.get());
    }
  }
  if (options.json) {
    std::cout << job.dump() << '\n';
  } else {
    print_job_human(job);
  }
  const std::string status = job.get_string("status");
  if (status == "failed") return 1;
  if (status == "canceled") return 3;
  return 0;
}

int cmd_download(hmcsm_kernel* kernel, const Options& options) {
  const auto url = options.values.find("url");
  const auto dest = options.values.find("dest");
  if (url == options.values.end() || url->second.empty()) {
    return fail(kernel, "--url is required (download)");
  }
  if (dest == options.values.end() || dest->second.empty()) {
    return fail(kernel, "--dest is required (download)");
  }
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("url", hmcsm::json::Value(url->second));
  spec.set("dest", hmcsm::json::Value(dest->second));
  for (const auto& [option, field] :
       {std::pair<const char*, const char*>{"sha256", "sha256"},
        std::pair<const char*, const char*>{"idempotency-key",
                                            "idempotency_key"}}) {
    const auto it = options.values.find(option);
    if (it != options.values.end()) {
      spec.set(field, hmcsm::json::Value(it->second));
    }
  }
  UniqueString text(hmcsm_download_submit(kernel, spec.dump().c_str()));
  if (!text) return fail(kernel, "failed to submit download");
  return report_job(kernel, options, text.get(),
                    options.flags.count("wait") != 0);
}

int cmd_create_from_source(hmcsm_kernel* kernel, const Options& options) {
  const auto name = options.values.find("name");
  const auto root = options.values.find("root");
  if (name == options.values.end() || name->second.empty()) {
    return fail(kernel, "--name is required (create-from-source)");
  }
  if (root == options.values.end() || root->second.empty()) {
    return fail(kernel, "--root is required (create-from-source)");
  }
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value(name->second));
  spec.set("root_dir", hmcsm::json::Value(root->second));
  spec.set("source", hmcsm::json::Value(
                         options.values.count("source") != 0
                             ? options.values.at("source")
                             : std::string("paper")));
  for (const auto& [option, field] :
       {std::pair<const char*, const char*>{"mc-version", "mc_version"},
        std::pair<const char*, const char*>{"build", "build"},
        std::pair<const char*, const char*>{"os", "os"},
        std::pair<const char*, const char*>{"arch", "arch"},
        std::pair<const char*, const char*>{"jar", "jar"},
        std::pair<const char*, const char*>{"idempotency-key",
                                            "idempotency_key"}}) {
    const auto it = options.values.find(option);
    if (it != options.values.end()) {
      spec.set(field, hmcsm::json::Value(it->second));
    }
  }
  const auto memory = options.values.find("memory");
  if (memory != options.values.end()) {
    spec.set("memory_mb",
             hmcsm::json::Value(parse_int(memory->second, "--memory")));
  }
  const auto java_major = options.values.find("java-major");
  if (java_major != options.values.end()) {
    spec.set("java_major",
             hmcsm::json::Value(parse_int(java_major->second, "--java-major")));
  }
  UniqueString text(
      hmcsm_instance_create_from_source(kernel, spec.dump().c_str()));
  if (!text) return fail(kernel, "failed to submit create-from-source");
  return report_job(kernel, options, text.get(),
                    options.flags.count("wait") != 0);
}

int cmd_console_send(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 4) {
    return fail(kernel, "instance send requires an instance ID and text");
  }
  const std::string& id = options.positional[2];
  std::string line;
  for (size_t i = 3; i < options.positional.size(); ++i) {
    if (!line.empty()) line.push_back(' ');
    line += options.positional[i];
  }
  const int code = hmcsm_instance_console_send(kernel, id.c_str(), line.c_str());
  if (code != 0) return fail(kernel, "failed to send console command", code);
  if (!options.json) std::cout << "sent\n";
  else std::cout << "{\"sent\":true}\n";
  return 0;
}

int cmd_config(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 3) {
    return fail(kernel, "config requires get|set and an instance ID");
  }
  const std::string& action = options.positional[1];
  const std::string& id = options.positional[2];
  if (action == "get") {
    UniqueString text(hmcsm_instance_properties_get(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to read server.properties");
    const auto value = hmcsm::json::Value::parse(text.get());
    const auto key = options.values.find("key");
    if (key != options.values.end()) {
      const auto* found = value.find(key->second);
      if (found == nullptr) {
        std::cerr << "error: key not found: " << key->second << '\n';
        return 2;
      }
      std::cout << found->as_string() << '\n';
    } else if (options.json) {
      std::cout << value.dump() << '\n';
    } else {
      for (const auto& [name, entry] : value.as_object()) {
        std::cout << name << '=' << entry.as_string() << '\n';
      }
    }
    return 0;
  }
  if (action == "set") {
    if (options.positional.size() < 5) {
      return fail(kernel, "config set requires ID, KEY and VALUE");
    }
    const std::string& key = options.positional[3];
    std::string value;
    for (size_t i = 4; i < options.positional.size(); ++i) {
      if (!value.empty()) value.push_back(' ');
      value += options.positional[i];
    }
    hmcsm::json::Value updates = hmcsm::json::Value::object();
    updates.set(key, hmcsm::json::Value(value));
    UniqueString text(
        hmcsm_instance_properties_set(kernel, id.c_str(), updates.dump().c_str()));
    if (!text) return fail(kernel, "failed to update server.properties");
    if (options.json) {
      std::cout << text.get() << '\n';
    } else {
      std::cout << "updated " << key << '=' << value << '\n';
    }
    return 0;
  }
  return fail(kernel, "unknown config action: " + action);
}

int cmd_file(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 3) {
    return fail(kernel, "file requires list|read|write|delete and an instance ID");
  }
  const std::string& action = options.positional[1];
  const std::string& id = options.positional[2];
  const std::string path =
      options.positional.size() > 3 ? options.positional[3] : std::string();

  if (action == "list") {
    UniqueString text(hmcsm_instance_files(kernel, id.c_str(), path.c_str()));
    if (!text) return fail(kernel, "failed to list files");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto entries = hmcsm::json::Value::parse(text.get());
    std::cout << std::left << std::setw(10) << "TYPE" << std::setw(12) << "SIZE"
              << "PATH\n";
    for (const auto& entry : entries.as_array()) {
      std::cout << std::left << std::setw(10) << entry.get_string("type")
                << std::setw(12) << entry.get_int("size")
                << entry.get_string("path") << '\n';
    }
    return 0;
  }
  if (path.empty()) return fail(kernel, "file " + action + " requires a path");

  if (action == "read") {
    UniqueString text(hmcsm_instance_file_read(kernel, id.c_str(), path.c_str()));
    if (!text) return fail(kernel, "failed to read file");
    std::cout << text.get();
    if (text.get()[0] != '\0' && text.get()[std::strlen(text.get()) - 1] != '\n') {
      std::cout << '\n';
    }
    return 0;
  }
  if (action == "write") {
    std::string content;
    const auto inline_content = options.values.find("content");
    const auto from_file = options.values.find("from");
    if (inline_content != options.values.end()) {
      content = inline_content->second;
    } else if (from_file != options.values.end()) {
      try {
        content = hmcsm::read_file_contents(from_file->second);
      } catch (const std::exception& error) {
        return fail(kernel, error.what());
      }
    } else {
      return fail(kernel, "file write requires --content or --from");
    }
    const int code = hmcsm_instance_file_write(kernel, id.c_str(), path.c_str(),
                                               content.c_str());
    if (code != 0) return fail(kernel, "failed to write file", code);
    if (!options.json) std::cout << "written " << path << '\n';
    else std::cout << "{\"written\":true}\n";
    return 0;
  }
  if (action == "delete") {
    const int code =
        hmcsm_instance_file_delete(kernel, id.c_str(), path.c_str());
    if (code != 0) return fail(kernel, "failed to delete file", code);
    if (!options.json) std::cout << "deleted " << path << '\n';
    else std::cout << "{\"deleted\":true}\n";
    return 0;
  }
  return fail(kernel, "unknown file action: " + action);
}

int cmd_backup(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 3) {
    return fail(kernel, "backup requires create|list and an instance ID");
  }
  const std::string& action = options.positional[1];
  const std::string& id = options.positional[2];
  if (action == "create") {
    UniqueString text(hmcsm_backup_create(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to submit backup");
    return report_job(kernel, options, text.get(),
                      options.flags.count("wait") != 0);
  }
  if (action == "list") {
    UniqueString text(hmcsm_backup_list(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to list backups");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    if (list.as_array().empty()) {
      std::cout << "no backups\n";
      return 0;
    }
    std::cout << std::left << std::setw(40) << "ID" << std::setw(18) << "TYPE"
              << std::setw(14) << "SIZE" << "PATH\n";
    for (const auto& item : list.as_array()) {
      std::cout << std::left << std::setw(40) << item.get_string("id")
                << std::setw(18) << item.get_string("type")
                << std::setw(14) << item.get_int("zip_size")
                << item.get_string("zip_path") << '\n';
    }
    return 0;
  }
  return fail(kernel, "unknown backup action: " + action);
}

int cmd_java(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
    return fail(kernel, "java requires list|install");
  }
  const std::string& action = options.positional[1];
  if (action == "list") {
    UniqueString text(hmcsm_java_list(kernel));
    if (!text) return fail(kernel, "failed to list java runtimes");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    if (list.as_array().empty()) {
      std::cout << "no java runtimes\n";
      return 0;
    }
    std::cout << std::left << std::setw(8) << "MAJOR" << std::setw(18)
              << "VERSION" << "PATH\n";
    for (const auto& item : list.as_array()) {
      std::cout << std::left << std::setw(8) << item.get_int("major")
                << std::setw(18) << item.get_string("version")
                << item.get_string("path") << '\n';
    }
    return 0;
  }
  if (action == "install") {
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    const auto major = options.values.find("major");
    spec.set("major", hmcsm::json::Value(
                          major != options.values.end()
                              ? parse_int(major->second, "--major")
                              : static_cast<int64_t>(21)));
    for (const auto& [option, field] :
         {std::pair<const char*, const char*>{"os", "os"},
          std::pair<const char*, const char*>{"arch", "arch"},
          std::pair<const char*, const char*>{"vendor", "vendor"},
          std::pair<const char*, const char*>{"idempotency-key",
                                              "idempotency_key"}}) {
      const auto it = options.values.find(option);
      if (it != options.values.end()) {
        spec.set(field, hmcsm::json::Value(it->second));
      }
    }
    UniqueString text(hmcsm_java_install(kernel, spec.dump().c_str()));
    if (!text) return fail(kernel, "failed to submit java install");
    return report_job(kernel, options, text.get(),
                      options.flags.count("wait") != 0);
  }
  return fail(kernel, "unknown java action: " + action);
}

const hmcsm::json::Value* child(const hmcsm::json::Value& value,
                                const std::string& key) {
  return value.find(key);
}

double number_or(const hmcsm::json::Value* value, const std::string& key,
                 double def = 0.0) {
  if (value == nullptr || !value->is_object()) return def;
  const auto* found = value->find(key);
  return found != nullptr && found->is_number() ? found->as_number() : def;
}

void print_metrics_human(const hmcsm::json::Value& value) {
  std::cout << "instance: " << value.get_string("name") << " ("
            << value.get_string("instance_id") << ")\n"
            << "status:   " << value.get_string("status") << '\n';
  const auto* sample = child(value, "sample");
  if (sample == nullptr || !sample->is_object()) {
    std::cout << "sample:   unavailable\n";
    return;
  }
  const auto* tps = child(*sample, "tps");
  std::cout << "pid:      " << sample->get_int("pid") << '\n'
            << "alive:    " << (sample->get_bool("alive") ? "yes" : "no")
            << '\n'
            << "cpu:      " << number_or(sample, "cpu_percent") << " %\n"
            << "rss_mb:   "
            << (static_cast<double>(sample->get_int("rss_bytes")) /
                (1024.0 * 1024.0))
            << '\n'
            << "threads:  " << sample->get_int("threads") << '\n'
            << "uptime_s: " << sample->get_int("uptime_sec") << '\n'
            << "tps_1m:   " << number_or(tps, "tps_1m", -1) << '\n'
            << "mspt_1m:  " << number_or(tps, "mspt_1m", -1) << '\n';
}

int cmd_player(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 3) {
    return fail(kernel,
                "player requires a category (whitelist|ops|bans|ipbans|cache) "
                "and an instance ID");
  }
  const std::string& category = options.positional[1];
  const std::string& id = options.positional[2];

  static const std::map<std::string, std::string> cat_map = {
      {"whitelist", "whitelist"},
      {"ops", "ops"},
      {"bans", "banned_players"},
      {"ipbans", "banned_ips"},
      {"cache", "usercache"},
  };
  const auto cat_it = cat_map.find(category);
  if (cat_it == cat_map.end()) {
    return fail(kernel, "unknown player category: " + category);
  }
  const std::string cat = cat_it->second;

  const bool has_sub = options.positional.size() >= 4;
  const std::string sub = has_sub ? options.positional[3] : "";

  if (sub.empty()) {
    UniqueString text(
        hmcsm_instance_player_list(kernel, id.c_str(), cat.c_str()));
    if (!text) return fail(kernel, "failed to read " + category);
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    if (list.as_array().empty()) {
      std::cout << "no entries\n";
      return 0;
    }
    if (category == "whitelist" || category == "ops") {
      std::cout << std::left << std::setw(38) << "UUID" << std::setw(20)
                << "NAME";
      if (category == "ops") std::cout << std::setw(7) << "LEVEL";
      std::cout << '\n';
      for (const auto& e : list.as_array()) {
        std::cout << std::left << std::setw(38) << e.get_string("uuid")
                  << std::setw(20) << e.get_string("name");
        if (category == "ops") {
          std::cout << std::setw(7) << e.get_int("level", 4);
        }
        std::cout << '\n';
      }
      return 0;
    }
    if (category == "bans") {
      std::cout << std::left << std::setw(38) << "UUID" << std::setw(18)
                << "NAME" << std::setw(24) << "EXPIRES" << "REASON\n";
      for (const auto& e : list.as_array()) {
        std::cout << std::left << std::setw(38) << e.get_string("uuid")
                  << std::setw(18) << e.get_string("name") << std::setw(24)
                  << e.get_string("expires") << e.get_string("reason") << '\n';
      }
      return 0;
    }
    if (category == "ipbans") {
      std::cout << std::left << std::setw(20) << "IP" << std::setw(24)
                << "EXPIRES" << "REASON\n";
      for (const auto& e : list.as_array()) {
        std::cout << std::left << std::setw(20) << e.get_string("ip")
                  << std::setw(24) << e.get_string("expires")
                  << e.get_string("reason") << '\n';
      }
      return 0;
    }
    std::cout << std::left << std::setw(38) << "UUID" << std::setw(20)
              << "NAME" << "EXPIRES\n";
    for (const auto& e : list.as_array()) {
      std::cout << std::left << std::setw(38) << e.get_string("uuid")
                << std::setw(20) << e.get_string("name")
                << e.get_string("expiresOn") << '\n';
    }
    return 0;
  }

  if (category == "cache") {
    return fail(kernel, "cache is read-only");
  }
  if (sub != "add" && sub != "remove") {
    return fail(kernel, "player " + category + " supports add|remove");
  }

  hmcsm::json::Value spec = hmcsm::json::Value::object();
  if (sub == "add") {
    const size_t need = category == "ipbans" ? 5 : 6;
    if (options.positional.size() < need) {
      return fail(kernel,
                  "player " + category +
                      " add requires the identifier and a player name");
    }
    if (category == "whitelist") {
      spec.set("action", hmcsm::json::Value("whitelist_add"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
      spec.set("name", hmcsm::json::Value(options.positional[5]));
    } else if (category == "ops") {
      spec.set("action", hmcsm::json::Value("op_add"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
      spec.set("name", hmcsm::json::Value(options.positional[5]));
      const auto lv = options.values.find("level");
      if (lv != options.values.end()) {
        spec.set("level", hmcsm::json::Value(
                              static_cast<int64_t>(parse_int(lv->second, "level"))));
      }
    } else if (category == "bans") {
      spec.set("action", hmcsm::json::Value("ban_player"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
      spec.set("name", hmcsm::json::Value(options.positional[5]));
    } else if (category == "ipbans") {
      spec.set("action", hmcsm::json::Value("ban_ip"));
      spec.set("ip", hmcsm::json::Value(options.positional[4]));
    }
    const auto reason = options.values.find("reason");
    if (reason != options.values.end()) {
      spec.set("reason", hmcsm::json::Value(reason->second));
    }
    const auto expires = options.values.find("expires");
    if (expires != options.values.end()) {
      spec.set("expires", hmcsm::json::Value(expires->second));
    }
  } else {
    if (options.positional.size() < 5) {
      return fail(kernel, "player " + category + " remove requires an identifier");
    }
    if (category == "whitelist") {
      spec.set("action", hmcsm::json::Value("whitelist_remove"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
    } else if (category == "ops") {
      spec.set("action", hmcsm::json::Value("op_remove"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
    } else if (category == "bans") {
      spec.set("action", hmcsm::json::Value("unban_player"));
      spec.set("uuid", hmcsm::json::Value(options.positional[4]));
    } else if (category == "ipbans") {
      spec.set("action", hmcsm::json::Value("unban_ip"));
      spec.set("ip", hmcsm::json::Value(options.positional[4]));
    }
  }

  UniqueString text(
      hmcsm_instance_player_update(kernel, id.c_str(), spec.dump().c_str()));
  if (!text) return fail(kernel, "failed to update " + category);
  if (options.json) {
    std::cout << text.get() << '\n';
    return 0;
  }
  const auto list = hmcsm::json::Value::parse(text.get());
  std::cout << "ok - " << category << " now has " << list.as_array().size()
            << " entries\n";
  return 0;
}

int cmd_mod(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 3) {
    return fail(kernel, "mod requires list|install|enable|disable|delete and an instance ID");
  }
  const std::string& action = options.positional[1];
  const std::string& id = options.positional[2];
  if (action == "list") {
    UniqueString text(hmcsm_instance_mods(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to list mods");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    if (list.as_array().empty()) {
      std::cout << "no mods or plugins\n";
      return 0;
    }
    std::cout << std::left << std::setw(4) << "ON" << std::setw(8) << "KIND"
              << std::setw(36) << "FILE" << std::setw(24) << "NAME"
              << std::setw(14) << "VERSION" << "LOADER\n";
    for (const auto& item : list.as_array()) {
      const auto* meta = child(item, "metadata");
      std::cout << std::left << std::setw(4)
                << (item.get_bool("enabled") ? "yes" : "no") << std::setw(8)
                << item.get_string("kind") << std::setw(36)
                << item.get_string("file_name") << std::setw(24)
                << (meta != nullptr ? meta->get_string("name") : "")
                << std::setw(14)
                << (meta != nullptr ? meta->get_string("version") : "")
                << (meta != nullptr ? meta->get_string("loader") : "")
                << '\n';
    }
    return 0;
  }
  if (action == "install") {
    const auto url = options.values.find("url");
    if (url == options.values.end() || url->second.empty()) {
      return fail(kernel, "mod install requires --url");
    }
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    spec.set("url", hmcsm::json::Value(url->second));
    for (const auto& [option, field] :
         {std::pair<const char*, const char*>{"filename", "filename"},
          std::pair<const char*, const char*>{"kind", "kind"},
          std::pair<const char*, const char*>{"sha256", "sha256"},
          std::pair<const char*, const char*>{"idempotency-key",
                                              "idempotency_key"}}) {
      const auto it = options.values.find(option);
      if (it != options.values.end()) {
        spec.set(field, hmcsm::json::Value(it->second));
      }
    }
    UniqueString text(
        hmcsm_instance_mod_install(kernel, id.c_str(), spec.dump().c_str()));
    if (!text) return fail(kernel, "failed to submit mod install");
    return report_job(kernel, options, text.get(),
                      options.flags.count("wait") != 0);
  }
  if (action == "enable" || action == "disable" || action == "delete") {
    if (options.positional.size() < 4) {
      return fail(kernel, "mod " + action + " requires a file name");
    }
    const std::string& file = options.positional[3];
    if (action == "delete") {
      const int code = hmcsm_instance_mod_delete(kernel, id.c_str(), file.c_str());
      if (code != 0) return fail(kernel, "failed to delete mod", code);
      if (!options.json) std::cout << "deleted " << file << '\n';
      else std::cout << "{\"deleted\":true}\n";
      return 0;
    }
    UniqueString text(hmcsm_instance_mod_toggle(
        kernel, id.c_str(), file.c_str(), action == "enable" ? 1 : 0));
    if (!text) return fail(kernel, "failed to toggle mod");
    if (options.json) {
      std::cout << text.get() << '\n';
    } else {
      std::cout << (action == "enable" ? "enabled " : "disabled ") << file
                << '\n';
    }
    return 0;
  }
  return fail(kernel, "unknown mod action: " + action);
}

int cmd_perf(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
    return fail(kernel, "perf requires show|history|system");
  }
  const std::string& action = options.positional[1];
  if (action == "system") {
    UniqueString text(hmcsm_system_metrics(kernel));
    if (!text) return fail(kernel, "failed to read system metrics");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto value = hmcsm::json::Value::parse(text.get());
    const auto* load = child(value, "load");
    const auto* memory = child(value, "memory");
    const auto* disk = child(value, "disk");
    std::cout << "cpu_count: " << value.get_int("cpu_count") << '\n'
              << "load_1:    " << number_or(load, "load_1") << '\n'
              << "load_5:    " << number_or(load, "load_5") << '\n'
              << "load_15:   " << number_or(load, "load_15") << '\n'
              << "mem_used:  " << number_or(memory, "used_percent") << " %\n"
              << "disk_used: " << number_or(disk, "used_percent") << " % ("
              << (disk != nullptr ? disk->get_string("path") : "") << ")\n";
    const auto* instances = child(value, "instances");
    if (instances != nullptr && instances->is_array()) {
      for (const auto& item : instances->as_array()) {
        const auto* sample = child(item, "sample");
        const auto* tps = sample != nullptr ? child(*sample, "tps") : nullptr;
        std::cout << "  " << std::setw(28) << item.get_string("name")
                  << std::setw(10) << item.get_string("status")
                  << "cpu=" << number_or(sample, "cpu_percent")
                  << "% tps=" << number_or(tps, "tps_1m", -1) << '\n';
      }
    }
    return 0;
  }
  if (options.positional.size() < 3) {
    return fail(kernel, "perf " + action + " requires an instance ID");
  }
  const std::string& id = options.positional[2];
  if (action == "show") {
    UniqueString text(hmcsm_instance_metrics(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to read instance metrics");
    if (options.json) {
      std::cout << text.get() << '\n';
    } else {
      print_metrics_human(hmcsm::json::Value::parse(text.get()));
    }
    return 0;
  }
  if (action == "history") {
    int limit = 120;
    const auto found = options.values.find("limit");
    if (found != options.values.end()) {
      limit = parse_int(found->second, "--limit");
    }
    UniqueString text(hmcsm_instance_metrics_history(kernel, id.c_str(), limit));
    if (!text) return fail(kernel, "failed to read metrics history");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    std::cout << std::left << std::setw(15) << "TS" << std::setw(10)
              << "CPU%" << std::setw(12) << "RSS_MB" << "TPS_1M\n";
    for (const auto& item : list.as_array()) {
      const auto* tps = child(item, "tps");
      std::cout << std::left << std::setw(15) << item.get_int("ts_ms")
                << std::setw(10) << number_or(&item, "cpu_percent")
                << std::setw(12)
                << (static_cast<double>(item.get_int("rss_bytes")) /
                    (1024.0 * 1024.0))
                << number_or(tps, "tps_1m", -1) << '\n';
    }
    return 0;
  }
  return fail(kernel, "unknown perf action: " + action);
}

int cmd_watchdog(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
    return fail(kernel, "watchdog requires status|get|set");
  }
  const std::string& action = options.positional[1];
  if (action == "get") {
    UniqueString text(hmcsm_watchdog_get(kernel));
    if (!text) return fail(kernel, "failed to read watchdog config");
    std::cout << text.get() << '\n';
    return 0;
  }
  if (action == "set") {
    const auto body = options.values.find("body");
    if (body == options.values.end() || body->second.empty()) {
      return fail(kernel, "watchdog set requires --body JSON");
    }
    UniqueString text(hmcsm_watchdog_set(kernel, body->second.c_str()));
    if (!text) return fail(kernel, "failed to update watchdog config");
    if (options.json) {
      std::cout << text.get() << '\n';
    } else {
      std::cout << "watchdog config updated\n" << text.get() << '\n';
    }
    return 0;
  }
  if (action == "status") {
    UniqueString text(hmcsm_watchdog_status(kernel));
    if (!text) return fail(kernel, "failed to read watchdog status");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto value = hmcsm::json::Value::parse(text.get());
    const auto* config = child(value, "config");
    std::cout << "enabled:           "
              << (config != nullptr && config->get_bool("enabled") ? "yes"
                                                                   : "no")
              << '\n'
              << "auto_restart:      "
              << (config != nullptr
                      ? config->get_bool("auto_restart_on_crash") ? "yes" : "no"
                      : "no")
              << '\n'
              << "min_tps:           " << number_or(config, "min_tps", 0)
              << '\n';
    const auto* instances = child(value, "instances");
    if (instances != nullptr && instances->is_array()) {
      for (const auto& item : instances->as_array()) {
        std::cout << "  " << std::setw(28) << item.get_string("name")
                  << std::setw(10) << item.get_string("status") << " crashes="
                  << item.get_int("crashes_in_window")
                  << " strikes=" << item.get_int("low_tps_strikes")
                  << " pending_restart="
                  << (item.get_bool("pending_restart") ? "yes" : "no") << '\n';
      }
    }
    return 0;
  }
  return fail(kernel, "unknown watchdog action: " + action);
}

std::string remote_value(const Options& options, const std::string& name) {
  const auto found = options.values.find(name);
  if (found != options.values.end() && !found->second.empty()) {
    return found->second;
  }
  const char* env = std::getenv(name == "token" ? "HMCSM_REMOTE_TOKEN"
                                                : "HMCSM_REMOTE_URL");
  return env != nullptr ? std::string(env) : std::string();
}

int cmd_api(const Options& options) {
  std::string method = "GET";
  std::string path;
  if (options.positional.size() == 2) {
    path = options.positional[1];
  } else if (options.positional.size() >= 3) {
    method = options.positional[1];
    path = options.positional[2];
  } else {
    std::cerr << "error: api requires METHOD and PATH\n";
    return 1;
  }
  for (auto& ch : method) ch = static_cast<char>(std::toupper(ch));

  std::string base = remote_value(options, "remote");
  std::string token = remote_value(options, "token");
  const std::string config_path = options.data_dir + "/remote.json";
  std::error_code ec;
  if ((base.empty() || token.empty()) && std::filesystem::exists(config_path, ec) &&
      !ec) {
    try {
      const auto value = hmcsm::json::Value::parse(
          hmcsm::read_file_contents(config_path));
      if (base.empty()) {
        const std::string listen = value.get_string("listen");
        if (!listen.empty()) base = "http://" + listen;
      }
      if (token.empty()) token = value.get_string("token");
    } catch (const std::exception&) {
    }
  }
  if (base.empty()) {
    std::cerr << "error: remote endpoint required (--remote or remote.json)\n";
    return 1;
  }
  while (!base.empty() && base.back() == '/') base.pop_back();
  if (path.empty() || path[0] != '/') path = "/" + path;

  std::vector<std::string> headers;
  if (!token.empty()) headers.push_back("Authorization: Bearer " + token);
  std::string body;
  const auto body_option = options.values.find("body");
  if (body_option != options.values.end()) body = body_option->second;
  if (!body.empty()) headers.push_back("Content-Type: application/json");

  try {
    hmcsm::HttpClient http;
    const auto response =
        http.request(method, base + path, body, headers, 60);
    if (!response.body.empty()) {
      std::cout << response.body;
      if (response.body.back() != '\n') std::cout << '\n';
    }
    return response.status >= 400 ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "error: remote request failed: " << error.what() << '\n';
    return 7;
  }
}

static void print_qr(const std::string& text) {
  const std::string cmd = "qrencode -t ANSIUTF8 '" + text + "' 2>/dev/null";
  FILE* pipe = popen(cmd.c_str(), "r");
  if (pipe == nullptr) return;
  char buffer[1024];
  while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
    std::cout << buffer;
  }
  pclose(pipe);
}

int cmd_pairing_devices(hmcsm_kernel* kernel, const Options& options) {
  UniqueString text(hmcsm_pairing_devices(kernel));
  if (!text) return fail(kernel, "failed to list paired devices");
  if (options.json) {
    std::cout << text.get() << '\n';
    return 0;
  }
  const auto list = hmcsm::json::Value::parse(text.get());
  if (list.as_array().empty()) {
    std::cout << "no paired devices\n";
    return 0;
  }
  std::cout << std::left << std::setw(28) << "DEVICE_ID" << std::setw(22) << "NAME"
            << std::setw(10) << "TRUSTED" << std::setw(10) << "REVOKED"
            << "LAST_SEEN\n";
  for (const auto& item : list.as_array()) {
    std::cout << std::left << std::setw(28) << item.get_string("device_id")
              << std::setw(22) << item.get_string("name") << std::setw(10)
              << (item.get_bool("trusted", false) ? "yes" : "no")
              << std::setw(10)
              << (item.get_bool("revoked", false) ? "yes" : "no")
              << item.get_int("last_seen") << '\n';
  }
  return 0;
}

int cmd_pair(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
    return fail(kernel, "pair requires create|exchange|devices|revoke");
  }
  const std::string& action = options.positional[1];
  if (action == "create") {
    int ttl = 600;
    const auto ttl_opt = options.values.find("ttl");
    if (ttl_opt != options.values.end()) {
      ttl = parse_int(ttl_opt->second, "--ttl");
    }
    std::string name = "cli-client";
    const auto name_opt = options.values.find("name");
    if (name_opt != options.values.end()) name = name_opt->second;
    UniqueString text(hmcsm_pairing_create(kernel, name.c_str(), ttl));
    if (!text) return fail(kernel, "failed to create pairing code");
    const auto value = hmcsm::json::Value::parse(text.get());
    if (options.json) {
      std::cout << value.dump() << '\n';
      return 0;
    }
    std::cout << "pairing code: " << value.get_string("code") << '\n'
              << "expires_at:   " << value.get_int("expires_at") << '\n'
              << "pairing_url:  " << value.get_string("pairing_url") << '\n';
    if (options.flags.count("qr")) print_qr(value.get_string("pairing_url"));
    return 0;
  }
  if (action == "exchange") {
    if (options.positional.size() < 3) {
      return fail(kernel, "pair exchange requires CODE");
    }
    const std::string& code = options.positional[2];
    std::string name = "client";
    const auto name_opt = options.values.find("name");
    if (name_opt != options.values.end()) name = name_opt->second;
    UniqueString text(
        hmcsm_pairing_exchange(kernel, code.c_str(), name.c_str()));
    if (!text) return fail(kernel, "failed to exchange pairing code");
    const auto value = hmcsm::json::Value::parse(text.get());
    if (options.json) {
      std::cout << value.dump() << '\n';
      return 0;
    }
    std::cout << "device_id: " << value.get_string("device_id") << '\n'
              << "token:     " << value.get_string("token") << '\n'
              << "(token is shown only once — store it securely)\n";
    return 0;
  }
  if (action == "devices") return cmd_pairing_devices(kernel, options);
  if (action == "revoke") {
    if (options.positional.size() < 3) {
      return fail(kernel, "pair revoke requires DEVICE_ID");
    }
    const int code =
        hmcsm_pairing_revoke(kernel, options.positional[2].c_str());
    if (code != 0) return fail(kernel, "failed to revoke device", code);
    if (options.json) {
      std::cout << "{\"revoked\":\"" << options.positional[2] << "\"}\n";
    } else {
      std::cout << "revoked " << options.positional[2] << '\n';
    }
    return 0;
  }
  return fail(kernel, "unknown pair action: " + action);
}

int cmd_doctor(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
    return fail(kernel, "doctor requires an instance ID");
  }
  const std::string& id = options.positional[1];
  if (options.flags.count("fix") != 0) {
    const auto rule_opt = options.values.find("rule");
    const std::string rule =
        rule_opt != options.values.end() ? rule_opt->second : std::string();
    UniqueString text(
        hmcsm_instance_doctor_fix(kernel, id.c_str(), rule.c_str()));
    if (!text) return fail(kernel, "failed to apply diagnostics fix");
    const auto value = hmcsm::json::Value::parse(text.get());
    if (options.json) {
      std::cout << value.dump() << '\n';
      return 0;
    }
    const auto* applied = value.find("applied");
    const size_t count =
        applied != nullptr && applied->is_array() ? applied->as_array().size() : 0;
    std::cout << "applied " << count << " fix(es)\n";
    const auto* findings = value.find("findings");
    if (findings != nullptr && findings->is_array()) {
      for (const auto& item : findings->as_array()) {
        std::cout << "  [remaining] " << item.get_string("rule") << ": "
                  << item.get_string("message") << '\n';
      }
    }
    return 0;
  }

  UniqueString text(hmcsm_instance_doctor(kernel, id.c_str()));
  if (!text) return fail(kernel, "failed to scan instance");
  const auto findings = hmcsm::json::Value::parse(text.get());
  if (options.json) {
    std::cout << findings.dump() << '\n';
    return 0;
  }
  if (!findings.is_array() || findings.as_array().empty()) {
    std::cout << "no issues found\n";
    return 0;
  }
  for (const auto& item : findings.as_array()) {
    std::cout << "[" << item.get_string("severity") << "] "
              << item.get_string("rule") << ": " << item.get_string("message");
    if (item.get_bool("fixable")) std::cout << " (fixable)";
    std::cout << '\n';
  }
  return 0;
}

int cmd_serve(hmcsm_kernel* kernel, const Options& options) {
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  const auto listen = options.values.find("listen");
  spec.set("listen", hmcsm::json::Value(
                         listen != options.values.end() ? listen->second
                                                        : std::string("127.0.0.1:8765")));
  const auto token = options.values.find("token");
  if (token != options.values.end()) {
    spec.set("token", hmcsm::json::Value(token->second));
  }
  const auto webui = options.values.find("webui");
  const char* webui_env = std::getenv("HMCSM_WEBUI_DIR");
  if (webui != options.values.end()) {
    spec.set("webui", hmcsm::json::Value(webui->second));
  } else if (webui_env != nullptr && webui_env[0] != '\0') {
    spec.set("webui", hmcsm::json::Value(std::string(webui_env)));
  }
  spec.set("static", hmcsm::json::Value(options.flags.count("no-static") == 0));
  if (options.flags.count("tls")) {
    spec.set("tls", hmcsm::json::Value(true));
    const auto cert = options.values.find("cert");
    const auto key = options.values.find("key");
    if (cert != options.values.end() && key != options.values.end()) {
      spec.set("cert_path", hmcsm::json::Value(cert->second));
      spec.set("key_path", hmcsm::json::Value(key->second));
    }
  }

  UniqueString text(hmcsm_remote_start(kernel, spec.dump().c_str()));
  if (!text) return fail(kernel, "failed to start remote API");
  const auto value = hmcsm::json::Value::parse(text.get());
  if (options.json) {
    std::cout << value.dump() << '\n';
  } else {
    std::cout << "listen:  " << value.get_string("listen") << '\n'
              << "token:   " << value.get_string("token") << '\n';
    if (value.get_bool("tls", false)) std::cout << "tls:     enabled\n";
    const std::string webui_dir = value.get_string("webui_dir");
    if (!webui_dir.empty()) std::cout << "webui:   " << webui_dir << '\n';
    std::cout << "press Ctrl-C to stop\n";
  }
  std::cout.flush();

  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);
  while (g_signal_count == 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  hmcsm_remote_stop(kernel);
  return 0;
}

int cmd_job(hmcsm_kernel* kernel, const Options& options) {  if (options.positional.size() < 2) {
    return fail(kernel, "job requires list|get|cancel");
  }
  const std::string& action = options.positional[1];
  if (action == "list") {
    UniqueString text(hmcsm_job_list(kernel));
    if (!text) return fail(kernel, "failed to list jobs");
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
    const auto list = hmcsm::json::Value::parse(text.get());
    if (list.as_array().empty()) {
      std::cout << "no jobs\n";
      return 0;
    }
    std::cout << std::left << std::setw(40) << "ID" << std::setw(24) << "TYPE"
              << std::setw(12) << "STATUS" << "TARGET\n";
    for (const auto& item : list.as_array()) {
      std::cout << std::left << std::setw(40) << item.get_string("id")
                << std::setw(24) << item.get_string("type") << std::setw(12)
                << item.get_string("status") << item.get_string("target")
                << '\n';
    }
    return 0;
  }
  if (options.positional.size() < 3) {
    return fail(kernel, "job " + action + " requires a job ID");
  }
  const std::string& id = options.positional[2];
  if (action == "get") {
    UniqueString text(hmcsm_job_get(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to get job");
    if (options.json) {
      std::cout << text.get() << '\n';
    } else {
      print_job_human(hmcsm::json::Value::parse(text.get()));
    }
    return 0;
  }
  if (action == "cancel") {
    const int code = hmcsm_job_cancel(kernel, id.c_str());
    if (code != 0) return fail(kernel, "failed to cancel job", code);
    if (!options.json) std::cout << "canceled " << id << '\n';
    else std::cout << "{\"canceled\":true}\n";
    return 0;
  }
  return fail(kernel, "unknown job action: " + action);
}

int cmd_instance_action(hmcsm_kernel* kernel, const Options& options,
                        const std::string& action) {
  if (options.positional.size() < 3) {
    return fail(kernel, "instance " + action + " requires an instance ID");
  }
  const std::string& id = options.positional[2];
  if (action == "start") {
    return cmd_instance_start_attached(kernel, options, id);
  } else if (action == "stop") {
    const int force = options.flags.count("force") != 0 ? 1 : 0;
    const int code = hmcsm_instance_stop(kernel, id.c_str(), force);
    if (code != 0) return fail(kernel, "failed to stop " + id, code);
  } else if (action == "delete") {
    const int code = hmcsm_instance_delete(kernel, id.c_str());
    if (code != 0) return fail(kernel, "failed to delete " + id, code);
    if (!options.json) std::cout << "deleted " << id << '\n';
    else std::cout << "{\"deleted\":\"" << id << "\"}\n";
    return 0;
  } else if (action == "attach") {
    UniqueString text(hmcsm_instance_attach(kernel, id.c_str()));
    if (!text) return fail(kernel, "failed to attach " + id);
    if (options.json) {
      std::cout << text.get() << '\n';
      return 0;
    }
  } else {
    return fail(kernel, "unknown instance action: " + action);
  }
  const auto value = instance_json(kernel, id);
  if (options.json) {
    std::cout << value.dump() << '\n';
  } else {
    print_instance_human(value);
  }
  return 0;
}

int run(int argc, char** argv) {
  Options options = parse_options(argc, argv);
  if (options.help || options.positional.empty()) {
    print_usage();
    return options.help ? 0 : 1;
  }

  const std::string command = options.positional[0];
  if (command == "version") {
    std::cout << "HMCSM " << hmcsm_version_string() << " (ABI "
              << hmcsm_abi_version() << ")\n";
    return 0;
  }
  if (command == "api") return cmd_api(options);

  hmcsm_kernel* kernel = hmcsm_kernel_create(options.data_dir.c_str());
  if (kernel == nullptr) {
    std::cerr << "error: failed to initialize kernel at " << options.data_dir
              << '\n';
    return 6;
  }
  struct Guard {
    hmcsm_kernel* kernel;
    ~Guard() { hmcsm_kernel_destroy(kernel); }
  } guard{kernel};

  if (std::getenv("HMCSM_LOG_LEVEL") == nullptr) {
    hmcsm_kernel_set_console_log_level(kernel, "warn");
  }

  if (command == "instance") {
    if (options.positional.size() < 2) {
      return fail(kernel, "instance subcommand is required");
    }
    const std::string& action = options.positional[1];
    if (action == "list") return cmd_instance_list(kernel, options);
    if (action == "create") return cmd_instance_create(kernel, options);
    if (action == "create-from-source") {
      return cmd_create_from_source(kernel, options);
    }
    if (action == "send") return cmd_console_send(kernel, options);
    if (action == "get" || action == "status") {
      if (options.positional.size() < 3) {
        return fail(kernel, "instance " + action + " requires an instance ID");
      }
      UniqueString text(
          hmcsm_instance_get(kernel, options.positional[2].c_str()));
      if (!text) return fail(kernel, "failed to get instance");
      if (options.json) {
        std::cout << text.get() << '\n';
      } else {
        print_instance_human(hmcsm::json::Value::parse(text.get()));
      }
      return 0;
    }
    if (action == "start" || action == "stop" || action == "delete" ||
        action == "attach") {
      return cmd_instance_action(kernel, options, action);
    }
    return fail(kernel, "unknown instance subcommand: " + action);
  }

  if (command == "download") return cmd_download(kernel, options);
  if (command == "config") return cmd_config(kernel, options);
  if (command == "file") return cmd_file(kernel, options);
  if (command == "backup") return cmd_backup(kernel, options);
  if (command == "java") return cmd_java(kernel, options);
  if (command == "job") return cmd_job(kernel, options);
  if (command == "mod") return cmd_mod(kernel, options);
  if (command == "player") return cmd_player(kernel, options);
  if (command == "perf") return cmd_perf(kernel, options);
  if (command == "watchdog") return cmd_watchdog(kernel, options);
  if (command == "pair") return cmd_pair(kernel, options);
  if (command == "device") return cmd_pairing_devices(kernel, options);
  if (command == "doctor") return cmd_doctor(kernel, options);
  if (command == "serve") return cmd_serve(kernel, options);

  if (command == "logs") {
    if (options.positional.size() < 2) {
      return fail(kernel, "logs requires an instance ID");
    }
    int lines = 100;
    const auto lines_option = options.values.find("lines");
    if (lines_option != options.values.end()) {
      lines = parse_int(lines_option->second, "--lines");
    }
    UniqueString text(
        hmcsm_instance_logs(kernel, options.positional[1].c_str(), lines));
    if (!text) return fail(kernel, "failed to read logs");
    if (text.get()[0] != '\0') {
      std::cout << text.get() << '\n';
    }
    return 0;
  }

  return fail(kernel, "unknown command: " + command);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}
