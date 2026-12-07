#include "core/performance.h"

#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>
#include <vector>

#include "core/common.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

double parse_double_at(const std::string& text, size_t* pos) {
  const char* start = text.c_str() + *pos;
  while (*start != '\0' &&
         !std::isdigit(static_cast<unsigned char>(*start)) &&
         *start != '-' && *start != '+' && *start != '.') {
    ++start;
  }
  char* end = nullptr;
  const double value = std::strtod(start, &end);
  if (end == start) return -1.0;
  *pos = static_cast<size_t>(end - text.c_str());
  return value;
}

bool parse_three(const std::string& text, size_t start, double* a, double* b,
                 double* c) {
  size_t pos = start;
  const double first = parse_double_at(text, &pos);
  if (first < 0.0) return false;
  const double second = parse_double_at(text, &pos);
  if (second < 0.0) return false;
  const double third = parse_double_at(text, &pos);
  if (third < 0.0) return false;
  *a = first;
  *b = second;
  *c = third;
  return true;
}

std::string lower_copy(const std::string& text) {
  std::string out = text;
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return out;
}

int64_t disk_total(const std::string& path, int64_t* free_bytes) {
  struct statvfs info {};
  if (statvfs(path.c_str(), &info) != 0) {
    *free_bytes = 0;
    return 0;
  }
  *free_bytes = static_cast<int64_t>(info.f_bavail) *
                static_cast<int64_t>(info.f_frsize);
  return static_cast<int64_t>(info.f_blocks) *
         static_cast<int64_t>(info.f_frsize);
}

}  // namespace

json::Value TpsReading::to_json() const {
  json::Value value = json::Value::object();
  value.set("tps_1m", json::Value(tps_1m));
  value.set("tps_5m", json::Value(tps_5m));
  value.set("tps_15m", json::Value(tps_15m));
  value.set("mspt_1m", json::Value(mspt_1m));
  value.set("mspt_5m", json::Value(mspt_5m));
  value.set("mspt_15m", json::Value(mspt_15m));
  value.set("last_overload_ms", json::Value(last_overload_ms));
  value.set("last_overload_ticks", json::Value(last_overload_ticks));
  value.set("updated_at", json::Value(updated_at));
  return value;
}

json::Value MetricSample::to_json() const {
  json::Value value = json::Value::object();
  value.set("ts_ms", json::Value(ts_ms));
  value.set("alive", json::Value(alive));
  value.set("pid", json::Value(pid));
  value.set("cpu_percent", json::Value(cpu_percent));
  value.set("rss_bytes", json::Value(rss_bytes));
  value.set("threads", json::Value(threads));
  value.set("uptime_sec", json::Value(uptime_sec));
  value.set("open_fds", json::Value(open_fds));
  value.set("disk_total_bytes", json::Value(disk_total_bytes));
  value.set("disk_free_bytes", json::Value(disk_free_bytes));
  value.set("tps", tps.to_json());
  return value;
}

json::Value SystemMetrics::to_json() const {
  json::Value value = json::Value::object();
  value.set("ts_ms", json::Value(ts_ms));
  value.set("cpu_count", json::Value(cpu_count));
  json::Value load = json::Value::object();
  load.set("load_1", json::Value(load_1));
  load.set("load_5", json::Value(load_5));
  load.set("load_15", json::Value(load_15));
  value.set("load", std::move(load));
  json::Value memory = json::Value::object();
  memory.set("total_bytes", json::Value(memory_total_bytes));
  memory.set("available_bytes", json::Value(memory_available_bytes));
  memory.set("used_percent",
             json::Value(memory_total_bytes > 0
                             ? 100.0 *
                                   static_cast<double>(memory_total_bytes -
                                                       memory_available_bytes) /
                                   static_cast<double>(memory_total_bytes)
                             : 0.0));
  value.set("memory", std::move(memory));
  json::Value disk = json::Value::object();
  disk.set("path", json::Value(disk_path));
  disk.set("total_bytes", json::Value(disk_total_bytes));
  disk.set("free_bytes", json::Value(disk_free_bytes));
  disk.set("used_percent",
           json::Value(disk_total_bytes > 0
                           ? 100.0 *
                                 static_cast<double>(disk_total_bytes -
                                                     disk_free_bytes) /
                                 static_cast<double>(disk_total_bytes)
                           : 0.0));
  value.set("disk", std::move(disk));
  value.set("uptime_sec", json::Value(uptime_sec));
  return value;
}

