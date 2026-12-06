#include "core/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace hmcsm::json {
namespace {

constexpr int kMaxDepth = 64;

void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

class Parser {
 public:
  explicit Parser(std::string_view text) : s_(text) {}

  Value parse_document() {
    skip_ws();
    Value v = parse_value(0);
    skip_ws();
    if (i_ != s_.size()) {
      fail("trailing characters after JSON value");
    }
    return v;
  }

 private:
  [[noreturn]] void fail(const std::string& message) const {
    throw ParseError("JSON parse error at offset " + std::to_string(i_) + ": " +
                     message);
  }

  bool eof() const { return i_ >= s_.size(); }
  char peek() const { return eof() ? '\0' : s_[i_]; }
  char get() {
    if (eof()) fail("unexpected end of input");
    return s_[i_++];
  }

  void skip_ws() {
    while (!eof()) {
      const char c = s_[i_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++i_;
      } else {
        break;
      }
    }
  }

  void expect(char c) {
    if (get() != c) fail(std::string("expected '") + c + "'");
  }

  void expect_literal(std::string_view literal) {
    if (s_.substr(i_, literal.size()) != literal) {
      fail("invalid literal, expected " + std::string(literal));
    }
    i_ += literal.size();
  }

  Value parse_value(int depth) {
    if (depth > kMaxDepth) fail("maximum nesting depth exceeded");
    skip_ws();
    if (eof()) fail("unexpected end of input");
    switch (peek()) {
      case '{':
        return parse_object(depth);
      case '[':
        return parse_array(depth);
      case '"':
        return Value(parse_string());
      case 't':
        expect_literal("true");
        return Value(true);
      case 'f':
        expect_literal("false");
        return Value(false);
      case 'n':
        expect_literal("null");
        return Value(nullptr);
      default:
        return parse_number();
    }
  }

  Value parse_object(int depth) {
    expect('{');
    Value::Object obj;
    skip_ws();
    if (peek() == '}') {
      ++i_;
      return Value(std::move(obj));
    }
    while (true) {
      skip_ws();
      if (peek() != '"') fail("expected object key string");
      std::string key = parse_string();
      skip_ws();
      expect(':');
      Value value = parse_value(depth + 1);
      bool replaced = false;
      for (auto& [k, v] : obj) {
        if (k == key) {
          v = std::move(value);
          replaced = true;
          break;
        }
      }
      if (!replaced) obj.emplace_back(std::move(key), std::move(value));
      skip_ws();
      const char c = get();
      if (c == '}') break;
      if (c != ',') fail("expected ',' or '}' in object");
    }
    return Value(std::move(obj));
  }

  Value parse_array(int depth) {
    expect('[');
    Value::Array arr;
    skip_ws();
    if (peek() == ']') {
      ++i_;
      return Value(std::move(arr));
    }
    while (true) {
      arr.push_back(parse_value(depth + 1));
      skip_ws();
      const char c = get();
      if (c == ']') break;
      if (c != ',') fail("expected ',' or ']' in array");
    }
    return Value(std::move(arr));
  }

  uint32_t parse_hex4() {
    uint32_t value = 0;
    for (int n = 0; n < 4; ++n) {
      const int digit = hex_digit(get());
      if (digit < 0) fail("invalid \\u escape");
      value = (value << 4) | static_cast<uint32_t>(digit);
    }
    return value;
  }

  std::string parse_string() {
    expect('"');
    std::string out;
    while (true) {
      const char c = get();
      if (c == '"') break;
      if (static_cast<unsigned char>(c) < 0x20) {
        fail("unescaped control character in string");
      }
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      const char esc = get();
      switch (esc) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          uint32_t cp = parse_hex4();
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (get() != '\\' || get() != 'u') {
              fail("invalid high surrogate");
            }
            const uint32_t low = parse_hex4();
            if (low < 0xDC00 || low > 0xDFFF) fail("invalid low surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            fail("unexpected low surrogate");
          }
          append_utf8(out, cp);
          break;
        }
        default:
          fail("invalid escape character");
      }
    }
    return out;
  }

  Value parse_number() {
    const size_t start = i_;
    if (peek() == '-') ++i_;
    if (eof()) fail("invalid number");
    if (peek() == '0') {
      ++i_;
    } else if (peek() >= '1' && peek() <= '9') {
      while (!eof() && peek() >= '0' && peek() <= '9') ++i_;
    } else {
      fail("invalid number");
    }
    if (!eof() && peek() == '.') {
      ++i_;
      if (eof() || peek() < '0' || peek() > '9') fail("invalid fraction");
      while (!eof() && peek() >= '0' && peek() <= '9') ++i_;
    }
    if (!eof() && (peek() == 'e' || peek() == 'E')) {
      ++i_;
      if (!eof() && (peek() == '+' || peek() == '-')) ++i_;
      if (eof() || peek() < '0' || peek() > '9') fail("invalid exponent");
      while (!eof() && peek() >= '0' && peek() <= '9') ++i_;
    }
    const std::string token(s_.substr(start, i_ - start));
    char* end = nullptr;
    const double value = std::strtod(token.c_str(), &end);
    if (end == nullptr || *end != '\0') fail("invalid number");
    return Value(value);
  }

  std::string_view s_;
  size_t i_ = 0;
};

}  // namespace

