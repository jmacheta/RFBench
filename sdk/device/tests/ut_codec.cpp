#include "rfbench/device/json.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rfbench::device;
using nlohmann::json;

namespace {

// NaN counts as equal to NaN.
void expect_scalar_equal(Scalar const &expected, Scalar const &actual) {
  ASSERT_EQ(expected.index(), actual.index());
  if(expected.index() != actual.index()) {
    return;
  }
  switch(expected.index()) {
  case 0:
    break;
  case 1:
    EXPECT_EQ(std::get<bool>(expected), std::get<bool>(actual));
    break;
  case 2:
    EXPECT_EQ(std::get<std::int64_t>(expected), std::get<std::int64_t>(actual));
    break;
  case 3: {
    auto const expected_double = std::get<double>(expected);
    auto const actual_double = std::get<double>(actual);
    if(std::isnan(expected_double)) {
      EXPECT_TRUE(std::isnan(actual_double));
    } else {
      EXPECT_EQ(expected_double, actual_double);
    }
    break;
  }
  case 4:
    EXPECT_EQ(std::get<std::string>(expected), std::get<std::string>(actual));
    break;
  default:
    break;
  }
}

// Value has no operator== because Table does not.
void expect_value_equal(Value const &expected, Value const &actual) {
  ASSERT_EQ(expected.index(), actual.index());
  if(expected.index() != actual.index()) {
    return;
  }
  switch(expected.index()) {
  case 0:
    break;
  case 1:
    EXPECT_EQ(std::get<bool>(expected), std::get<bool>(actual));
    break;
  case 2:
    EXPECT_EQ(std::get<std::int64_t>(expected), std::get<std::int64_t>(actual));
    break;
  case 3: {
    auto const expected_double = std::get<double>(expected);
    auto const actual_double = std::get<double>(actual);
    if(std::isnan(expected_double)) {
      EXPECT_TRUE(std::isnan(actual_double));
    } else {
      EXPECT_EQ(expected_double, actual_double);
    }
    break;
  }
  case 4:
    EXPECT_EQ(std::get<std::string>(expected), std::get<std::string>(actual));
    break;
  case 5:
    EXPECT_EQ(std::get<std::vector<double>>(expected), std::get<std::vector<double>>(actual));
    break;
  case 6:
    EXPECT_EQ(std::get<std::vector<std::int64_t>>(expected), std::get<std::vector<std::int64_t>>(actual));
    break;
  case 7:
    EXPECT_EQ(std::get<Bytes>(expected), std::get<Bytes>(actual));
    break;
  case 8: {
    auto const &expected_table = std::get<Table>(expected);
    auto const &actual_table = std::get<Table>(actual);
    EXPECT_EQ(expected_table.columns, actual_table.columns);
    ASSERT_EQ(expected_table.rows.size(), actual_table.rows.size());
    for(std::size_t row = 0; row < expected_table.rows.size(); ++row) {
      ASSERT_EQ(expected_table.rows[row].size(), actual_table.rows[row].size());
      for(std::size_t cell = 0; cell < expected_table.rows[row].size(); ++cell) {
        expect_scalar_equal(expected_table.rows[row][cell], actual_table.rows[row][cell]);
      }
    }
    break;
  }
  default:
    break;
  }
}

std::string float32_le(float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, 4);
  std::string out(4, '\0');
  out[0] = static_cast<char>(bits & 0xFFU);
  out[1] = static_cast<char>((bits >> 8U) & 0xFFU);
  out[2] = static_cast<char>((bits >> 16U) & 0xFFU);
  out[3] = static_cast<char>((bits >> 24U) & 0xFFU);
  return out;
}

Value decode_untyped(std::string_view text) {
  auto const result = value_from_json(json::parse(std::string(text)));
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  return result.value_or(Value{std::monostate{}});
}

// No data: uint32 LE length, the JSON, zero pad bytes.
std::string header_message(json const &header) {
  auto const text = header.dump();
  std::string message;
  auto const length = static_cast<std::uint32_t>(text.size());
  for(std::uint32_t shift = 0; shift < 32; shift += 8) {
    message.push_back(static_cast<char>((length >> shift) & 0xFFU));
  }
  message.append(text);
  message.append((4 - (length % 4)) % 4, '\0');
  return message;
}

std::uint32_t message_header_length(std::string const &message) {
  std::uint32_t header_length = 0;
  for(std::size_t i = 0; i < 4; ++i) {
    header_length |= static_cast<std::uint32_t>(static_cast<unsigned char>(message[i])) << (8 * i);
  }
  return header_length;
}

void expect_values_equal(Values const &expected, Values const &actual) {
  ASSERT_EQ(expected.size(), actual.size());
  for(std::size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(expected[i].first, actual[i].first);
    expect_value_equal(expected[i].second, actual[i].second);
  }
}

} // namespace

