/* Locks the layout of the plugin header's structures as C23. */
#include <stddef.h>

#include "rfbench/plugin.h"

#define RFBENCH_LAYOUT(type, last, size, offset) static_assert(sizeof(type) == (size) && offsetof(type, last) == (offset));
#include "plugin_layout.inc"