Value Value::parse(std::string_view text) {
  Parser parser(text);
  return parser.parse_document();
}

bool Value::as_bool() const {
  if (type_ != Type::Bool) throw TypeError("value is not a boolean");
  return bool_;
}

double Value::as_number() const {
  if (type_ != Type::Number) throw TypeError("value is not a number");
  return num_;
}

int64_t Value::as_int() const {
  return static_cast<int64_t>(as_number());
}

const std::string& Value::as_string() const {
  if (type_ != Type::String) throw TypeError("value is not a string");
  return str_;
}

const Value::Array& Value::as_array() const {
  if (type_ != Type::Array) throw TypeError("value is not an array");
  return arr_;
}

Value::Array& Value::as_array() {
  if (type_ != Type::Array) throw TypeError("value is not an array");
  return arr_;
}

const Value::Object& Value::as_object() const {
  if (type_ != Type::Object) throw TypeError("value is not an object");
  return obj_;
}

Value::Object& Value::as_object() {
  if (type_ != Type::Object) throw TypeError("value is not an object");
  return obj_;
}

bool Value::contains(std::string_view key) const { return find(key) != nullptr; }

const Value* Value::find(std::string_view key) const {
  if (type_ != Type::Object) return nullptr;
  for (const auto& [k, v] : obj_) {
    if (k == key) return &v;
  }
  return nullptr;
}

const Value& Value::at(std::string_view key) const {
  const Value* value = find(key);
  if (value == nullptr) {
    throw TypeError("missing JSON key: " + std::string(key));
  }
  return *value;
}

Value& Value::operator[](std::string_view key) {
  if (type_ != Type::Object) throw TypeError("value is not an object");
  for (auto& [k, v] : obj_) {
    if (k == key) return v;
  }
  obj_.emplace_back(std::string(key), Value());
  return obj_.back().second;
}

void Value::set(std::string key, Value value) {
  if (type_ != Type::Object) throw TypeError("value is not an object");
  for (auto& [k, v] : obj_) {
    if (k == key) {
      v = std::move(value);
      return;
    }
  }
  obj_.emplace_back(std::move(key), std::move(value));
}

void Value::push_back(Value value) {
  if (type_ != Type::Array) throw TypeError("value is not an array");
  arr_.push_back(std::move(value));
}

std::string Value::get_string(std::string_view key, std::string def) const {
  const Value* value = find(key);
  if (value == nullptr || !value->is_string()) return def;
  return value->as_string();
}

int64_t Value::get_int(std::string_view key, int64_t def) const {
  const Value* value = find(key);
  if (value == nullptr || !value->is_number()) return def;
  return value->as_int();
}

bool Value::get_bool(std::string_view key, bool def) const {
  const Value* value = find(key);
  if (value == nullptr || !value->is_bool()) return def;
  return value->as_bool();
}

std::string Value::dump() const {
  std::string out;
  dump_to(out);
  return out;
}

void Value::dump_to(std::string& out) const {
  switch (type_) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += bool_ ? "true" : "false";
      break;
    case Type::Number: {
      if (!std::isfinite(num_)) {
        out += "null";
      } else if (num_ == std::floor(num_) && std::abs(num_) <= 9.0e15) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld",
                      static_cast<long long>(num_));
        out += buf;
      } else {
        char buf[40];
        std::snprintf(buf, sizeof(buf), "%.17g", num_);
        out += buf;
      }
      break;
    }
    case Type::String: {
      out.push_back('"');
      for (const unsigned char c : str_) {
        switch (c) {
          case '"':
            out += "\\\"";
            break;
          case '\\':
            out += "\\\\";
            break;
          case '\b':
            out += "\\b";
            break;
          case '\f':
            out += "\\f";
            break;
          case '\n':
            out += "\\n";
            break;
          case '\r':
            out += "\\r";
            break;
          case '\t':
            out += "\\t";
            break;
          default:
            if (c < 0x20) {
              char buf[8];
              std::snprintf(buf, sizeof(buf), "\\u%04x", c);
              out += buf;
            } else {
              out.push_back(static_cast<char>(c));
            }
        }
      }
      out.push_back('"');
      break;
    }
    case Type::Array: {
      out.push_back('[');
      for (size_t i = 0; i < arr_.size(); ++i) {
        if (i != 0) out.push_back(',');
        arr_[i].dump_to(out);
      }
      out.push_back(']');
      break;
    }
    case Type::Object: {
      out.push_back('{');
      bool first = true;
      for (const auto& [key, value] : obj_) {
        if (!first) out.push_back(',');
        first = false;
        Value(key).dump_to(out);
        out.push_back(':');
        value.dump_to(out);
      }
      out.push_back('}');
      break;
    }
  }
}

}  // namespace hmcsm::json
