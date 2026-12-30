#include "engine.hpp"

#include "rsa_internal.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

namespace {

Result<void> checked(Api const &api, char const *function, int status) {
  if(status != v::noError) {
    return std::unexpected{status_error(api, function, status)};
  }
  return {};
}

} // namespace

int Engine::set_spectrum(Api const &api, bool enable) {
  if(spectrum == enable) {
    return v::noError;
  }
  int const status = api.SPECTRUM_SetEnable(enable);
  if(status == v::noError) {
    spectrum = enable;
  }
  return status;
}

Result<void> Engine::run(Api const &api) {
  if(running) {
    return {};
  }
  auto done = checked(api, "DEVICE_Run", api.DEVICE_Run());
  running = done.has_value();
  return done;
}

Result<void> Engine::stop_stream(Api const &api) {
  if(!streaming) {
    return {};
  }
  auto done = checked(api, "IQSTREAM_Stop", api.IQSTREAM_Stop());
  streaming = !done.has_value();
  return done;
}

Result<void> Engine::stop(Api const &api, bool armed) {
  if(dpx) {
    if(auto const done = checked(api, "DPX_SetEnable", api.DPX_SetEnable(false)); !done.has_value()) {
      return done;
    }
    dpx = false;
  }
  if(auto const done = stop_stream(api); !done.has_value()) {
    return done;
  }
  if(armed || running) {
    if(auto const done = checked(api, "DEVICE_Stop", api.DEVICE_Stop()); !done.has_value()) {
      return done;
    }
    running = false;
  }
  return {};
}

void Engine::abandon(Api const &api) const {
  if(streaming) {
    api.IQSTREAM_Stop();
  }
  if(dpx) {
    api.DPX_SetEnable(false);
  }
  if(running) {
    api.DEVICE_Stop();
  }
}

} // namespace rfbench::plugins::rsa
