#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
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
    "from", "idempotency-key", "priority", "major", "vendor"};
const std::set<std::string> kFlagOptions = {"json", "force", "autostart",
                                            "wait", "help"};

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
      << "HMCSM 0.1.0 - Minecraft server manager (M1 single-node slice)\n\n"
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

int cmd_job(hmcsm_kernel* kernel, const Options& options) {
  if (options.positional.size() < 2) {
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
    if (action == "start" || action == "stop" || action == "delete") {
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
