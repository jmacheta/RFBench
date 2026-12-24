/** The views of IQ over time and the constellation: what each draws and the ranges its axes start with. Pure functions. */

import { niceRange, type Range } from "./axis";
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
  const top = largest(values);
  if (view === "iq_iq") {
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
