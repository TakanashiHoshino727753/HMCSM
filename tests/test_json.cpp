#include "test_framework.h"

#include "core/json.h"

using hmcsm::json::Value;

TEST(json_parse_object_and_roundtrip) {
  const Value value = Value::parse(R"({"a":1,"b":"x","c":true,"d":null})");
  CHECK(value.is_object());
  CHECK_EQ(value.get_int("a"), 1);
  CHECK_EQ(value.get_string("b"), "x");
  CHECK(value.get_bool("c"));
  CHECK_EQ(value.dump(), R"({"a":1,"b":"x","c":true,"d":null})");
}

TEST(json_parse_unicode_escape) {
  const Value value = Value::parse(R"({"s":"\u4f60\u597d \ud83d\ude00"})");
  CHECK_EQ(value.get_string("s"), std::string("你好 😀"));
}

TEST(json_dump_escapes_control_characters) {
  Value value = Value::object();
  value.set("s", Value("line1\nline2\t\"quoted\""));
  const Value parsed = Value::parse(value.dump());
  CHECK_EQ(parsed.get_string("s"), std::string("line1\nline2\t\"quoted\""));
}

TEST(json_arrays_and_numbers) {
  const Value value = Value::parse("[1, 2.5, -3, 1e3]");
  CHECK(value.is_array());
  CHECK_EQ(value.as_array().size(), static_cast<size_t>(4));
  CHECK_EQ(value.as_array()[1].as_number(), 2.5);
  CHECK_EQ(value.as_array()[2].as_int(), -3);
  CHECK_EQ(value.as_array()[3].as_int(), 1000);
}

TEST(json_invalid_input_throws) {
  CHECK_THROWS_AS(Value::parse("{"), hmcsm::json::ParseError);
  CHECK_THROWS_AS(Value::parse("{\"a\":}"), hmcsm::json::ParseError);
  CHECK_THROWS_AS(Value::parse("tru"), hmcsm::json::ParseError);
}