TEST(Codec, EveryValueAlternativeRoundTrips) {
  struct RoundTrip {
    Value value;
    Type type;
  };
  auto const nan = std::numeric_limits<double>::quiet_NaN();
  auto const inf = std::numeric_limits<double>::infinity();
  std::vector<RoundTrip> const cases = {
      {Value{std::monostate{}}, Type::real},
      {Value{true}, Type::boolean},
      {Value{static_cast<std::int64_t>(4611686018427387903LL)}, Type::integer},  // 2^62 - 1
      {Value{static_cast<std::int64_t>(-4611686018427387904LL)}, Type::integer}, // -2^62
      {Value{2.0}, Type::real},
      {Value{1.5}, Type::real},
      {Value{nan}, Type::real},
      {Value{inf}, Type::real},
      {Value{-inf}, Type::real},
      {Value{std::string{"auto"}}, Type::text},
      {Value{std::vector<double>{}}, Type::real_array},
      {Value{std::vector<double>{1.0, 2.5}}, Type::real_array},
      {Value{std::vector<std::int64_t>{}}, Type::integer_array},
      {Value{std::vector<std::int64_t>{7, -9}}, Type::integer_array},
      {Value{Bytes{}}, Type::bytes},
      {Value{Bytes{std::byte{0x00U}}}, Type::bytes},
      {Value{Bytes{std::byte{0xFFU}, std::byte{0x80U}}}, Type::bytes},
      {Value{Bytes{std::byte{0x01U}, std::byte{0x02U}, std::byte{0x03U}}}, Type::bytes},
      {Value{Bytes{std::byte{0x01U}, std::byte{0x02U}, std::byte{0x03U}, std::byte{0x04U}}}, Type::bytes},
      {Value{
           Table{.columns = {"none", "on", "count", "level", "name"},
                 .rows = {{Scalar{std::monostate{}}, Scalar{true}, Scalar{static_cast<std::int64_t>(42)}, Scalar{3.5}, Scalar{std::string{"txt"}}}}}},
       Type::table},
  };
  for(std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(static_cast<int>(i));
    auto const &[value, type] = cases[i];
    auto const encoded = to_json(value);
    auto const parsed = json::parse(encoded.dump());
    auto const decoded = value_from_json(parsed, type);
    ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
    expect_value_equal(value, *decoded);
    if(std::holds_alternative<double>(value) && std::isfinite(std::get<double>(value))) {
      EXPECT_TRUE(parsed.is_number_float()) << "a finite double must read back as a double";
    }
    if(std::holds_alternative<std::int64_t>(value)) {
      EXPECT_TRUE(parsed.is_number_integer());
    }
  }
}

TEST(Codec, ATableRowNeedsACellForEveryColumn) {
  auto const refused = value_from_json(json::parse(R"({"columns":["x","start"],"rows":[[1,2],[1]]})"), Type::table);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().message, "a table row has another number of cells than columns");
}

TEST(Codec, ASchemaWithEveryFieldRoundTrips) {
  Parameter choice_param;
  choice_param.id = "rbw";
  choice_param.label = "RBW";
  choice_param.description = "Resolution bandwidth of the sweep filter";
  choice_param.type = Type::choice;
  choice_param.access = Access::write;
  choice_param.unit = "Hz";
  choice_param.ranges = {Range{.min = 100.0, .max = 1000.0, .step = 0.0}, Range{.min = 2000.0, .max = 5000.0, .step = 500.0}};
  choice_param.allowed = {100.0, 300.0, 1000.0};
  choice_param.choices = {Choice{.id = "peak", .label = "Peak", .tag_value = "peak"},
                          Choice{.id = "normal", .label = "Normal", .tag_value = "vendor:xyz"}};
  choice_param.columns = {"a", "b"};
  choice_param.column_labels = {"A", "B"};
  choice_param.column_units = {"Hz", ""};
  choice_param.column_choices = {{}, {Choice{.id = "auto", .label = "Auto", .tag_value = ""}}};
  choice_param.may_be_empty = true;
  choice_param.shapes_data = true;
  choice_param.tag = "spectrum.rbw";
  choice_param.group = "settings";
  choice_param.auto_of = "rbw.auto";
  choice_param.log_scale = true;
  choice_param.advanced = true;
  choice_param.default_value = Value{std::string{"on"}};
  choice_param.applies_when = AppliesWhen{.id = "points", .values = {"on"}};

  Parameter int_param;
  int_param.id = "points";
  int_param.label = "Points";
  int_param.description = "Points per trace";
  int_param.type = Type::integer_array;
  int_param.access = Access::read;
  int_param.unit = "";
  int_param.ranges = {Range{.min = 11.0, .max = 1001.0, .step = 10.0}};
  int_param.allowed = {11.0, 101.0};
  int_param.choices = {Choice{.id = "on", .label = "On", .tag_value = ""}};
  int_param.columns = {"x"};
  int_param.shapes_data = true;
  int_param.tag = "spectrum.points";
  int_param.group = "settings";
  int_param.auto_of = "points.auto";
  int_param.log_scale = true;

  Parameter arg_param;
  arg_param.id = "frequency";
  arg_param.label = "Frequency";
  arg_param.description = "The center frequency to calibrate at";
  arg_param.type = Type::real;
  arg_param.access = Access::read_write;
  arg_param.unit = "Hz";
  arg_param.ranges = {Range{.min = 0.0, .max = 6000000000.0, .step = 0.0}};
  arg_param.allowed = {};
  arg_param.choices = {};
  arg_param.columns = {};
  arg_param.shapes_data = false;
  arg_param.tag = "";
  arg_param.group = "calibration";
  arg_param.auto_of = "";
  arg_param.log_scale = false;

  Action action;
  action.id = "calibrate";
  action.label = "Calibrate";
  action.description = "Runs the internal calibration";
  action.arguments = {arg_param};
  action.results = {arg_param};
  action.prompt = "Connect OPEN to port 1";
  action.long_running = true;
  action.cancellable = true;
  action.tag = "device.calibrate";
  action.group = "maintenance";

  Stream stream;
  stream.id = "spectrum";
  stream.label = "Spectrum";
  stream.kind = StreamKind::iq;
  stream.channels = {"trace[1]", "trace[2]"};
  stream.group = "plots";

  Schema schema;
  schema.device_label = "Test device (v1.2.3)";
  schema.groups = {Group{.id = "settings", .label = "Settings", .parent = "root"}, Group{.id = "plots", .label = "Plots", .parent = "root"}};
  schema.parameters = {choice_param, int_param};
  schema.actions = {action};
  Stream level;
  level.id = "level";
  level.kind = StreamKind::reading;
  schema.streams = {stream, level};

  auto const encoded = to_json(schema);
  auto const parsed = json::parse(encoded.dump());
  EXPECT_EQ(parsed["parameters"][0]["type"], "choice");
  EXPECT_EQ(parsed["parameters"][0]["access"], "write");
  EXPECT_EQ(parsed["streams"][0]["kind"], "iq");
  EXPECT_EQ(parsed["streams"][1]["kind"], "reading");
  EXPECT_EQ(parsed["parameters"][0].size(), 22);
  EXPECT_EQ(parsed["actions"][0].size(), 10);
  EXPECT_EQ(parsed["streams"][0].size(), 5);
  EXPECT_EQ(parsed["groups"][0].size(), 3);
  EXPECT_EQ(parsed.size(), 5);

  auto const decoded = schema_from_json(parsed);
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  EXPECT_EQ(to_json(*decoded), encoded);
  EXPECT_EQ(decoded->device_label, "Test device (v1.2.3)");
  EXPECT_EQ(decoded->parameters[0].type, Type::choice);
  EXPECT_EQ(decoded->parameters[1].access, Access::read);
  EXPECT_EQ(decoded->actions[0].prompt, "Connect OPEN to port 1");
  EXPECT_TRUE(decoded->actions[0].long_running);
  EXPECT_EQ(decoded->streams[0].kind, StreamKind::iq);
  EXPECT_EQ(decoded->streams[0].channels, (std::vector<Id>{"trace[1]", "trace[2]"}));
}

