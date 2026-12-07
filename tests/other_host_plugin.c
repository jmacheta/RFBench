/* A module that speaks a newer plugin ABI revision than the core: its entry refuses the host and logs why. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rfbench/plugin.h"

RFBENCH_PLUGIN_DEFINE_ENTRY {
  if(host == nullptr || host->struct_size < RFBENCH_PLUGIN_HOST_HAS_REVISION || host->revision != RFBENCH_PLUGIN_ABI_REVISION + 1) {
    if(host != nullptr && host->struct_size >= RFBENCH_PLUGIN_HOST_HAS_LOG && host->log != nullptr) {
      host->log(host->context, RFBENCH_LOG_ERROR, "this module speaks plugin ABI revision 1 only, the host speaks another one");
    }
  }
  return nullptr;
}
