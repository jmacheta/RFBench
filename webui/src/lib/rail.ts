/**
 * The device panel: which devices get a card, and the state chips of a card (the correction or
 * calibration state and the run state). Pure functions, no Svelte.
 */

import { commaDecimals } from "./format";
import type { OpenDevice } from "./devices";
import type { Tile } from "./layout";
import { calibrationChipText } from "./calibration";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";

/** One card of the rail: an open device by its session id, or a "not open" address a tile names. */
export interface RailCard {
  open: boolean;
  id: string | null;
  address: string;
  name: string;
}

/**
 * The cards of the panel: every open device in the server's list order, then the addresses the tab's tiles name that are
 * not open, in the tiles' order. An address the server has open twice (a leftover of another run) keeps the first device
 * of the list, the one its tiles resolve to.
 *
 * @param tiles the tiles of the active tab
 * @param devices the open devices of this server run
 *
 * @return the cards in panel order
 */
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

/**
 * The colour that marks a device in the panel and in its tiles, by its place in the server's list.
 *
 * @param devices the open devices of this server run
 * @param address the device's address
 *
 * @return a CSS colour, the dim text colour for a device that is not open
 */
export function deviceColor(devices: OpenDevice[], address: string): string {
  const index = devices.findIndex((device) => device.address === address);
  return index < 0 ? "var(--text-dim)" : `var(--device-${(index % device_colors) + 1})`;
}

/** One state chip of a card: its id, the text and whether it is a correction chip (the accent colour). */
export interface StateChip {
  id: string;
  label: string;
  cal: boolean;
  /** The device transmits: the warning colour. */
  warn?: boolean;
  /** The tooltip, where the label is short of it. */
  title?: string;
}

/**
 * Whether a generator or transmitter output of the device is on.
 *
 * @param schema the schema as `device.schema` carries it
 * @param values the current device values
 *
 * @return true when a parameter tagged `generator.output` is true
 */
export function outputOn(schema: SchemaJson | null, values: Record<string, JsonValue>): boolean {
  return (schema?.parameters ?? []).some((parameter) => parameter.tag === "generator.output" && values[parameter.id] === true);
}

/** Whether the value of a `device.fault` parameter says something is wrong. */
export function isFault(value: JsonValue | undefined): boolean {
  return value === true || (typeof value === "string" && value !== "");
}

/**
 * The state chips of a card, from the schema and the values alone: the correction or calibration state when the schema
 * carries `vna.calibration` or a `correction.transducer` state, and the run state — continuous or armed, or streaming
 * for a device that only has iq streams.
 *
 * @param schema the schema as `device.schema` carries it
 * @param values the current device values
 * @param uncalibrated the flag of the last frame
 *
 * @return the chips in rail order, empty when the schema says nothing
 */
export function stateChips(schema: SchemaJson | null, values: Record<string, JsonValue>, uncalibrated = false): StateChip[] {
  if (schema === null) {
    return [];
  }
  const chips: StateChip[] = [];
  const parameters = schema.parameters ?? [];
  if (outputOn(schema, values)) {
    chips.push({ id: "output", label: "output on", cal: false, warn: true, title: "The generator output is on" });
  }
  // A fault the device reports: a flag that is set, or a text that says why.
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
    chips.push({ id: "correction", label: text, cal: active, title: typeof value === "string" && value !== "None" ? commaDecimals(value) : "No calibration" });
  } else if (transducerState !== undefined) {
    const on = parameters.some((parameter: SchemaParameter) => parameter.tag === "correction.transducer" && parameter.id.endsWith(".state") && values[parameter.id] === true);
    chips.push({ id: "correction", label: on ? "correction on" : "no correction", cal: on });
  }
  const continuous = parameters.find((parameter: SchemaParameter) => parameter.tag === "spectrum.continuous");
  const runValue = continuous === undefined ? undefined : values[continuous.id];
  if (typeof runValue === "boolean") {
    chips.push({ id: "state", label: runValue ? "continuous" : "armed", cal: false });
  } else if ((schema.streams ?? []).some((stream) => stream.kind === "iq")) {
    chips.push({ id: "state", label: "streaming", cal: false });
  }
  // The position chip of the `device.position` tag: the fix label with the satellite count, no chip while no fix is
  // valid.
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