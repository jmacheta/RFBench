// Fuzz target: the input is a session of three clients with the simulated devices. Values come from the schema the clients
// received, params from templates with one field changed. What the protocol document promises is checked on every message.
#include "fuzz_manager.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using nlohmann::json;
using rfbench::server::ClientId;
using rfbench::server::DeviceManager;
namespace device = rfbench::device;

constexpr int inputs_per_manager = 200;
constexpr std::size_t max_steps = 200;
constexpr std::size_t shown_detail = 4000; // bytes
constexpr auto poll_interval = std::chrono::milliseconds{5};
constexpr auto answer_limit = std::chrono::seconds{60}; // an instrumented build on a busy machine

[[noreturn]] void broken(std::string const &what, json const &detail) {
  std::println(stderr, "PROTOCOL VIOLATION: {}\n{}", what, detail.dump().substr(0, shown_detail));
  std::abort();
}

// The input as a source of choices; zeros once it is used up.
class Source {
public:
  explicit Source(std::span<std::uint8_t const> bytes_) : bytes(bytes_) {}

  [[nodiscard]] bool empty() const { return at >= bytes.size(); }

  std::size_t below(std::size_t count) {
    std::size_t value = next();
    if(count > 256) {
      value = (value * 256) + next();
    }
    return count == 0 ? 0 : value % count;
  }

  template <class C> auto const &pick(C const &from) { return from[below(from.size())]; }

private:
  std::uint8_t next() { return at < bytes.size() ? bytes[at++] : std::uint8_t{0}; }

  std::span<std::uint8_t const> bytes;
  std::size_t at = 0;
};

std::array<char const *, 9> const addresses{"sim:analyzer?speed=1000",
                                            "sim:vna?speed=1000&ecal=12",
                                            "sim:ecal",
                                            "sim:analyzer?speed=1000&disconnect_after=3",
                                            "sim:analyzer?speed=1000&fail_open=1",
                                            "sim:analyzer?speed=20&cable=1&rx_channels=2",
                                            "sim:analyzer?speed=1000&seed=2",
                                            "sim:vna?speed=1000&disconnect_after=2",
                                            "sim:nothing?x=1"};

struct Template {
  char const *method;
  char const *params;
};