TEST(Codec, ASchemaDecodeUsesDefaultsAndRefusesWrongTypes) {
  auto const empty = schema_from_json(json::object());
  ASSERT_TRUE(empty.has_value()) << (empty ? "" : empty.error().message);
  EXPECT_EQ(empty->device_label, "");
  EXPECT_TRUE(empty->groups.empty());
  EXPECT_TRUE(empty->parameters.empty());
  EXPECT_TRUE(empty->actions.empty());
  EXPECT_TRUE(empty->streams.empty());

  auto const defaulted = schema_from_json(json::parse(R"({"parameters": [{"id": "x"}]})"));
  ASSERT_TRUE(defaulted.has_value()) << (defaulted ? "" : defaulted.error().message);
  ASSERT_EQ(defaulted->parameters.size(), 1);
  EXPECT_EQ(defaulted->parameters[0].type, Type::real);
  EXPECT_EQ(defaulted->parameters[0].access, Access::read_write);
  EXPECT_FALSE(defaulted->parameters[0].shapes_data);
  EXPECT_FALSE(defaulted->parameters[0].log_scale);

  auto const wrong_field = schema_from_json(json::parse(R"({"device_label": 5})"));
  ASSERT_FALSE(wrong_field.has_value());
  EXPECT_EQ(wrong_field.error().code, Code::invalid_argument);

  auto const unknown_enum = schema_from_json(json::parse(R"({"parameters": [{"id": "x", "type": "widget"}]})"));
  ASSERT_FALSE(unknown_enum.has_value());
  EXPECT_EQ(unknown_enum.error().code, Code::invalid_argument);

  auto const wrong_type = schema_from_json(json::parse(R"({"parameters": [{"id": "x", "shapes_data": "yes"}]})"));
  ASSERT_FALSE(wrong_type.has_value());
  EXPECT_EQ(wrong_type.error().code, Code::invalid_argument);
}

// A schema comes from outside: another server, a recording.
TEST(Codec, ASchemaWithAnyFieldOfAnotherKindIsRefused) {
  auto const schema = json::parse(R"({
    "device_label": "d",
    "groups": [{"id": "g", "label": "G", "parent": ""}],
    "parameters": [{"id": "p", "label": "P", "description": "", "type": "choice", "access": "read", "unit": "Hz",
      "ranges": [{"min": 0, "max": 1, "step": 0}], "allowed": [1], "choices": [{"id": "a", "label": "A", "tag_value": ""}],
      "columns": ["x"], "column_labels": ["X"], "column_units": ["Hz"], "may_be_empty": true, "shapes_data": true, "tag": "", "group": "g", "auto_of": "", "log_scale": false,
      "advanced": true, "default_value": "a",
      "applies_when": {"id": "x", "values": ["a"]}}],
    "actions": [{"id": "a", "label": "A", "description": "", "arguments": [{"id": "x"}], "results": [{"id": "y"}],
      "prompt": "", "long_running": true, "cancellable": true, "tag": "", "group": "g"}],
    "streams": [{"id": "s", "label": "S", "kind": "trace", "channels": ["c"], "group": "g"}]
  })");
  ASSERT_TRUE(schema_from_json(schema).has_value());
  // A number is replaced by a text, all else by a number.
  auto const flat = schema.flatten();
  std::set<std::string> paths;
  for(auto const &[leaf, value] : flat.items()) {
    for(json::json_pointer path{leaf}; !path.empty(); path = path.parent_pointer()) {
      paths.insert(path.to_string());
    }
  }
  for(auto const &path : paths) {
    json broken = schema;
    auto &node = broken[json::json_pointer{path}];
    node = node.is_number() ? json("five") : json(5);
    auto const decoded = schema_from_json(broken);
    ASSERT_FALSE(decoded.has_value()) << path;
    EXPECT_EQ(decoded.error().code, Code::invalid_argument) << path;
    EXPECT_FALSE(decoded.error().message.empty()) << path;
  }
}

