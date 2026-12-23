import type { Component } from "svelte";
import TraceView from "./TraceView.svelte";
import WaterfallView from "./WaterfallView.svelte";
import VnaPlot from "./VnaPlot.svelte";
import VnaChart from "./VnaChart.svelte";
import PersistenceView from "./PersistenceView.svelte";
import SpectrogramView from "./SpectrogramView.svelte";

/**
 * The Svelte component of each view id of `lib/views.ts`; every view takes `session`, `stream`, `settings`,
 * `onSettings`, `scheme` and `view`, its own id, which the S-parameter views read their format from.
 */
export const viewComponents: Record<string, Component<any>> = {
  trace: TraceView,
  waterfall: WaterfallView,
  persistence: PersistenceView,
  spectrogram: SpectrogramView,
  vna_logmag: VnaPlot,
  vna_magphase: VnaPlot,
  vna_vswr: VnaPlot,
  vna_returnloss: VnaPlot,
  vna_phase: VnaPlot,
  vna_delay: VnaPlot,
  vna_time: VnaPlot,
  vna_smith: VnaChart,
  vna_polar: VnaChart,
};