// "$x", "$y": two channels of the stream; "$op": a running operation; "$other": another open device.
std::array const templates{
    Template{
        .method = "measure.set",
        .params =
            R"({"traces":[{"id":1,"mode":"average","count":3},{"id":2,"source":"$x","mode":"max_hold","math":"/T2M3","offset":-3},{"id":12,"mode":"min_hold","math":"-T1","smoothing":5}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"markers":[{"id":"M1","kind":"peak"},{"id":"M2","kind":"next_peak","of":"M1"},{"id":"M3","kind":"x","x":1e8,"reference":"M1"},{"id":"M4","kind":"ndb","of":"M1","db":3},{"id":"M5","kind":"noise","x":1e8,"channel":"$y"},{"id":"M6","kind":"min","memory":1}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"limits":[{"id":"L1","kind":"upper","unit":"dBm","points":[{"x":0,"y":-50},{"x":6e9,"y":-20}]},{"id":"L2","kind":"lower","unit":"dB","relative":true,"reference":"M1","points":[{"x":0,"y":-50},{"x":6e9,"y":-20}]}],"markers":[{"id":"M1","kind":"peak"}],"stop_on_fail":true})"},
    Template{.method = "measure.set", .params = R"({"ripple":[{"id":"R1","trace_no":1,"format":"logmag","bands":[{"f1":1e6,"f2":5e9,"max":1}]}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"time_domain":{"mode":"bandpass","window":"kaiser","points":101,"gate":{"on":true,"start":0,"stop":1e-8,"shape":"normal"}},"delay_aperture":3})"},
    Template{.method = "measure.set", .params = R"({"time_domain":{"mode":"lowpass_step","start":0,"stop":1e-8,"points":51,"velocity_factor":0.7}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"port_extension":{"on":true,"ports":[{"delay":1e-9,"loss":0.1,"loss_hz":1e9},{"delay":0}]},"fixtures":[{"name":"f","port":1,"points":[[0,0,0,1,0,1,0,0,0],[9e9,0,0,0,1,0,1,0,0]]}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"transducers":[{"name":"cable","kind":"loss","points":[[1,0],[6e9,5]]},{"name":"ant","kind":"antenna","points":[[1,10],[6e9,30]]}]})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"channel_power","start":9e7,"stop":1.1e8}})"},
    Template{.method = "measure.set",
             .params = R"({"measurement":{"id":"aclr","start":9.9e7,"stop":1.01e8,"adjacent":[{"offset":2e6,"bandwidth":1e6}]}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"obw","mode":"db_down","db_down":3}})"},
    Template{.method = "measure.set",
             .params = R"({"measurement":{"id":"cnr","start":9.9e7,"stop":1.01e8,"noise_offset":3e6,"noise_bandwidth":1e6}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"harmonics","count":3,"window":1e6}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"toi","window":1e5}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"peak_table","peaks":10,"threshold":-80}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"burst","db":3}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"gate","gate_start":0,"gate_stop":1}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"am"}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"cable_loss","start":1e6,"stop":1e9,"length":2}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"measurement":{"id":"phase_noise","offsets":[1e3,1e4],"offset_limits":[-80,null],"sides":"better","int_start":1e3,"int_stop":1e6}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"measurement":{"id":"sem","start":9.9e7,"stop":1.01e8,"segments":[{"start":1e6,"stop":2e6,"side":"both","dbc":-30,"ibw":1e5}]}})"},
    Template{.method = "measure.set",
             .params = R"({"measurement":{"id":"spurious","ranges":[{"start":9e7,"stop":1.1e8,"limit":-60}],"exclude":1e6}})"},
    Template{.method = "measure.set", .params = R"({"spectrum":{"rbw":1000,"window":"hann","detector":"peak"}})"},
    Template{.method = "measure.set", .params = R"({"iq_view":{"demod":"fm","span":0.001,"bandwidth":1e5,"low_pass":1e4,"deemphasis":5e-5}})"},
    Template{.method = "measure.set", .params = R"({})"},
    Template{.method = "measure.reset", .params = R"({})"},
    Template{.method = "measure.store", .params = R"({"trace":1})"},
    Template{.method = "measure.store", .params = R"({"trace":2,"memory":3})"},
    Template{.method = "measure.clear", .params = R"({"trace":1})"},
    Template{.method = "measure.save", .params = R"({"trace":1})"},
    Template{.method = "measure.load", .params = R"({"trace":2,"file":"$file"})"},
    Template{.method = "measure.limit.export", .params = R"({"id":"L1","format":"csv"})"},
    Template{.method = "measure.limit.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.ripple.export", .params = R"({"id":"R1"})"},
    Template{.method = "measure.ripple.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.transducer.export", .params = R"({"name":"cable","format":"csv"})"},
    Template{.method = "measure.transducer.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.fixture.import", .params = R"({"port":1,"name":"f","file":"$file"})"},
    Template{.method = "measure.extension.auto", .params = R"({"port":1})"},
    Template{.method = "record.start", .params = R"({"seconds":0.02})"},
    Template{.method = "record.start", .params = R"({"bytes":65536})"},
    Template{.method = "record.stop", .params = R"({})"},
    Template{.method = "recordings.list", .params = R"({})"},
    Template{.method = "recordings.delete", .params = R"({"name":"$recording"})"},
    Template{.method = "calibration.detect", .params = R"({"ecal":"$other"})"},
    Template{.method = "calibration.run", .params = R"({"ecal":"$other","ports":{"1":"auto","2":"auto"}})"},
    Template{.method = "calibration.clear", .params = R"({})"},
    Template{.method = "calibration.save", .params = R"({})"},
    Template{.method = "calibration.load", .params = R"({})"},
    Template{.method = "calibration.load", .params = R"({"file":"$file","force":true})"},
    Template{.method = "calibration.manual.start", .params = R"({"ports":[1]})"},
    Template{.method = "calibration.manual.start", .params = R"({"ports":[1,2]})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"open:1"})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"short:1"})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"load:1"})"},
    Template{.method = "calibration.manual.solve", .params = R"({})"},
    Template{.method = "calibration.manual.abandon", .params = R"({})"},
    Template{
        .method = "calibration.level.run",
        .params =
            R"({"name":"a","generator":"$other","loss_db":20,"start_hz":1e8,"stop_hz":2e8,"points":2,"max_points":2,"gain_points":0,"settle_ms":1})"},
    Template{
        .method = "calibration.level.run",
        .params =
            R"({"name":"b","generator":"manual","loss_db":20,"start_hz":1e8,"stop_hz":2e8,"points":2,"max_points":2,"gain_points":0,"settle_ms":1})"},
    Template{.method = "calibration.level.continue", .params = R"({"operation":"$op"})"},
    Template{.method = "calibration.level.list", .params = R"({})"},
    Template{.method = "calibration.level.load", .params = R"({"name":"a"})"},
    Template{.method = "calibration.level.clear", .params = R"({})"},
    Template{.method = "calibration.level.rename", .params = R"({"name":"a","to":"b"})"},
    Template{.method = "calibration.level.delete", .params = R"({"name":"b"})"},
    Template{.method = "calibration.level.export", .params = R"({"name":"a"})"},
    Template{.method = "calibration.level.import", .params = R"({"name":"a","file":"$file"})"},
    Template{.method = "calibration.level.import", .params = R"({"name":"a","file":{"base64":"MWU4LC01MAoyZTgsLTUxCg=="}})"},
    Template{.method = "calibration.kit.list", .params = R"({})"},
    Template{.method = "calibration.kit.save", .params = R"({"kit":{"name":"k"}})"},
    Template{.method = "calibration.kit.delete", .params = R"({"name":"k"})"},
    Template{.method = "run.start",
             .params = R"({"profile":{"id":"p","limits":[{"start":-2e6,"stop":2e6,"level":-60,"unit":"dBm","from":"zero"}],)"
                       R"("steps":[{"id":"a","action":"sweep","start":9e7,"stop":1.1e8,"conditions":{"rbw":1e5}},{"id":"b","action":"remeasure"}]},)"
                       R"("inputs":{}})"},
    Template{.method = "run.estimate",
             .params =
                 R"({"profile":{"id":"p","steps":[{"id":"a","action":"sweep","start":9e7,"stop":1.1e8,"conditions":{"rbw":1e5}}]},"inputs":{}})"},
    Template{.method = "run.profiles", .params = R"({})"},
    Template{.method = "measure.methods", .params = R"({})"},
    Template{.method = "device.autoset", .params = R"({})"},
    Template{.method = "device.preset", .params = R"({})"},
    Template{.method = "response.run",
             .params = R"({"generator":"$other","sweep":"frequency","start":9e7,"stop":1.1e8,"points":3,"level_dbm":-30,"settle_ms":1})"},
    Template{.method = "run.continue", .params = R"({"steps":["a"]})"},
    Template{.method = "run.stop", .params = R"({})"},
    Template{.method = "run.clear", .params = R"({})"},
    Template{.method = "monitor.start", .params = R"({"threshold":-60,"hold_s":0})"},
    Template{.method = "monitor.stop", .params = R"({})"},
    Template{.method = "monitor.clear", .params = R"({})"},
    Template{.method = "monitor.events", .params = R"({})"},
    Template{.method = "monitor.logs", .params = R"({})"},
    Template{.method = "monitor.delete", .params = R"({"name":"a"})"},
};

