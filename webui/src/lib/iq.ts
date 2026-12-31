import { niceRange, type Range } from "./axis";
import { fixedParts, joined, levelText, numberText } from "./format";
import type { JsonValue } from "./panel";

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
    case "iq_ccdf":
      return ["ccdf"];
    default:
      return [];
  }
}

/** % of the time that Gaussian noise is `x` dB above its average */
export const gaussianCcdf = (x: number): number => 100 * Math.exp(-(10 ** (x / 10)));

/** Where the curve falls through a probability, in dB above the average; null where it does not get there. */
export function ccdfLevel(xs: ArrayLike<number>, values: ArrayLike<number>, percent: number): number | null {
  for (let index = 1; index < values.length; ++index) {
    const before = values[index - 1];
    const after = values[index];
    if (before >= percent && after < percent) {
      const share = after > 0 ? Math.log(before / percent) / Math.log(before / after) : 1;
      return xs[index - 1] + share * (xs[index] - xs[index - 1]);
    }
  }
  return null;
}

/** Not from noise where the values are bounded: ±180° of phase, ± half the bandwidth of frequency. */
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

/** 1 for no values */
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

export const demod_modes = [
  { id: "off", label: "Off" },
  { id: "am", label: "AM" },
  { id: "fm", label: "FM" },
  { id: "pm", label: "PM" },
] as const;

const swings: Record<string, string> = { am: "AM depth", fm: "FM deviation", pm: "PM deviation" };

/** Named as in the frames' `info`, after `demod.`. */
export const demod_results: Record<string, { label: (swing: string) => string; text: (value: number, kind: string, powerUnit: string) => string }> = {
  peak_pos: { label: (swing) => `${swing} +`, text: swingText },
  peak_neg: { label: (swing) => `${swing} −`, text: swingText },
  half_peak: { label: (swing) => `${swing} ½ p-p`, text: swingText },
  rms: { label: (swing) => `${swing} RMS`, text: swingText },
  rate: { label: () => "Modulation rate", text: (value) => joined(fixedParts(value, "Hz", 5)) },
  carrier_error: { label: () => "Carrier offset", text: (value) => joined(fixedParts(value, "Hz", 4)) },
  carrier_power: { label: () => "Carrier power", text: (value, _kind, unit) => levelText(value, unit) },
  sinad: { label: () => "SINAD", text: (value) => levelText(value, "dB") },
  thd: { label: () => "THD", text: (value) => `${numberText(value.toFixed(2))} %` },
};

function swingText(value: number, kind: string): string {
  if (kind === "am") {
    return `${numberText(value.toFixed(2))} %`;
  }
  if (kind === "pm") {
    return `${numberText(value.toFixed(3))} rad (${numberText(((value * 180) / Math.PI).toFixed(1))}°)`;
  }
  return joined(fixedParts(value, "Hz", 4));
}

export function demodReadout(info: Record<string, JsonValue>, kind: string): { rows: { label: string; value: string }[]; warnings: string[] } {
  const unit = String(info["demod.power_unit"] ?? "");
  const rows = Object.entries(demod_results).flatMap(([id, result]) => {
    const value = info[`demod.${id}`];
    return typeof value === "number" ? [{ label: result.label(swings[kind] ?? ""), value: result.text(value, kind, unit) }] : [];
  });
  const warning = info["demod.warning"];
  return { rows, warnings: typeof warning === "string" ? warning.split("; ") : [] };
}
