
import type { OpenDevice } from "./devices";
import type { Tile } from "./layout";
import { calibrationChipText } from "./calibration";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";

export interface RailCard {
  open: boolean;
  id: string | null;
  address: string;
  name: string;
}

/** The server's order, then the addresses the tab's tiles name that are not open; of an address opened twice the first device. */
export function railCards(tiles: Tile[], devices: OpenDevice[]): RailCard[] {
  const open: RailCard[] = [];
  for (const device of devices) {
    if (!open.some((entry) => entry.address === device.address)) {
      open.push({ open: true, id: device.id, address: device.address, name: device.name });
    }
  }
  const closed: RailCard[] = [];
  for (const tile of tiles) {
    if (!open.some((entry) => entry.address === tile.device) && !closed.some((entry) => entry.address === tile.device)) {
      closed.push({ open: false, id: null, address: tile.device, name: tile.device });
    }
  }
  return [...open, ...closed];
}

const device_colors = 6;

/** Its own for good, unless an open device seen earlier has it. */
export function deviceColor(seen: string[], address: string, open: string[] = []): string {
  const index = seen.indexOf(address);
  if (index < 0) {
    return "var(--text-dim)";
  }
  const taken = new Set<number>();
  for (const other of seen.filter((candidate) => candidate === address || open.includes(candidate))) {
    let slot = seen.indexOf(other) % device_colors;
    while (taken.size < device_colors && taken.has(slot)) {
      slot = (slot + 1) % device_colors;
    }
    if (other === address) {
      return `var(--device-${slot + 1})`;
    }
    taken.add(slot);
  }
  return "var(--text-dim)";
}

/** `cal` marks a correction chip. */
export interface StateChip {
  id: string;
  label: string;
  cal: boolean;
  /** the device transmits */
  warn?: boolean;
  /** where the label is short of it */
  title?: string;
}

export function outputOn(schema: SchemaJson | null, values: Record<string, JsonValue>): boolean {
  return (schema?.parameters ?? []).some((parameter) => parameter.tag === "generator.output" && values[parameter.id] === true);
}

export function isFault(value: JsonValue | undefined): boolean {
  return value === true || (typeof value === "string" && value !== "");
}

export function stateChips(schema: SchemaJson | null, values: Record<string, JsonValue>, uncalibrated = false): StateChip[] {
  if (schema === null) {
    return [];
  }
  const chips: StateChip[] = [];
  const parameters = schema.parameters ?? [];
  if (outputOn(schema, values)) {
    chips.push({ id: "output", label: "output on", cal: false, warn: true, title: "The generator output is on" });
  }
  // A flag that is set, or a text that says why.
  for (const parameter of parameters.filter((candidate: SchemaParameter) => candidate.tag === "device.fault")) {
    const value = values[parameter.id];
    if (isFault(value)) {
      chips.push({ id: parameter.id, label: parameter.label || parameter.id, cal: false, warn: true, title: typeof value === "string" ? value : (parameter.description ?? "") });
    }
  }
  const calibration = parameters.find((parameter: SchemaParameter) => parameter.tag === "vna.calibration");
  const transducerState = parameters.find((parameter: SchemaParameter) => parameter.tag === "correction.transducer" && parameter.id.endsWith(".state"));
  if (calibration !== undefined) {
    const value = values[calibration.id];
    const { text, active } = calibrationChipText(value, uncalibrated);
    chips.push({ id: "correction", label: text, cal: active, title: typeof value === "string" && value !== "None" ? value : "No calibration" });
  } else if (transducerState !== undefined) {
    const on = parameters.some((parameter: SchemaParameter) => parameter.tag === "correction.transducer" && parameter.id.endsWith(".state") && values[parameter.id] === true);
    chips.push({ id: "correction", label: on ? "correction on" : "no correction", cal: on });
  }
  const continuous = parameters.find((parameter: SchemaParameter) => parameter.tag === "spectrum.continuous");
  const runValue = continuous === undefined ? undefined : values[continuous.id];
  if (typeof runValue === "boolean") {
    chips.push({ id: "state", label: runValue ? "continuous" : "stopped", cal: false });
  } else if ((schema.streams ?? []).some((stream) => stream.kind === "iq")) {
    chips.push({ id: "state", label: "streaming", cal: false });
  }
  // No chip while no fix is valid.
  const fixParameter = parameters.find((parameter: SchemaParameter) => parameter.tag === "device.position" && parameter.id.endsWith(".fix"));
  const fixValue = fixParameter === undefined ? undefined : values[fixParameter.id];
  const label = typeof fixValue === "string" && fixValue !== "none" ? (fixParameter?.choices ?? []).find((choice) => choice.id === fixValue)?.label ?? fixValue : "";
  if (label !== "") {
    const satellites = parameters.find((parameter: SchemaParameter) => parameter.tag === "device.position" && parameter.id.endsWith(".satellites"));
    const count = satellites === undefined ? undefined : values[satellites.id];
    chips.push({ id: "position", label: typeof count === "number" ? `${label} · ${count}` : label, cal: false });
  }
  return chips;
}