// What one client was told of one device.
struct Seen {
  std::optional<device::Schema> schema; // of the current watch
  std::uint64_t settings_sequence = 0;
  std::map<std::string, std::uint64_t> sequences; // per stream
};

struct Pending {
  std::string method;
  json params;
};

struct Client {
  ClientId id;
  std::map<int, Pending> pending;
  std::set<std::string> operations; // started here, not done
  std::map<std::string, Seen> seen;
  std::set<std::string> watched; // a device.watch was answered and nothing ended it
};

bool fits(device::Parameter const &parameter, device::Value const &value) {
  using device::Type;
  if(std::holds_alternative<std::monostate>(value)) {
    return true;
  }
  auto const inside = [&](double number) {
    double const slack = 1e-6 + (1e-9 * std::abs(number));
    bool const in_range = parameter.ranges.empty() || std::ranges::any_of(parameter.ranges, [&](device::Range const &range) {
                            return number >= range.min - slack && number <= range.max + slack;
                          });
    bool const is_allowed =
        parameter.allowed.empty() || std::ranges::any_of(parameter.allowed, [&](double allowed) { return std::abs(number - allowed) <= slack; });
    return in_range && is_allowed;
  };
  switch(parameter.type) {
  case Type::real:
    return inside(std::get<double>(value));
  case Type::integer:
    return inside(static_cast<double>(std::get<std::int64_t>(value)));
  case Type::choice:
    return std::ranges::contains(parameter.choices, std::get<std::string>(value), &device::Choice::id);
  default:
    return true;
  }
}