TEST(Codec, ATwoChannelFrameEncodesByteForByte) {
  Frame frame;
  frame.stream = "spectrum";
  frame.sequence = 42;
  frame.settings_sequence = 7;
  frame.time_start = std::chrono::system_clock::from_time_t(1796899374) + std::chrono::microseconds(123456);
  frame.time = frame.time_start + std::chrono::seconds(2) + std::chrono::microseconds(500000);
  frame.device_sweep_count = 1234;
  frame.x = Axis{.points = Grid{.start = 1000000.0, .stop = 2000000.0, .count = 3}, .unit = "Hz"};
  frame.channels = {
      Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{-10.5F, 0.0F, 3.25F}},
      Channel{.id = "rx[2]", .unit = "", .data = std::vector<std::complex<float>>{{1.0F, -1.0F}, {0.5F, 0.25F}, {-2.0F, 0.0F}}},
  };
  frame.provenance = {{"rbw", Value{3000.0}}, {"span", Value{1000000.0}}};
  frame.info = {{"battery", Value{static_cast<std::int64_t>(87)}}};
  frame.complete = false;
  frame.swept = 2;
  frame.gap = true;
  frame.uncalibrated = true;

  auto const message = encode_frame(frame, "d1");

  auto const header_length = message_header_length(message);
  auto const header = json::parse(message.substr(4, header_length));
  json const expected_header = {
      {"device", "d1"},
      {"stream", "spectrum"},
      {"sequence", 42},
      {"settings_sequence", 7},
      {"time_start", "2026-12-10T10:42:54.123456Z"},
      {"time", "2026-12-10T10:42:56.623456Z"},
      {"device_sweep_count", 1234},
      {"x", {{"start", 1000000.0}, {"stop", 2000000.0}, {"count", 3}, {"unit", "Hz"}}},
      {"y", nullptr},
      {"channels", {{{"id", "trace[1]"}, {"unit", "dBm"}, {"complex", false}}, {{"id", "rx[2]"}, {"unit", ""}, {"complex", true}}}},
      {"provenance", {{"rbw", 3000.0}, {"span", 1000000.0}}},
      {"info", {{"battery", 87}}},
      {"complete", false},
      {"swept", 2},
      {"gap", true},
      {"uncalibrated", true},
      {"overload", false},
  };
  EXPECT_EQ(header, expected_header);

  auto const pad = (4 - (header_length % 4)) % 4;
  for(std::size_t i = 0; i < pad; ++i) {
    EXPECT_EQ(message[4 + header_length + i], '\0') << "the pad bytes are zero";
  }
  std::string expected_data;
  expected_data += float32_le(-10.5F);
  expected_data += float32_le(0.0F);
  expected_data += float32_le(3.25F);
  expected_data += float32_le(1.0F);
  expected_data += float32_le(-1.0F);
  expected_data += float32_le(0.5F);
  expected_data += float32_le(0.25F);
  expected_data += float32_le(-2.0F);
  expected_data += float32_le(0.0F);
  auto const data_start = 4 + header_length + pad;
  EXPECT_EQ(message.size(), data_start + expected_data.size());
  EXPECT_EQ(message.substr(data_start), expected_data);

  auto const decoded = decode_frame(message);
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  EXPECT_EQ(decoded->first, "d1");
  auto const &back = decoded->second;
  EXPECT_EQ(back.stream, "spectrum");
  EXPECT_EQ(back.sequence, 42ULL);
  EXPECT_EQ(back.settings_sequence, 7ULL);
  EXPECT_EQ(back.time_start, frame.time_start);
  EXPECT_EQ(back.time, frame.time);
  ASSERT_TRUE(back.device_sweep_count.has_value());
  EXPECT_EQ(*back.device_sweep_count, 1234ULL);
  ASSERT_TRUE(std::holds_alternative<Grid>(back.x.points));
  auto const &grid = std::get<Grid>(back.x.points);
  EXPECT_EQ(grid.start, 1000000.0);
  EXPECT_EQ(grid.stop, 2000000.0);
  EXPECT_EQ(grid.count, 3U);
  EXPECT_EQ(back.x.unit, "Hz");
  EXPECT_FALSE(back.y.has_value());
  ASSERT_EQ(back.channels.size(), 2);
  EXPECT_EQ(back.channels[0].id, "trace[1]");
  EXPECT_EQ(back.channels[0].unit, "dBm");
  EXPECT_EQ(std::get<std::vector<float>>(back.channels[0].data), (std::vector<float>{-10.5F, 0.0F, 3.25F}));
  EXPECT_EQ(back.channels[1].id, "rx[2]");
  EXPECT_EQ(std::get<std::vector<std::complex<float>>>(back.channels[1].data),
            (std::vector<std::complex<float>>{{1.0F, -1.0F}, {0.5F, 0.25F}, {-2.0F, 0.0F}}));
  expect_values_equal(back.provenance, frame.provenance);
  expect_values_equal(back.info, frame.info);
  EXPECT_FALSE(back.complete);
  EXPECT_EQ(back.swept, 2U);
  EXPECT_TRUE(back.gap);
  EXPECT_TRUE(back.uncalibrated);
  EXPECT_FALSE(back.overload);
}

TEST(Codec, AFrameWithAPointsAxisRoundTrips) {
  Frame frame;
  frame.stream = "spectrum";
  frame.time_start = std::chrono::system_clock::from_time_t(0);
  frame.time = frame.time_start;
  frame.x = Axis{.points = std::vector<double>{0.5, 1.5, 2.5}, .unit = "s"};
  frame.channels = {Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{-1.0F, 0.0F, 1.0F}}};
  auto const message = encode_frame(frame, "d1");

  auto const header_length = message_header_length(message);
  auto const header = json::parse(message.substr(4, header_length));
  EXPECT_EQ(header["x"], (json{{"points", {0.5, 1.5, 2.5}}, {"unit", "s"}}));

  auto const decoded = decode_frame(message);
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  ASSERT_TRUE(std::holds_alternative<std::vector<double>>(decoded->second.x.points));
  EXPECT_EQ(std::get<std::vector<double>>(decoded->second.x.points), (std::vector<double>{0.5, 1.5, 2.5}));
  EXPECT_EQ(decoded->second.x.unit, "s");
  EXPECT_EQ(std::get<std::vector<float>>(decoded->second.channels[0].data), (std::vector<float>{-1.0F, 0.0F, 1.0F}));
}

TEST(Codec, AFrameWithAYAxisSizesTheChannels) {
  Frame frame;
  frame.stream = "spectrogram";
  frame.time_start = std::chrono::system_clock::from_time_t(0);
  frame.time = frame.time_start;
  frame.x = Axis{.points = Grid{.start = 100.0, .stop = 200.0, .count = 2}, .unit = "Hz"};
  frame.y = Axis{.points = Grid{.start = 0.0, .stop = 2.0, .count = 3}, .unit = "s"};
  frame.channels = {Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F}}}; // 2 × 3 values
  auto const message = encode_frame(frame, "d1");

  auto const header_length = message_header_length(message);
  auto const header = json::parse(message.substr(4, header_length));
  EXPECT_EQ(header["y"], (json{{"start", 0.0}, {"stop", 2.0}, {"count", 3}, {"unit", "s"}}));

  auto const decoded = decode_frame(message);
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  ASSERT_TRUE(decoded->second.y.has_value());
  ASSERT_TRUE(std::holds_alternative<Grid>(decoded->second.y->points));
  EXPECT_EQ(std::get<Grid>(decoded->second.y->points).count, 3U);
  EXPECT_EQ(std::get<std::vector<float>>(decoded->second.channels[0].data), (std::vector<float>{1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F}));
}