PerformanceMonitor::PerformanceMonitor(std::string data_dir,
                                       InstanceRegistry& registry,
                                       Logger& logger, EventBus& bus,
                                       int interval_ms, bool background)
    : data_dir_(std::move(data_dir)),
      registry_(registry),
      logger_(logger),
      bus_(bus),
      interval_ms_(interval_ms > 100 ? interval_ms : 100) {
  refresh_system();
  if (background) {
    worker_ = std::thread([this] { loop(); });
  }
}

PerformanceMonitor::~PerformanceMonitor() { stop(); }

void PerformanceMonitor::start() {
  std::lock_guard<std::mutex> lock(loop_mu_);
  if (worker_.joinable()) return;
  stopping_ = false;
  worker_ = std::thread([this] { loop(); });
}

void PerformanceMonitor::stop() {
  {
    std::lock_guard<std::mutex> lock(loop_mu_);
    if (stopping_) return;
    stopping_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void PerformanceMonitor::loop() {
  while (true) {
    {
      std::unique_lock<std::mutex> lock(loop_mu_);
      cv_.wait_for(lock, std::chrono::milliseconds(interval_ms_),
                   [this] { return stopping_; });
      if (stopping_) return;
    }
    try {
      sample_now();
    } catch (const std::exception& error) {
      logger_.log(LogLevel::Warn, "performance", "sampling failed", [&] {
        json::Value fields = json::Value::object();
        fields.set("error", json::Value(error.what()));
        return fields;
      }());
    }
  }
}

bool PerformanceMonitor::parse_proc_stat(const std::string& text,
                                         ProcStat* out) {
  const auto close = text.rfind(')');
  if (close == std::string::npos || close + 2 >= text.size()) return false;
  std::istringstream stream(text.substr(close + 2));
  std::vector<std::string> fields;
  std::string token;
  while (stream >> token) fields.push_back(token);
  // fields[0] 是第 3 个字段 state；utime/stime 为第 14/15 字段。
  if (fields.size() < 22) return false;
  try {
    const long ticks = sysconf(_SC_CLK_TCK);
    const double clock = ticks > 0 ? static_cast<double>(ticks) : 100.0;
    out->cpu_seconds =
        (std::stod(fields[11]) + std::stod(fields[12])) / clock;
    out->threads = std::stoi(fields[17]);
    out->start_ticks = std::stoll(fields[19]);
    out->rss_pages = std::stoll(fields[21]);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

bool PerformanceMonitor::parse_meminfo(const std::string& text, int64_t* total,
                                       int64_t* available) {
  int64_t total_kb = -1;
  int64_t available_kb = -1;
  int64_t free_kb = -1;
  size_t pos = 0;
  while (pos <= text.size()) {
    const auto end = text.find('\n', pos);
    const std::string line =
        text.substr(pos, end == std::string::npos ? std::string::npos
                                                  : end - pos);
    pos = end == std::string::npos ? text.size() + 1 : end + 1;
    std::istringstream stream(line);
    std::string key;
    int64_t value = 0;
    stream >> key >> value;
    if (key == "MemTotal:") total_kb = value;
    if (key == "MemAvailable:") available_kb = value;
    if (key == "MemFree:") free_kb = value;
  }
  if (total_kb < 0) return false;
  if (available_kb < 0) available_kb = free_kb >= 0 ? free_kb : 0;
  *total = total_kb * 1024;
  *available = available_kb * 1024;
  return true;
}

bool PerformanceMonitor::parse_loadavg(const std::string& text, double* load_1,
                                       double* load_5, double* load_15) {
  std::istringstream stream(text);
  return static_cast<bool>(stream >> *load_1 >> *load_5 >> *load_15);
}

TpsReading PerformanceMonitor::parse_console_line(const std::string& line) {
  TpsReading reading;
  const std::string lower = lower_copy(line);
  const auto parse_label = [&](const std::string& label, double* a, double* b,
                               double* c) {
    const auto at = lower.find(label);
    if (at == std::string::npos) return false;
    const auto colon = lower.find(':', at + label.size());
    if (colon == std::string::npos) return false;
    return parse_three(line, colon + 1, a, b, c);
  };
  bool parsed = false;
  if (parse_label("mspt from last 1m, 5m, 15m", &reading.mspt_1m,
                  &reading.mspt_5m, &reading.mspt_15m)) {
    parsed = true;
  }
  if (parse_label("tps from last 1m, 5m, 15m", &reading.tps_1m,
                  &reading.tps_5m, &reading.tps_15m)) {
    parsed = true;
  }
  if (!parsed) {
    const auto at = lower.find("tps:");
    if (at != std::string::npos) {
      parsed = parse_three(line, at + 4, &reading.tps_1m, &reading.tps_5m,
                           &reading.tps_15m);
    }
  }
  if (lower.find("can't keep up") != std::string::npos) {
    size_t pos = 0;
    const auto running = lower.find("running", pos);
    if (running != std::string::npos) {
      const auto ms = lower.find("ms", running);
      if (ms != std::string::npos) {
        reading.last_overload_ms =
            std::strtoll(line.c_str() + running + 7, nullptr, 10);
      }
    }
    const auto behind = lower.find("ticks behind");
    if (behind != std::string::npos) {
      std::string prefix = line.substr(0, behind);
      while (!prefix.empty() && (prefix.back() == ' ' || prefix.back() == '\t' ||
                                 prefix.back() == '\r')) {
        prefix.pop_back();
      }
      const auto space = prefix.find_last_of(' ');
      if (space != std::string::npos) {
        reading.last_overload_ticks =
            std::strtoll(prefix.c_str() + space + 1, nullptr, 10);
      }
    }
    parsed = true;
  }
  if (parsed) reading.updated_at = now_ms();
  return reading;
}

void PerformanceMonitor::record_console(const std::string& instance_id,
                                        const std::string& line) {
  const TpsReading parsed = parse_console_line(line);
  if (parsed.updated_at == 0) return;
  std::lock_guard<std::mutex> lock(mu_);
  TpsReading& stored = tps_[instance_id];
  if (parsed.tps_1m >= 0.0) {
    stored.tps_1m = parsed.tps_1m;
    stored.tps_5m = parsed.tps_5m;
    stored.tps_15m = parsed.tps_15m;
  }
  if (parsed.mspt_1m >= 0.0) {
    stored.mspt_1m = parsed.mspt_1m;
    stored.mspt_5m = parsed.mspt_5m;
    stored.mspt_15m = parsed.mspt_15m;
  }
  if (parsed.last_overload_ms > 0) {
    stored.last_overload_ms = parsed.last_overload_ms;
  }
  if (parsed.last_overload_ticks > 0) {
    stored.last_overload_ticks = parsed.last_overload_ticks;
  }
  stored.updated_at = parsed.updated_at;
  const auto latest = latest_.find(instance_id);
  if (latest != latest_.end()) latest->second.tps = stored;
}

int64_t PerformanceMonitor::read_uptime_seconds() {
  try {
    const std::string text = read_file_contents("/proc/uptime");
    std::istringstream stream(text);
    double seconds = 0.0;
    stream >> seconds;
    return static_cast<int64_t>(seconds);
  } catch (const std::exception&) {
    return 0;
  }
}

int64_t PerformanceMonitor::count_open_fds(int64_t pid) {
  const fs::path directory =
      fs::path("/proc") / std::to_string(pid) / "fd";
  std::error_code ec;
  if (!fs::is_directory(directory, ec)) return -1;
  int64_t count = 0;
  for (auto it = fs::directory_iterator(directory, ec);
       !ec && it != fs::directory_iterator(); it.increment(ec)) {
    ++count;
  }
  return ec ? -1 : count;
}

void PerformanceMonitor::refresh_system() {
  SystemMetrics metrics;
  metrics.ts_ms = now_ms();
  const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  metrics.cpu_count = cpus > 0 ? static_cast<int>(cpus) : 1;
  try {
    const std::string load = read_file_contents("/proc/loadavg");
    parse_loadavg(load, &metrics.load_1, &metrics.load_5, &metrics.load_15);
  } catch (const std::exception&) {
  }
  try {
    const std::string meminfo = read_file_contents("/proc/meminfo");
    parse_meminfo(meminfo, &metrics.memory_total_bytes,
                  &metrics.memory_available_bytes);
  } catch (const std::exception&) {
  }
  metrics.uptime_sec = read_uptime_seconds();
  metrics.disk_path = data_dir_;
  metrics.disk_total_bytes =
      disk_total(data_dir_, &metrics.disk_free_bytes);
  std::lock_guard<std::mutex> lock(mu_);
  system_ = metrics;
}

MetricSample PerformanceMonitor::sample_instance(const Instance& instance) {
  MetricSample sample;
  sample.ts_ms = now_ms();
  sample.pid = instance.pid;
  sample.disk_total_bytes =
      disk_total(instance.root_dir, &sample.disk_free_bytes);
  if (instance.pid <= 0 || (instance.status != "running" &&
                            instance.status != "starting" &&
                            instance.status != "stopping")) {
    return sample;
  }

  ProcStat stat;
  try {
    const std::string text =
        read_file_contents("/proc/" + std::to_string(instance.pid) + "/stat");
    if (!parse_proc_stat(text, &stat)) return sample;
  } catch (const std::exception&) {
    return sample;
  }

  sample.alive = true;
  sample.rss_bytes = stat.rss_pages * static_cast<int64_t>(sysconf(_SC_PAGESIZE));
  sample.threads = stat.threads;
  sample.open_fds = count_open_fds(instance.pid);
  const int64_t uptime = read_uptime_seconds();
  const long ticks = sysconf(_SC_CLK_TCK);
  const double start_seconds =
      stat.start_ticks / (ticks > 0 ? static_cast<double>(ticks) : 100.0);
  sample.uptime_sec =
      std::max<int64_t>(0, uptime - static_cast<int64_t>(start_seconds));

  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto found = cpu_.find(instance.id);
    if (found != cpu_.end() && found->second.pid == instance.pid &&
        sample.ts_ms > found->second.ts_ms) {
      const double elapsed =
          static_cast<double>(sample.ts_ms - found->second.ts_ms) / 1000.0;
      const double used = stat.cpu_seconds - found->second.cpu_seconds;
      sample.cpu_percent = elapsed > 0.0 ? (used / elapsed) * 100.0 : -1.0;
    }
    CpuCursor& cursor = cpu_[instance.id];
    cursor.pid = instance.pid;
    cursor.cpu_seconds = stat.cpu_seconds;
    cursor.ts_ms = sample.ts_ms;
  }
  return sample;
}

void PerformanceMonitor::sample_now() {
  refresh_system();
  const std::vector<Instance> instances = registry_.list();
  std::vector<std::pair<std::string, MetricSample>> samples;
  samples.reserve(instances.size());
  for (const auto& instance : instances) {
    samples.emplace_back(instance.id, sample_instance(instance));
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [id, sample] : samples) {
      const auto found = tps_.find(id);
      if (found != tps_.end()) sample.tps = found->second;
      latest_[id] = sample;
      auto& deque = history_[id];
      deque.push_back(sample);
      while (deque.size() > kHistoryLimit) deque.pop_front();
    }
  }

  for (const auto& [id, sample] : samples) {
    Event event;
    event.type = "instance.metrics";
    event.instance_id = id;
    event.level = "debug";
    event.payload = sample.to_json();
    bus_.publish(std::move(event));
  }
}

json::Value PerformanceMonitor::latest(const std::string& instance_id) {
  const Instance instance = registry_.require(instance_id);
  std::optional<MetricSample> sample;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto found = latest_.find(instance_id);
    if (found != latest_.end()) sample = found->second;
  }
  json::Value value = json::Value::object();
  value.set("instance_id", json::Value(instance.id));
  value.set("name", json::Value(instance.name));
  value.set("status", json::Value(instance.status));
  value.set("sample", sample.has_value() ? sample->to_json()
                                         : json::Value(nullptr));
  return value;
}

json::Value PerformanceMonitor::history(const std::string& instance_id,
                                        size_t limit) {
  registry_.require(instance_id);
  if (limit == 0 || limit > kHistoryLimit) limit = kHistoryLimit;
  json::Value array = json::Value::array();
  std::lock_guard<std::mutex> lock(mu_);
  const auto found = history_.find(instance_id);
  if (found == history_.end()) return array;
  const auto& deque = found->second;
  const size_t start = deque.size() > limit ? deque.size() - limit : 0;
  for (size_t i = start; i < deque.size(); ++i) {
    array.push_back(deque[i].to_json());
  }
  return array;
}

std::optional<MetricSample> PerformanceMonitor::latest_sample(
    const std::string& instance_id) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto found = latest_.find(instance_id);
  if (found == latest_.end()) return std::nullopt;
  return found->second;
}

json::Value PerformanceMonitor::system() {
  const std::vector<Instance> instances = registry_.list();
  json::Value value = json::Value::object();
  {
    std::lock_guard<std::mutex> lock(mu_);
    value = system_.to_json();
    json::Value list = json::Value::array();
    for (const auto& instance : instances) {
      json::Value item = json::Value::object();
      item.set("instance_id", json::Value(instance.id));
      item.set("name", json::Value(instance.name));
      item.set("status", json::Value(instance.status));
      const auto found = latest_.find(instance.id);
      if (found != latest_.end()) {
        item.set("sample", found->second.to_json());
      } else {
        item.set("sample", json::Value(nullptr));
      }
      list.push_back(std::move(item));
    }
    value.set("instances", std::move(list));
  }
  return value;
}

}  // namespace hmcsm