class Session {
public:
  explicit Session(DeviceManager &manager_) : manager(manager_) {
    for(auto &client : clients) {
      connect(client);
    }
  }

  void run(Source &source) {
    for(std::size_t step = 0; step < max_steps && !source.empty(); ++step) {
      one_step(source);
    }
  }

  // Everything asked is answered, every operation ends, every device closes.
  void finish() {
    for(auto &client : clients) {
      for(auto const &operation : client.operations) {
        send(client, "operation.cancel", {{"operation", operation}});
      }
    }
    settle(true);
    for(std::string const &id : open_devices()) {
      send(clients[0], "device.close", {{"device", id}, {"force", true}});
    }
    settle(true);
    for(auto &client : clients) {
      manager.disconnect(client.id);
    }
  }

private:
  void connect(Client &client) {
    client = Client{.id = manager.connect(), .pending = {}, .operations = {}, .seen = {}, .watched = {}};
    send(client, "hello", {{"protocol", 2}});
  }

  void send(Client &client, std::string const &method, json params) {
    int const id = ++next_id;
    json const request{{"id", id}, {"method", method}, {"params", params}};
    client.pending.emplace(id, Pending{.method = method, .params = std::move(params)});
    manager.request(client.id, request);
  }

  [[nodiscard]] std::vector<std::string> open_devices() const { return {devices.begin(), devices.end()}; }

  std::string some_device(Source &source) {
    auto const open = open_devices();
    return open.empty() ? std::string{"sim_none"} : source.pick(open);
  }

  // The latest schema any client has of the device.
  [[nodiscard]] device::Schema const *schema_of(std::string const &id) const {
    auto const found = schemas.find(id);
    return found == schemas.end() ? nullptr : &found->second;
  }

  // NOLINTBEGIN(readability-magic-numbers): the numbers are weights of the choices
  void one_step(Source &source) {
    Client &client = clients[source.below(clients.size())];
    switch(source.below(14)) {
    case 0:
      send(client, "device.open", {{"address", source.pick(addresses)}});
      break;
    case 1:
      send(client, "device.close", {{"device", some_device(source)}, {"force", source.below(2) == 0}});
      break;
    case 2:
    case 3:
      watch(client, source);
      break;
    case 4:
      send(client, "device.unwatch", {{"device", some_device(source)}});
      break;
    case 5:
      send(client, "device.read", {{"device", some_device(source)}, {"refresh", source.below(2) == 0}});
      break;
    case 6:
    case 7:
    case 8:
      write(client, source);
      break;
    case 9:
      run_action(client, source);
      break;
    case 10:
    case 11:
      from_template(client, source);
      break;
    case 12:
      switch(source.below(6)) {
      case 0:
        manager.disconnect(client.id);
        connect(client);
        break;
      case 1:
        send(client, "devices.list", json::object());
        break;
      case 2:
        send(client, "devices.discover", {{"local", true}});
        break;
      default:
        if(!client.operations.empty()) {
          send(client, "operation.cancel", {{"operation", *client.operations.begin()}});
        }
        break;
      }
      break;
    default:
      settle(false);
      break;
    }
    for(auto &one : clients) {
      receive(one, std::chrono::milliseconds{0});
    }
  }

  void watch(Client &client, Source &source) {
    std::string const id = some_device(source);
    json params{{"device", id}};
    if(auto const *const schema = schema_of(id); schema != nullptr && !schema->streams.empty() && source.below(2) == 0) {
      static constexpr std::array modes{"latest", "all", "none"};
      params["streams"] = {{source.pick(schema->streams).id, source.pick(modes)}};
    }
    send(client, "device.watch", std::move(params));
  }