TEST(Codec, NumbersWithoutTypeDecodeByTheirForm) {
  expect_value_equal(decode_untyped("1"), Value{static_cast<std::int64_t>(1)});
  expect_value_equal(decode_untyped("-7"), Value{static_cast<std::int64_t>(-7)});
  expect_value_equal(decode_untyped("1.0"), Value{1.0});
  expect_value_equal(decode_untyped("1e3"), Value{1000.0});
  expect_value_equal(decode_untyped("[]"), Value{std::vector<double>{}});
  expect_value_equal(decode_untyped("[1, 2]"), Value{std::vector<std::int64_t>{1, 2}});
  expect_value_equal(decode_untyped("[1, 2.5]"), Value{std::vector<double>{1.0, 2.5}});
  expect_value_equal(decode_untyped("true"), Value{true});
  expect_value_equal(decode_untyped(R"("nan")"), Value{std::string{"nan"}});
  expect_value_equal(decode_untyped("null"), Value{std::monostate{}});
  auto const too_large = value_from_json(json::parse("18446744073709551615")); // above int64: refused, not wrapped
  ASSERT_FALSE(too_large.has_value());
  EXPECT_EQ(too_large.error().code, Code::invalid_argument);
}

TEST(Codec, ATypedDecodeRejectsTheWrongJsonType) {
  struct WrongType {
    Type type;
    std::string text;
    std::string found;
  };
  std::vector<WrongType> const cases = {
      {Type::boolean, "1", "number"},
      {Type::integer, "1.5", "number"},
      {Type::real, "true", "boolean"},
      {Type::text, "5", "number"},
      {Type::choice, "[1]", "array"},
      {Type::real_array, "{}", "object"},
      {Type::integer_array, R"("x")", "string"},
      {Type::bytes, "[1]", "array"},
      {Type::table, "5", "number"},
      // inside a value of the right kind
      {Type::real_array, R"([1, "x"])", "string"},
      {Type::integer_array, "[1, 1.5]", "number"},
      {Type::bytes, "{}", "base64"},
      {Type::bytes, R"({"base64": 1})", "base64"},
      {Type::table, R"({"rows": []})", "columns"},
      {Type::table, R"({"columns": 1, "rows": []})", "number"},
      {Type::table, R"({"columns": [1], "rows": []})", "number"},
      {Type::table, R"({"columns": []})", "rows"},
      {Type::table, R"({"columns": [], "rows": 1})", "number"},
      {Type::table, R"({"columns": [], "rows": [1]})", "number"},
      {Type::table, R"({"columns": ["a"], "rows": [[{}]]})", "object"},
      {Type::table, R"({"columns": ["a"], "rows": [[18446744073709551615]]})", "table cell"},
  };
  for(std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(static_cast<int>(i));
    auto const decoded = value_from_json(json::parse(cases[i].text), cases[i].type);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, Code::invalid_argument);
    EXPECT_NE(decoded.error().message.find(cases[i].found), std::string::npos) << decoded.error().message;
  }
}

TEST(Codec, ATruncatedFrameIsRejected) {
  Frame frame;
  frame.stream = "spectrum";
  frame.time_start = std::chrono::system_clock::from_time_t(0);
  frame.time = frame.time_start;
  frame.x = Axis{.points = Grid{.start = 0.0, .stop = 10.0, .count = 2}, .unit = "Hz"};
  frame.channels = {Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{1.0F, 2.0F}}};
  auto const message = encode_frame(frame, "d1");

  std::uint32_t header_length = 0;
  for(std::size_t i = 0; i < 4; ++i) {
    header_length |= static_cast<std::uint32_t>(static_cast<unsigned char>(message[i])) << (8 * i);
  }
  auto const pad = (4 - (header_length % 4)) % 4;

  auto const too_short_for_length = decode_frame(message.substr(0, 3));
  ASSERT_FALSE(too_short_for_length.has_value());
  EXPECT_EQ(too_short_for_length.error().code, Code::invalid_argument);

  auto const header_cut = decode_frame(message.substr(0, 4 + header_length - 1));
  ASSERT_FALSE(header_cut.has_value());
  EXPECT_EQ(header_cut.error().code, Code::invalid_argument);

  auto const data_cut = decode_frame(message.substr(0, message.size() - 1));
  ASSERT_FALSE(data_cut.has_value());
  EXPECT_EQ(data_cut.error().code, Code::invalid_argument);

  auto const no_data = decode_frame(message.substr(0, 4 + header_length + pad));
  ASSERT_FALSE(no_data.has_value());
  EXPECT_EQ(no_data.error().code, Code::invalid_argument);

  auto const data_grown = decode_frame(std::string(message) + "x");
  ASSERT_FALSE(data_grown.has_value());
  EXPECT_EQ(data_grown.error().code, Code::invalid_argument);
}

TEST(Codec, AFrameTimeWithAnEmptyFractionIsRejected) {
  // The time holds "." with no digits.
  json const header = {
      {"device", "d1"},
      {"stream", "s"},
      {"sequence", 1},
      {"settings_sequence", 1},
      {"time_start", "1970-01-01T00:00:00.Z"},
      {"time", "1970-01-01T00:00:00.Z"},
      {"device_sweep_count", nullptr},
      {"x", {{"start", 0.0}, {"stop", 1.0}, {"count", 0}, {"unit", "Hz"}}},
      {"y", nullptr},
      {"channels", json::array()},
      {"provenance", json::object()},
      {"info", json::object()},
      {"complete", true},
      {"gap", false},
      {"uncalibrated", false},
      {"overload", false},
  };
  auto const decoded = decode_frame(header_message(header));
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, Code::invalid_argument);
  EXPECT_NE(decoded.error().message.find("fraction"), std::string::npos) << decoded.error().message;
}

