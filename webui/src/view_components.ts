import type { Component } from "svelte";
import TraceView from "./TraceView.svelte";
import WaterfallView from "./WaterfallView.svelte";

/**
 * The Svelte component of each view id of `lib/views.ts`; every view takes `session`, `stream`, `settings`,
 * `onSettings` and `scheme` (the trace view also an `extra` snippet).
 */
export const viewComponents: Record<string, Component<any>> = {
  trace: TraceView,
  waterfall: WaterfallView,
};