  static json value_for(device::Parameter const &parameter, Source &source) {
    static std::array const odd{json(nullptr), json(true), json(-1), json(0), json(1e300), json("nan"), json("x"), json::array(), json::object()};
    if(source.below(8) == 0) {
      return source.pick(odd);
    }
    switch(parameter.type) {
    case device::Type::boolean:
      return source.below(2) == 0;
    case device::Type::choice:
      return parameter.choices.empty() ? json("") : json(source.pick(parameter.choices).id);
    case device::Type::integer:
    case device::Type::real: {
      auto number = static_cast<double>(source.below(65536));
      if(!parameter.allowed.empty()) {
        number = source.pick(parameter.allowed);
      } else if(!parameter.ranges.empty()) {
        auto const &range = source.pick(parameter.ranges);
        number = range.min + ((range.max - range.min) * static_cast<double>(source.below(257)) / 256);
      }
      return parameter.type == device::Type::integer ? json(std::llround(number)) : json(number);
    }
    default:
      return source.pick(odd);
    }
  }

  void write(Client &client, Source &source) {
    std::string const id = some_device(source);
    auto const *const schema = schema_of(id);
    if(schema == nullptr || schema->parameters.empty()) {
      send(client, "device.write", {{"device", id}, {"changes", json::array()}});
      return;
    }
    json changes = json::array();
    for(std::size_t count = 1 + source.below(3); count > 0; --count) {
      auto const &parameter = source.pick(schema->parameters);
      changes.push_back(json::array({parameter.id, value_for(parameter, source)}));
    }
    send(client, "device.write", {{"device", id}, {"changes", std::move(changes)}});
  }

  void run_action(Client &client, Source &source) {
    std::string const id = some_device(source);
    auto const *const schema = schema_of(id);
    if(schema == nullptr || schema->actions.empty()) {
      send(client, "device.run", {{"device", id}, {"action", "none"}});
      return;
    }
    auto const &action = source.pick(schema->actions);
    json arguments = json::object();
    for(auto const &argument : action.arguments) {
      arguments[argument.id] = value_for(argument, source);
    }
    send(client, "device.run", {{"device", id}, {"action", action.id}, {"arguments", std::move(arguments)}});
  }

  void from_template(Client &client, Source &source) {
    Template const &chosen = source.pick(templates);
    json params = json::parse(chosen.params);
    std::string const id = some_device(source);
    params["device"] = id;
    std::vector<std::string> channels{"trace[1]"};
    if(auto const *const schema = schema_of(id); schema != nullptr && !schema->streams.empty()) {
      auto const &stream = source.pick(schema->streams);
      if(std::string_view{chosen.method}.starts_with("measure.") || std::string_view{chosen.method}.starts_with("run.") ||
         std::string_view{chosen.method} == "monitor.start") {
        params["stream"] = stream.id;
      }
      channels.insert(channels.end(), stream.channels.begin(), stream.channels.end());
    }
    if(source.below(3) == 0) {
      change_a_field(params, source);
    }
    fill(params, client, channels, source);
    send(client, chosen.method, std::move(params));
  }

  // NOLINTNEXTLINE(misc-no-recursion): as deep as the templates
  void fill(json &value, Client const &client, std::vector<std::string> const &channels, Source &source) {
    if(value.is_structured()) {
      for(auto &item : value) {
        fill(item, client, channels, source);
      }
      return;
    }
    if(!value.is_string() || !value.get_ref<std::string const &>().starts_with('$')) {
      return;
    }
    std::string const name = value.get<std::string>();
    if(name == "$op") {
      value = client.operations.empty() ? "o0" : *client.operations.begin();
    } else if(name == "$other") {
      value = some_device(source);
    } else if(name == "$file") {
      value = files.empty() ? json("") : source.pick(files);
    } else if(name == "$recording") {
      value = recording;
    } else {
      value = source.pick(channels);
    }
  }