TEST(Codec, AFrameAxisWithoutStopIsRejected) {
  // A start but no stop.
  json const header = {
      {"device", "d1"},
      {"stream", "s"},
      {"sequence", 1},
      {"settings_sequence", 1},
      {"time_start", "1970-01-01T00:00:00.000000Z"},
      {"time", "1970-01-01T00:00:00.000000Z"},
      {"device_sweep_count", nullptr},
      {"x", {{"start", 0.0}, {"unit", "Hz"}}},
      {"y", nullptr},
      {"channels", json::array()},
      {"provenance", json::object()},
      {"info", json::object()},
      {"complete", true},
      {"gap", false},
      {"uncalibrated", false},
      {"overload", false},
  };
  auto const decoded = decode_frame(header_message(header));
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, Code::invalid_argument);
  EXPECT_NE(decoded.error().message.find("start/stop/count"), std::string::npos) << decoded.error().message;
}

TEST(Codec, AHeaderWithABrokenFieldIsRejected) {
  auto const base = [] {
    json header = json::object();
    header["device"] = "d1";
    header["stream"] = "s";
    header["sequence"] = 1;
    header["settings_sequence"] = 1;
    header["time_start"] = "1970-01-01T00:00:00.000000Z";
    header["time"] = "1970-01-01T00:00:00.000000Z";
    header["device_sweep_count"] = nullptr;
    header["x"] = {{"start", 0.0}, {"stop", 1.0}, {"count", 1}, {"unit", "Hz"}};
    header["y"] = nullptr;
    header["channels"] = json::array();
    header["provenance"] = json::object();
    header["info"] = json::object();
    header["complete"] = true;
    header["gap"] = false;
    header["uncalibrated"] = false;
    header["overload"] = false;
    return header;
  }();
  ASSERT_TRUE(decode_frame(header_message(base)).has_value()) << "the unbroken header decodes";

  std::vector<std::pair<std::string, std::function<void(json &)>>> const cases = {
      {"a missing x", [](json &header) { header.erase("x"); }},
      {"a missing channels", [](json &header) { header.erase("channels"); }},
      {"a missing provenance", [](json &header) { header.erase("provenance"); }},
      {"a negative sequence", [](json &header) { header["sequence"] = -1; }},
      {"a month out of range", [](json &header) { header["time_start"] = "2026-13-01T00:00:00.000000Z"; }},
      {"a year the clock cannot hold", [](json &header) { header["time_start"] = "9999-12-31T23:59:59.999999Z"; }},
      {"a complete that is not a boolean", [](json &header) { header["complete"] = "yes"; }},
      {"a device that is not a text", [](json &header) { header["device"] = 5; }},
      {"an x start that is not a number", [](json &header) { header["x"]["start"] = "0"; }},
      {"an x stop that is not a number", [](json &header) { header["x"]["stop"] = "1"; }},
      {"an x unit that is not a text", [](json &header) { header["x"]["unit"] = 5; }},
      {"a count above 32 bits", [](json &header) { header["x"]["count"] = std::uint64_t{1} << 32U; }},
      {"points that are not an array", [](json &header) { header["x"] = {{"points", 1}, {"unit", "Hz"}}; }},
      {"a point that is not a number", [](json &header) { header["x"] = {{"points", {"a"}}, {"unit", "Hz"}}; }},
      {"a channel that is not an object", [](json &header) { header["channels"] = {1}; }},
      {"a channel unit that is not a text", [](json &header) { header["channels"] = {{{"id", "c"}, {"unit", 1}, {"complex", false}}}; }},
      {"a complex that is not a boolean", [](json &header) { header["channels"] = {{{"id", "c"}, {"unit", ""}, {"complex", 1}}}; }},
      {"a channel without its data", [](json &header) { header["channels"] = {{{"id", "c"}, {"unit", ""}, {"complex", false}}}; }},
      {"axis counts past 64 bits",
       [](json &header) {
         header["x"]["count"] = 4294967295U;
         header["y"] = {{"start", 0.0}, {"stop", 1.0}, {"count", 4294967295U}, {"unit", "s"}};
         header["channels"] = {{{"id", "c"}, {"unit", ""}, {"complex", true}}};
       }},
      {"an info that is not an object", [](json &header) { header["info"] = 1; }},
      {"a gap that is not a boolean", [](json &header) { header["gap"] = 1; }},
      {"an uncalibrated that is not a boolean", [](json &header) { header["uncalibrated"] = 1; }},
      {"an overload that is not a boolean", [](json &header) { header["overload"] = 1; }},
      {"a sweep count that is not a number", [](json &header) { header["device_sweep_count"] = "1"; }},
  };
  for(auto const &[what, mutate] : cases) {
    SCOPED_TRACE(what);
    auto header = base;
    mutate(header);
    auto const decoded = decode_frame(header_message(header));
    ASSERT_FALSE(decoded.has_value()) << what;
    EXPECT_EQ(decoded.error().code, Code::invalid_argument) << what;
  }
}

TEST(Codec, AFrameWithoutCompleteReadsAsWhole) {
  auto const header = json::parse(R"({
    "device": "d1", "stream": "s", "sequence": 1, "settings_sequence": 1,
    "time_start": "1970-01-01T00:00:00.000000Z", "time": "1970-01-01T00:00:00.000000Z",
    "device_sweep_count": null, "x": {"start": 0.0, "stop": 1.0, "count": 1, "unit": "Hz"},
    "y": null, "channels": [], "provenance": {}, "info": {},
    "gap": false, "uncalibrated": false, "overload": false
  })");
  auto const decoded = decode_frame(header_message(header));
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  EXPECT_TRUE(decoded->second.complete);
}

