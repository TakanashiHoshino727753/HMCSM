#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hmcsm::json {

class ParseError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class TypeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// 轻量 JSON 值。对象字段保持插入顺序，便于输出稳定可读。
class Value {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };
  using Array = std::vector<Value>;
  using Object = std::vector<std::pair<std::string, Value>>;

  Value() = default;
  Value(std::nullptr_t) {}
  Value(bool v) : type_(Type::Bool), bool_(v) {}
  Value(int v) : type_(Type::Number), num_(v) {}
  Value(int64_t v) : type_(Type::Number), num_(static_cast<double>(v)) {}
  Value(uint64_t v) : type_(Type::Number), num_(static_cast<double>(v)) {}
  Value(double v) : type_(Type::Number), num_(v) {}
  Value(const char* v) : type_(Type::String), str_(v) {}
  Value(std::string v) : type_(Type::String), str_(std::move(v)) {}
  Value(Array v) : type_(Type::Array), arr_(std::move(v)) {}
  Value(Object v) : type_(Type::Object), obj_(std::move(v)) {}

  static Value object() {
    Value v;
    v.type_ = Type::Object;
    return v;
  }
  static Value array() {
    Value v;
    v.type_ = Type::Array;
    return v;
  }

  static Value parse(std::string_view text);

  Type type() const noexcept { return type_; }
  bool is_null() const noexcept { return type_ == Type::Null; }
  bool is_bool() const noexcept { return type_ == Type::Bool; }
  bool is_number() const noexcept { return type_ == Type::Number; }
  bool is_string() const noexcept { return type_ == Type::String; }
  bool is_array() const noexcept { return type_ == Type::Array; }
  bool is_object() const noexcept { return type_ == Type::Object; }

  bool as_bool() const;
  double as_number() const;
  int64_t as_int() const;
  const std::string& as_string() const;
  const Array& as_array() const;
  Array& as_array();
  const Object& as_object() const;
  Object& as_object();

  bool contains(std::string_view key) const;
  const Value* find(std::string_view key) const;
  const Value& at(std::string_view key) const;

  // 对象操作
  Value& operator[](std::string_view key);
  void set(std::string key, Value value);
  // 数组操作
  void push_back(Value value);

  std::string get_string(std::string_view key, std::string def = {}) const;
  int64_t get_int(std::string_view key, int64_t def = 0) const;
  bool get_bool(std::string_view key, bool def = false) const;

  std::string dump() const;

 private:
  void dump_to(std::string& out) const;
  Type type_ = Type::Null;
  bool bool_ = false;
  double num_ = 0.0;
  std::string str_;
  Array arr_;
  Object obj_;
};

}  // namespace hmcsm::json