  static void change_a_field(json &params, Source &source) {
    static std::array const odd{json(nullptr), json(false),     json(-1),         json(0),   json(1),       json(1e18),     json(-1e300), json("nan"),
                                json(""),      json("average"), json(4294967298), json(2.5), json::array(), json::object(), json("inf")};
    json *field = &params;
    while(field->is_structured() && !field->empty()) {
      auto item = field->begin();
      std::advance(item, static_cast<std::ptrdiff_t>(source.below(field->size())));
      field = &*item;
      if(source.below(3) == 0) {
        break;
      }
    }
    *field = source.pick(odd);
  }

  // NOLINTEND(readability-magic-numbers)

  void settle(bool everything) {
    auto const end = std::chrono::steady_clock::now() + answer_limit;
    for(auto &client : clients) {
      while(!client.pending.empty() || (everything && !client.operations.empty())) {
        if(std::chrono::steady_clock::now() > end) {
          json waiting = client.operations;
          for(auto const &[id, asked] : client.pending) {
            waiting.push_back({asked.method, asked.params});
          }
          broken("no answer or no end of an operation", waiting);
        }
        receive(client, poll_interval);
      }
    }
  }

  void receive(Client &client, std::chrono::milliseconds wait) {
    auto const queue = manager.queue(client.id);
    if(queue == nullptr) {
      broken("a connected client has no queue", client.id);
    }
    while(auto const outgoing = queue->pop(wait)) {
      wait = std::chrono::milliseconds{0};
      if(auto const *const text = std::get_if<json>(&*outgoing); text == nullptr) {
        take_frame(client, *std::get<rfbench::server::EncodedFrame>(*outgoing));
      } else if(text->contains("event")) {
        take_event(client, *text);
      } else {
        take_answer(client, *text);
      }
    }
  }

  void take_answer(Client &client, json const &answer) {
    if(!answer.contains("id") || answer.contains("result") == answer.contains("error")) {
      broken("an answer has no id, or not one of result and error", answer);
    }
    auto const asked = client.pending.find(answer["id"].is_number_integer() ? answer["id"].get<int>() : -1);
    if(asked == client.pending.end()) {
      broken("an answer to nothing, or a second one", answer);
    }
    Pending const request = std::move(asked->second);
    client.pending.erase(asked);
    if(answer.contains("error")) {
      std::string const code = answer["error"].at("code").get<std::string>();
      if(code != "bad_request" && code != "no_such_device" && !device::code_from_name(code).has_value()) {
        broken("an error code of no table: " + request.method, answer);
      }
      return;
    }
    take_result(client, request, answer["result"]);
  }

  void take_result(Client &client, Pending const &request, json const &result) {
    std::string const &method = request.method;
    if(result.contains("file") && files.size() < 32) {
      files.push_back(result["file"]);
    }
    if(result.contains("operation")) {
      std::string const operation = result["operation"].get<std::string>();
      if(done_early.erase(operation) == 0) {
        client.operations.insert(operation);
      }
    }
    if(method == "device.open") {
      devices.insert(result.at("device").get<std::string>());
    } else if(method == "device.close" && result.at("closed").get<bool>()) {
      devices.erase(request.params["device"].get<std::string>());
    } else if(method == "device.unwatch" || method == "device.close") {
      client.seen.erase(request.params["device"].get<std::string>()); // no longer a watcher: it hears no close, and a reopened device counts from 1
    } else if(method == "record.start") {
      recording = result.at("name").get<std::string>();
    } else if(method == "device.write") {
      check_write(request.params, result);
    }
  }

  static void check_write(json const &params, json const &result) {
    json const &changes = params["changes"];
    json const &results = result.at("results");
    if(changes.size() != results.size()) {
      broken("a write answers with another number of results", {params, result});
    }
    for(std::size_t i = 0; i < changes.size(); ++i) {
      auto const outcome = results[i].at("outcome").get<std::string>();
      if(results[i].at("id") != changes[i][0] || (outcome != "applied" && outcome != "coerced" && outcome != "rejected")) {
        broken("a write result does not belong to its change", {params, result});
      }
      if(outcome == "applied" && results[i].at("value") != changes[i][1] && !(changes[i][1].is_number() && results[i].at("value").is_number())) {
        broken("applied, but another value", {params, result});
      }
    }
  }

