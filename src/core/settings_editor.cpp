#include "core/settings_editor.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

#include "core/common.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

std::string trim(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return text.substr(begin, end - begin);
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> lines;
  std::string current;
  for (char ch : text) {
    if (ch == '\n') {
      if (!current.empty() && current.back() == '\r') current.pop_back();
      lines.push_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  if (!current.empty()) {
    if (current.back() == '\r') current.pop_back();
    lines.push_back(current);
  }
  return lines;
}

std::string value_to_string(const json::Value& value) {
  if (value.is_string()) return value.as_string();
  if (value.is_bool()) return value.as_bool() ? "true" : "false";
  if (value.is_number()) {
    const double number = value.as_number();
    if (number == static_cast<double>(static_cast<int64_t>(number))) {
      return std::to_string(static_cast<int64_t>(number));
    }
    return std::to_string(number);
  }
  throw_error(kErrInvalidArgument,
              "server.properties values must be strings, numbers or booleans");
}

}  // namespace

SettingsEditor::SettingsEditor(InstanceRegistry& registry,
                               Management& management, Logger& logger)
    : registry_(registry), management_(management), logger_(logger) {}

json::Value SettingsEditor::parse(const std::string& text) {
  json::Value result = json::Value::object();
  for (const auto& line : split_lines(text)) {
    const std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == '!') continue;
    const auto separator = line.find('=');
    if (separator == std::string::npos) continue;
    const std::string key = trim(line.substr(0, separator));
    if (key.empty()) continue;
    result.set(key, json::Value(line.substr(separator + 1)));
  }
  return result;
}

std::string SettingsEditor::apply(const std::string& original,
                                  const json::Value& updates) {
  if (!updates.is_object()) {
    throw_error(kErrInvalidArgument, "settings updates must be a JSON object");
  }
  const bool ends_with_newline = !original.empty() && original.back() == '\n';
  std::vector<std::string> lines = split_lines(original);

  for (const auto& [key, value] : updates.as_object()) {
    if (key.empty()) {
      throw_error(kErrInvalidArgument, "settings key must not be empty");
    }
    const std::string replacement = key + "=" + value_to_string(value);
    bool replaced = false;
    for (auto& line : lines) {
      const std::string trimmed = trim(line);
      if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == '!') continue;
      const auto separator = line.find('=');
      if (separator == std::string::npos) continue;
      if (trim(line.substr(0, separator)) == key) {
        line = replacement;
        replaced = true;
        break;
      }
    }
    if (!replaced) lines.push_back(replacement);
  }

  std::string output = join_strings(lines, "\n");
  if (ends_with_newline || original.empty()) output.push_back('\n');
  return output;
}

json::Value SettingsEditor::get(const std::string& instance_id) {
  const Instance instance = registry_.require(instance_id);
  const fs::path path =
      PathGuard::resolve(instance.root_dir, "server.properties", false);
  std::error_code ec;
  if (!fs::exists(path, ec)) return json::Value::object();
  if (!fs::is_regular_file(path, ec)) {
    throw_error(kErrInvalidArgument, "server.properties is not a regular file");
  }
  return parse(read_file_contents(path.string()));
}

json::Value SettingsEditor::set(const std::string& instance_id,
                                const json::Value& updates) {
  if (!updates.is_object() || updates.as_object().empty()) {
    throw_error(kErrInvalidArgument, "settings updates must be a non-empty object");
  }
  const Instance instance = registry_.require(instance_id);
  const fs::path path =
      PathGuard::resolve(instance.root_dir, "server.properties", false);
  std::error_code ec;
  std::string original;
  if (fs::exists(path, ec)) {
    if (!fs::is_regular_file(path, ec)) {
      throw_error(kErrInvalidArgument,
                  "server.properties is not a regular file");
    }
    original = read_file_contents(path.string());
  }
  const std::string updated = apply(original, updates);
  management_.authorize("settings.write", instance_id,
                        "server.properties (" +
                            std::to_string(updates.as_object().size()) +
                            " keys)");
  write_file_atomic(path.string(), updated);
  logger_.log(LogLevel::Info, "settings", "server.properties updated", [&] {
    json::Value fields = json::Value::object();
    fields.set("instance_id", json::Value(instance_id));
    return fields;
  }());
  return parse(updated);
}

}  // namespace hmcsm
