// Markers and peaks: the list the GUI keeps for an instrument, and the text that the plot and the tables show for it.
import { formatFrequency, unitName } from "./plot.ts";

export type MarkerType = "normal" | "delta" | "peak" | "next_peak" | "noise";

// A marker as markers.set takes it.
export interface MarkerSpec {
  name: string;
  type: MarkerType;
  frequency_hz?: number;
  reference?: string;
  after?: string;
}

// What a marker reads on a trace; a field the marker has no value for is missing.
export interface MarkerValue {
  name: string;
  frequency_hz?: number;
  level?: number;
  delta_hz?: number;
  delta_db?: number;
}

export interface Peak {
  frequency_hz: number;
  level: number;
}

// A marker as the plot and the table show it.
export interface MarkerRow {
  name: string;
  type: MarkerType;
  frequency_hz?: number;
  level?: number;
  label: string;
  frequency: string;
  level_text: string;
  delta: string;
}

// Names a new marker M1, M2, … with the first number not in use.
export function nextName(markers: MarkerSpec[]): string {
  let number = 1;
  while (markers.some((marker) => marker.name === `M${number}`)) {
    ++number;
  }
  return `M${number}`;
}

// Appends a marker; one that needs an earlier marker (delta, next_peak) refers to `reference` or, without one, the last marker, and a list
// with no marker to refer to stays as it is.
export function addMarker(markers: MarkerSpec[], type: MarkerType, frequencyHz?: number, reference?: string): MarkerSpec[] {
  const name = nextName(markers);
  const earlier = reference ?? markers.at(-1)?.name;
  switch (type) {
    case "peak":
      return [...markers, { name, type }];
    case "next_peak":
      return earlier === undefined ? markers : [...markers, { name, type, after: earlier }];
    case "delta":
      return earlier === undefined || frequencyHz === undefined ? markers : [...markers, { name, type, frequency_hz: frequencyHz, reference: earlier }];
    default:
      return frequencyHz === undefined ? markers : [...markers, { name, type, frequency_hz: frequencyHz }];
  }
}

// Removes a marker and every marker that refers to it, directly or through others.
export function removeMarker(markers: MarkerSpec[], name: string): MarkerSpec[] {
  const gone = new Set([name]);
  const kept = markers.filter((marker) => {
    const dependent = gone.has(marker.reference ?? "") || gone.has(marker.after ?? "");
    if (dependent || marker.name === name) {
      gone.add(marker.name); // a marker refers only to earlier ones, so one pass finds them all
      return false;
    }
    return true;
  });
  return kept;
}

function signed(text: string, value: number): string {
  return value > 0 ? `+${text}` : text;
}

// Writes a level with the unit of the trace; a noise marker's level is per Hz.
export function formatLevel(level: number, unit: string, perHz: boolean): string {
  return `${level.toFixed(2)} ${unitName(unit)}${perHz ? "/Hz" : ""}`;
}

// Pairs each marker with its value on the latest trace and writes what the plot and the table show.
export function describeMarkers(specs: MarkerSpec[], values: MarkerValue[], unit: string, resolutionHz = 0): MarkerRow[] {
  return specs.map((spec) => {
    const value = values.find((each) => each.name === spec.name);
    const frequency = value?.frequency_hz;
    const level = value?.level;
    const frequencyText = frequency === undefined ? "–" : formatFrequency(frequency, resolutionHz);
    const levelText = level === undefined ? "–" : formatLevel(level, unit, spec.type === "noise");
    const delta =
      value?.delta_hz === undefined || value.delta_db === undefined
        ? ""
        : `Δ ${signed(formatFrequency(value.delta_hz, resolutionHz), value.delta_hz)}, ${signed(value.delta_db.toFixed(2), value.delta_db)} dB`;
    const row: MarkerRow = {
      name: spec.name,
      type: spec.type,
      label: `${spec.name}  ${delta === "" ? frequencyText : delta}  ${levelText}`,
      frequency: frequencyText,
      level_text: levelText,
      delta,
    };
    if (frequency !== undefined) {
      row.frequency_hz = frequency;
    }
    if (level !== undefined) {
      row.level = level;
    }
    return row;
  });
}

// Writes a peak as a table row shows it.
export function describePeak(peak: Peak, unit: string, resolutionHz = 0): { frequency: string; level: string } {
  return { frequency: formatFrequency(peak.frequency_hz, resolutionHz), level: formatLevel(peak.level, unit, false) };
}
