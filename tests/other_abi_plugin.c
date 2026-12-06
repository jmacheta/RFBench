/* A module built for plugin ABI 2, written in C: the core must refuse it and name the version. */
#include <stdint.h>

#include "rfbench/plugin.h"

RFBENCH_PLUGIN_EXPORT uint32_t rfbench_plugin_abi_version(void) { return 2; }

RFBENCH_PLUGIN_EXPORT void const *rfbench_plugin_entry_v2(void const *host) {
  (void)host;
  return nullptr;
}
