#pragma once

#include <optional>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace profile_test {

using Json = nlohmann::json;

constexpr char const *s220 = "EN 300 220-2";
constexpr char const *s328 = "EN 300 328";
constexpr char const *sm329 = "ITU-R";
constexpr char const *v33 = "V3.3.1 (2025-03)";
constexpr char const *v32 = "V3.2.1 (2018-06)";
constexpr char const *v31 = "V3.1.1 (2017-02)";
constexpr char const *v22 = "V2.2.2 (2019-07)";
constexpr char const *v21 = "V2.1.1 (2016-11)";
constexpr char const *v13 = "SM.329-13 (2024-09)";
constexpr char const *s113 = "EN 300 113";
constexpr char const *s440 = "EN 300 440";
constexpr char const *s893 = "EN 301 893";
constexpr char const *s247 = "FCC 15.247";
constexpr char const *v113 = "V3.1.1 (2020-06)";
constexpr char const *v440 = "V2.2.1 (2018-07)";
constexpr char const *v893 = "V2.2.1 (2024-11)";
constexpr char const *v247 = "85 FR 18149 (2020-04)";

/** What run.profiles answers with. */
inline Json const &shipped() {
  static Json const all = rfbench::server::load_profiles(RFBENCH_UT_SERVER_PROFILES);
  return all;
}

inline Json find(std::string const &standard, std::string const &version, std::string const &test) {
  for(Json const &one : shipped()) {
    if(one["standard"] == standard && one["version"] == version && one["test"] == test) {
      return one;
    }
  }
  ADD_FAILURE() << "no profile " << standard << ' ' << version << ' ' << test;
  return Json::object();
}

// The inputs the profile describes: their defaults, then `given`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the profile and what it is filled with
inline Json filled(Json const &profile, Json const &given) {
  Json out = Json::object();
  for(Json const &one : profile["inputs"]) {
    if(one.contains("default")) {
      out[one["id"].get<std::string>()] = one["default"];
    }
  }
  out.update(given);
  return out;
}

} // namespace profile_test