TEST(Codec, AnAxisAndARangeAreFinite) {
  json const header{{"device", "d"},
                    {"stream", "s"},
                    {"x", {{"start", "nan"}, {"stop", 1}, {"count", 0}, {"unit", "Hz"}}},
                    {"y", nullptr},
                    {"channels", json::array()},
                    {"provenance", json::object()},
                    {"info", json::object()},
                    {"device_sweep_count", nullptr},
                    {"time_start", "2026-12-10T10:42:54Z"},
                    {"time", "2026-12-10T10:42:55Z"}};
  json good = header;
  good["x"]["start"] = 0;
  ASSERT_TRUE(decode_frame(header_message(good)).has_value()) << decode_frame(header_message(good)).error().message;
  EXPECT_FALSE(decode_frame(header_message(header)).has_value());
  json points = header;
  points["x"] = {{"points", json::array({"inf"})}, {"unit", "Hz"}};
  EXPECT_FALSE(decode_frame(header_message(points)).has_value());

  for(char const *parameter : {R"({"id":"p","ranges":[{"min":0,"max":"inf"}]})", R"({"id":"p","allowed":["-inf"]})"}) {
    json const schema{{"parameters", json::array({json::parse(parameter)})}};
    EXPECT_FALSE(schema_from_json(schema).has_value()) << parameter;
  }
}

TEST(Codec, ABadBase64IsRejected) {
  auto const wrong_length = value_from_json(json{{"base64", "A"}}, Type::bytes);
  ASSERT_FALSE(wrong_length.has_value());
  EXPECT_EQ(wrong_length.error().code, Code::invalid_argument);
  auto const outside_alphabet = value_from_json(json{{"base64", "A!A="}}, Type::bytes);
  ASSERT_FALSE(outside_alphabet.has_value());
  EXPECT_EQ(outside_alphabet.error().code, Code::invalid_argument);
}

TEST(Codec, ValuesFromANonObjectAreRejected) {
  auto const array = values_from_json(json::array());
  ASSERT_FALSE(array.has_value());
  EXPECT_EQ(array.error().code, Code::invalid_argument);
}

TEST(Codec, AFrameWithoutDeviceSweepCountEncodesNull) {
  Frame frame;
  frame.stream = "spectrum";
  frame.time_start = std::chrono::system_clock::from_time_t(0);
  frame.time = frame.time_start;
  frame.x = Axis{.points = Grid{.start = 0.0, .stop = 1.0, .count = 1}, .unit = "Hz"};
  frame.channels = {Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{1.0F}}};
  auto const message = encode_frame(frame, "d1");
  auto const header_length = message_header_length(message);
  auto const header = json::parse(message.substr(4, header_length));
  EXPECT_TRUE(header["device_sweep_count"].is_null());
  auto const decoded = decode_frame(message);
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  EXPECT_FALSE(decoded->second.device_sweep_count.has_value());
}

TEST(Codec, AFrameCarriesASweepCountAboveInt64) {
  Frame frame;
  frame.stream = "spectrum";
  frame.time_start = std::chrono::system_clock::from_time_t(0);
  frame.time = frame.time_start;
  frame.device_sweep_count = 9223372036854775808ULL; // 2^63: above int64, within the uint64 field
  frame.x = Axis{.points = Grid{.start = 0.0, .stop = 1.0, .count = 1}, .unit = "Hz"};
  frame.channels = {Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>{1.0F}}};
  auto const decoded = decode_frame(encode_frame(frame, "d1"));
  ASSERT_TRUE(decoded.has_value()) << (decoded ? "" : decoded.error().message);
  ASSERT_TRUE(decoded->second.device_sweep_count.has_value());
  EXPECT_EQ(*decoded->second.device_sweep_count, 9223372036854775808ULL);
}

TEST(Codec, AnErrorEncodesItsCodeName) {
  EXPECT_EQ(to_json(Error{.code = Code::busy, .message = "device busy", .id = "rbw"}),
            (json{{"code", "busy"}, {"message", "device busy"}, {"target", "rbw"}}));
  auto const without_target = to_json(Error{.code = Code::timeout, .message = "no answer", .id = ""});
  EXPECT_EQ(without_target, (json{{"code", "timeout"}, {"message", "no answer"}}));
  EXPECT_FALSE(without_target.contains("target"));
  EXPECT_EQ(to_json(Error{.code = Code::disconnected, .message = "gone", .id = ""})["code"], "disconnected");
}

namespace {

// As `date -u`; the dates sit on the edges of the calendar arithmetic.
struct FrameTime {
  std::string_view text;
  std::int64_t seconds;
  std::int64_t micros;
};

class CodecTime : public ::testing::TestWithParam<FrameTime> {};

TEST(CodecFrame, ARunningSweepIsCutAtThePointsOfBothAxes) {
  Frame frame;
  frame.stream = "waterfall";
  frame.x = Axis{.points = Grid{.start = 1, .stop = 2, .count = 2}, .unit = "Hz"};
  frame.y = Axis{.points = Grid{.start = 0, .stop = 1, .count = 2}, .unit = "s"};
  frame.channels = {Channel{.id = "a", .unit = "dBm", .data = std::vector<float>(4)}};
  frame.complete = false;
  for(auto const &[swept, kept] : {std::pair{3U, 3U}, std::pair{10U, 4U}}) {
    frame.swept = swept;
    auto const decoded = decode_frame(encode_frame(frame, "d1"));
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->second.swept, kept);
  }
}

} // namespace

TEST_P(CodecTime, AFrameTimeIsWrittenAndReadAsItsUtcInstant) {
  auto const &[text, seconds, micros] = GetParam();
  auto const instant = std::chrono::system_clock::time_point{std::chrono::seconds{seconds} + std::chrono::microseconds{micros}};
  EXPECT_EQ(format_iso_utc(instant), text);
  auto const parsed = parse_iso_utc(text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed.value(), instant);
}

