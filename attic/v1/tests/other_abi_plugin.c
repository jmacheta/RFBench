/* A module built for another plugin ABI revision, written in C: the core must refuse it and name the revision. */
#include <stddef.h>
#include <stdint.h>

#include "rfbench/plugin.h"

static RfbenchPlugin const plugin = {.struct_size = sizeof(RfbenchPlugin),
                                     .revision = RFBENCH_PLUGIN_ABI_REVISION + 1,
                                     .name = "other_revision",
                                     .version = "1",
                                     .drivers = NULL,
                                     .driver_count = 0,
                                     .reserved0 = 0,
                                     .shutdown = NULL};

RFBENCH_PLUGIN_EXPORT RfbenchPlugin const *rfbench_plugin_entry(RfbenchHost const *host) {
  (void)host;
  return &plugin;
}
