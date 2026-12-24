/** The views of IQ over time and the constellation: what each draws and the ranges its axes start with. Pure functions. */

import { niceRange, type Range } from "./axis";
import { commaNumber, commaQuantity } from "./format";
import type { JsonValue } from "./panel";

/**
 * The channels of the time frame a view draws.
 *
 * @param view the view id
 * @param settings the tile's settings; the amplitude view reads `amplitude_db`
 *
 * @return the channel ids
 */
export function iqViewChannels(view: string, settings: Record<string, JsonValue>): string[] {
  switch (view) {
    case "iq_iq":
      return ["i", "q"];
    case "iq_amplitude":
      return [settings.amplitude_db === true ? "level" : "amplitude"];
    case "iq_frequency":
      return ["frequency"];
    case "iq_phase":
      return ["phase"];
    case "iq_demod":
    case "iq_audio":
      return ["demod"];
    default:
      return [];
  }
}

/**
 * The y range a view starts with, from what it shows and never from noise where the values are bounded: ±180° for the
 * phase, ± half the bandwidth for the frequency, symmetric around 0 for I and Q, from 0 for the amplitude.
 *
 * @param view the view id
 * @param values the shown series of one frame
 * @param bandwidth the frame's effective bandwidth in Hz, its provenance `iqv.bandwidth`
 *
 * @return the range, or null for the level in dB, which the plot's level default sets
 */
export function iqRange(view: string, values: ArrayLike<number>[], bandwidth: unknown): Range | null {
  if (view === "iq_phase") {
    return { min: -180, max: 180 };
  }
  if (view === "iq_frequency" && typeof bandwidth === "number" && bandwidth > 0) {
    return { min: -bandwidth / 2, max: bandwidth / 2 };
  }
  if (view === "iq_audio") {
    // 100 dB below a round level above the strongest line
    let peak = -Infinity;
    for (const series of values) {
      for (let index = 0; index < series.length; ++index) {
        peak = Math.max(peak, series[index]);
      }
    }
    const max = Number.isFinite(peak) ? Math.ceil((peak + 6) / 10) * 10 : 0;
    return { min: max - 100, max };
  }
  const top = largest(values);
  if (view === "iq_iq" || view === "iq_demod") {
    return { min: -top, max: top };
  }
  return view === "iq_amplitude" ? { min: 0, max: top } : null;
}

/**
 * A round number above the largest magnitude of the values, with headroom; 1 for no values.
 *
 * @param values the series
 *
 * @return the limit
 */
export function largest(values: ArrayLike<number>[]): number {
  let top = 0;
  for (const series of values) {
    for (let index = 0; index < series.length; ++index) {
      const value = Math.abs(series[index]);
      top = value > top ? value : top;
    }
  }
  return top === 0 ? 1 : niceRange({ min: 0, max: top * 1.2 }).max;
}

/** The demodulations the server offers, with their labels. */
export const demod_modes = [
  { id: "off", label: "Off" },
  { id: "am", label: "AM" },
  { id: "fm", label: "FM" },
  { id: "pm", label: "PM" },
] as const;

/** The quantity the peaks and the RMS of a demodulation are of. */
const swings: Record<string, string> = { am: "AM depth", fm: "FM deviation", pm: "PM deviation" };

/** The numbers of a demodulated capture, as the frames' `info` names them after `demod.`, with their readout. */
export const demod_results: Record<string, { label: (swing: string) => string; text: (value: number, kind: string, powerUnit: string) => string }> = {
  peak_pos: { label: (swing) => `${swing} +`, text: swingText },
  peak_neg: { label: (swing) => `${swing} −`, text: swingText },
  half_peak: { label: (swing) => `${swing} ½ p-p`, text: swingText },
  rms: { label: (swing) => `${swing} RMS`, text: swingText },
  rate: { label: () => "Modulation rate", text: (value) => commaQuantity(value, "Hz", 5) },
  carrier_error: { label: () => "Carrier offset", text: (value) => commaQuantity(value, "Hz", 4) },
  carrier_power: { label: () => "Carrier power", text: (value, _kind, unit) => `${commaNumber(value.toFixed(2))} ${unit}` },
  sinad: { label: () => "SINAD", text: (value) => `${commaNumber(value.toFixed(1))} dB` },
  thd: { label: () => "THD", text: (value) => `${commaNumber(value.toFixed(2))} %` },
};

function swingText(value: number, kind: string): string {
  if (kind === "am") {
    return `${commaNumber(value.toFixed(2))} %`;
  }
  if (kind === "pm") {
    return `${commaNumber(value.toFixed(3))} rad (${commaNumber(((value * 180) / Math.PI).toFixed(1))}°)`;
  }
  return commaQuantity(value, "Hz", 4);
}

/**
 * The readout of a demodulated frame: the numbers it carries, in the order of {@link demod_results}, and its warnings.
 *
 * @param info the frame's `info`
 * @param kind the frame's demodulation, its provenance `iqv.demod`
 *
 * @return the rows and the warnings
 */
export function demodReadout(info: Record<string, JsonValue>, kind: string): { rows: { label: string; value: string }[]; warnings: string[] } {
  const unit = String(info["demod.power_unit"] ?? "");
  const rows = Object.entries(demod_results).flatMap(([id, result]) => {
    const value = info[`demod.${id}`];
    return typeof value === "number" ? [{ label: result.label(swings[kind] ?? ""), value: result.text(value, kind, unit) }] : [];
  });
  const warning = info["demod.warning"];
  return { rows, warnings: typeof warning === "string" ? warning.split("; ") : [] };
}