  void take_event(Client &client, json const &message) {
    static std::set<std::string> const names = [] {
      auto const all = DeviceManager::events();
      return std::set<std::string>{all.begin(), all.end()};
    }();
    std::string const name = message["event"].get<std::string>();
    json const &params = message.at("params");
    if(!names.contains(name)) {
      broken("an event of no table", message);
    }
    if(name == "operation.done") {
      if(params.contains("result") == params.contains("error")) {
        broken("an operation ends with not one of result and error", message);
      }
      if(client.operations.erase(params.at("operation").get<std::string>()) == 0) {
        done_early.insert(params["operation"].get<std::string>());
      }
      return;
    }
    if(!params.contains("device")) {
      return;
    }
    std::string const id = params["device"].get<std::string>();
    if(name == "device.closed") {
      client.seen.erase(id);
      devices.erase(id);
      schemas.erase(id);
    } else if(name == "device.schema") {
      auto schema = device::schema_from_json(params.at("schema"));
      if(!schema.has_value()) {
        broken("a schema that does not decode", message);
      }
      client.seen[id].schema = *schema;
      schemas[id] = std::move(*schema);
    } else if(name == "device.values") {
      take_values(client.seen[id], message);
    }
  }

  static void take_values(Seen &seen, json const &message) {
    if(!seen.schema.has_value()) {
      broken("values before the schema", message);
    }
    json const &params = message["params"];
    auto const sequence = params.at("settings_sequence").get<std::uint64_t>();
    if(sequence < seen.settings_sequence) {
      broken("settings_sequence went back from " + std::to_string(seen.settings_sequence), message);
    }
    seen.settings_sequence = sequence;
    for(auto const &[id, value] : params.at("values").items()) {
      auto const *const parameter = device::find_parameter(seen.schema->parameters, id);
      if(parameter == nullptr) {
        broken("a value of no parameter of the schema: " + id, message);
      }
      auto const decoded = device::value_from_json(value, parameter->type);
      if(!decoded.has_value() || !fits(*parameter, *decoded)) {
        broken("a value outside its parameter: " + id, message);
      }
    }
  }

  static void take_frame(Client &client, std::string const &bytes) {
    auto const decoded = device::decode_frame(bytes);
    if(!decoded.has_value()) {
      broken("a frame that does not decode", decoded.error().message);
    }
    auto const &[id, frame] = *decoded;
    auto const seen = client.seen.find(id);
    if(seen == client.seen.end()) {
      return; // sent before the close, text goes first
    }
    auto &last = seen->second.sequences[frame.stream];
    // A frame processed anew comes again, and a run's result counts from 1 after run.clear.
    if(frame.sequence < last && !frame.stream.ends_with(".run")) {
      broken("a frame sequence that goes back", {id, frame.stream, last, frame.sequence});
    }
    last = frame.sequence;
    std::size_t const rows = frame.y.has_value() ? points(*frame.y) : 1;
    for(auto const &channel : frame.channels) {
      std::size_t const size = std::visit([](auto const &data) { return data.size(); }, channel.data);
      if(size != points(frame.x) * rows) {
        broken("a channel of another size than its axes", {id, frame.stream, channel.id, size});
      }
    }
  }

  static std::size_t points(device::Axis const &axis) {
    auto const *const grid = std::get_if<device::Grid>(&axis.points);
    return grid != nullptr ? grid->count : std::get<std::vector<double>>(axis.points).size();
  }

  DeviceManager &manager; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives as long as the target
  std::array<Client, 3> clients;
  int next_id = 0;
  std::set<std::string> devices;
  std::map<std::string, device::Schema> schemas;
  std::vector<json> files;
  std::set<std::string> done_early; // an operation.done that came before the answer with its id
  std::string recording = "none";
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  static std::unique_ptr<DeviceManager> manager;
  if(data == nullptr) { // the replay's end: the device threads stop before exit() destroys what they use
    manager.reset();
    return 0;
  }
  static int inputs = 0;
  if(!manager || inputs++ == inputs_per_manager) {
    manager.reset();
    manager = rfbench::server::fuzz::make_manager();
    inputs = 0;
  }
  Source source{std::span{data, size}};
  Session session{*manager};
  session.run(source);
  session.finish();
  return 0;
}