INSTANTIATE_TEST_SUITE_P(
    Calendar, CodecTime,
    ::testing::Values(FrameTime{"1970-01-01T00:00:00.000000Z", 0, 0}, FrameTime{"1969-12-31T23:59:59.999999Z", -1, 999999},
                      FrameTime{"1900-03-01T00:00:00.000000Z", -2203891200, 0}, FrameTime{"1999-12-31T23:59:59.000001Z", 946684799, 1},
                      FrameTime{"2000-02-29T00:00:00.000000Z", 951782400, 0}, FrameTime{"2000-03-01T00:00:00.000000Z", 951868800, 0},
                      FrameTime{"2024-12-31T23:59:59.500000Z", 1735689599, 500000}, FrameTime{"2025-01-31T12:00:00.000000Z", 1738324800, 0},
                      FrameTime{"2100-03-01T00:00:00.000000Z", 4107542400, 0},
                      // 2^63 ns on either side of 1970.
                      FrameTime{"1677-09-21T00:12:44.000000Z", -9223372036, 0}, FrameTime{"2262-04-11T23:47:16.854775Z", 9223372036, 854775}));

TEST(Codec, AShortOrMissingFractionOfAFrameTimeReadsAsMicroseconds) {
  auto const instant = [](std::int64_t micros) { return std::chrono::system_clock::time_point{std::chrono::microseconds{micros}}; };
  for(auto const &[text, micros] : std::vector<std::pair<std::string_view, std::int64_t>>{
          {"1970-01-01T00:00:01Z", 1000000}, {"1970-01-01T00:00:01.5Z", 1500000}, {"1970-01-01T00:00:01.000025Z", 1000025}}) {
    auto const parsed = parse_iso_utc(text);
    ASSERT_TRUE(parsed.has_value()) << text << ": " << parsed.error().message;
    EXPECT_EQ(parsed.value(), instant(micros)) << text;
  }
}

TEST(Codec, AFrameTimeThatIsNoUtcInstantIsRefused) {
  for(std::string_view const text :
      {"2026-02-31T00:00:00Z", "2026-01-01T-1:00:00Z", "2026-00-10T10:00:00Z", "2026-13-10T10:00:00Z", "2026-12-00T10:00:00Z", "2026-12-32T10:00:00Z",
       "2026-12-10T24:00:00Z", "2026-12-10T10:60:00Z", "2026-12-10T10:00:60Z", "2026-12-10T10:00:00", "2026-12-10T10:00Z", "2026-12-10 10:00:00Z",
       "2026-12-10T10:00:00.1234567Z", "2026-12-10T10:00:00.12x4Z", "2026-12-10T10:00:00+01Z",
       // One step past either end of a nanosecond clock.
       "1677-09-21T00:12:43.000000Z", "2262-04-11T23:47:16.854776Z", "2262-04-11T23:47:17.000000Z"}) {
    auto const parsed = parse_iso_utc(text);
    ASSERT_FALSE(parsed.has_value()) << text;
    EXPECT_EQ(parsed.error().code, Code::invalid_argument) << text;
  }
}

TEST(Codec, AnIntegerIsReadUpToTheLargestOfInt64) {
  auto const largest = value_from_json(json::parse("9223372036854775807"), Type::integer);
  ASSERT_TRUE(largest.has_value()) << largest.error().message;
  EXPECT_EQ(std::get<std::int64_t>(largest.value()), std::numeric_limits<std::int64_t>::max());
  auto const above = value_from_json(json::parse("9223372036854775808"), Type::integer);
  ASSERT_FALSE(above.has_value());
  EXPECT_EQ(above.error().code, Code::invalid_argument);
}

TEST(Codec, AHeaderThatEndsTheMessageAndAnEmptyAxisAreRead) {
  auto header = json::parse(R"({
    "device": "d1", "stream": "s", "sequence": 1, "settings_sequence": 1,
    "time_start": "1970-01-01T00:00:00.000000Z", "time": "1970-01-01T00:00:00.000000Z",
    "device_sweep_count": null, "y": null, "x": {"start": 0.0, "stop": 1.0, "count": 4294967295, "unit": "Hz"},
    "channels": [], "provenance": {}, "info": {}, "gap": false, "uncalibrated": false, "overload": false
  })");
  // A header whose length is a multiple of four takes no pad.
  while(header.dump().size() % 4 != 0) {
    header["stream"] = header["stream"].get<std::string>() + "s";
  }
  auto const widest = decode_frame(header_message(header));
  ASSERT_TRUE(widest.has_value()) << widest.error().message;
  EXPECT_EQ(std::get<Grid>(widest->second.x.points).count, std::numeric_limits<std::uint32_t>::max());

  header["x"]["count"] = 0;
  header["channels"] = {{{"id", "c"}, {"unit", ""}, {"complex", false}}};
  auto const empty = decode_frame(header_message(header));
  ASSERT_TRUE(empty.has_value()) << empty.error().message;
  EXPECT_TRUE(std::get<std::vector<float>>(empty->second.channels.at(0).data).empty());
}

TEST(Codec, ATextNestedDeeperThanAnyMessageIsNotParsed) {
  auto const nested = [](std::size_t depth, std::string const &inside) { return std::string(depth, '[') + inside + std::string(depth, ']'); };
  auto const refused = [](std::string const &text) { return parsed_json(text).is_discarded(); };
  EXPECT_FALSE(refused(nested(32, "")));
  EXPECT_TRUE(refused(nested(33, "")));
  EXPECT_TRUE(refused(nested(100000, "")));
  std::string objects;
  for(int i = 0; i < 33; ++i) {
    objects += R"({"a":1,"b":)";
  }
  EXPECT_TRUE(refused(objects + "0" + std::string(33, '}')));
  // Depth counts, not the number of brackets: siblings close before the next one opens.
  std::string siblings = "[";
  for(int i = 0; i < 100; ++i) {
    siblings += R"({"a":[1]},)";
  }
  EXPECT_FALSE(refused(siblings + "0]"));
  // Brackets inside a string nest nothing, also after an escaped quote; a string that ends in a backslash does end.
  std::string const brackets(40, '[');
  EXPECT_FALSE(refused('"' + brackets + '"'));
  EXPECT_FALSE(refused(R"("a\")" + brackets + '"'));
  EXPECT_TRUE(refused(R"(["a\\",)" + nested(32, "") + "]"));
}
