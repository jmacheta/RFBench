import type { Component } from "svelte";
import type { ViewId } from "./lib/views";
import TraceView from "./TraceView.svelte";
import LevelView from "./LevelView.svelte";
import WaterfallView from "./WaterfallView.svelte";
import VnaPlot from "./VnaPlot.svelte";
import VnaChart from "./VnaChart.svelte";
import PersistenceView from "./PersistenceView.svelte";
import SpectrogramView from "./SpectrogramView.svelte";
import IqTimeView from "./IqTimeView.svelte";
import ConstellationView from "./ConstellationView.svelte";
import CcdfView from "./CcdfView.svelte";
import TrendView from "./TrendView.svelte";
import PhaseNoiseView from "./PhaseNoiseView.svelte";

/** Every view takes `session`, `stream`, `settings`, `onSettings`, `scheme` and `view`, its own id. */
export const viewComponents: Record<ViewId, Component<any>> = {
  trace: TraceView,
  level: LevelView,
  level_trend: TrendView,
  waterfall: WaterfallView,
  persistence: PersistenceView,
  spectrogram: SpectrogramView,
  iq_iq: IqTimeView,
  iq_amplitude: IqTimeView,
  iq_frequency: IqTimeView,
  iq_phase: IqTimeView,
  iq_constellation: ConstellationView,
  iq_demod: IqTimeView,
  iq_audio: IqTimeView,
  iq_ccdf: CcdfView,
  vna_logmag: VnaPlot,
  vna_magphase: VnaPlot,
  vna_vswr: VnaPlot,
  vna_returnloss: VnaPlot,
  vna_phase: VnaPlot,
  vna_delay: VnaPlot,
  vna_time: VnaPlot,
  vna_smith: VnaChart,
  vna_polar: VnaChart,
  phase_noise: PhaseNoiseView,
  trend: TrendView,
  vna_trend: TrendView,
};
