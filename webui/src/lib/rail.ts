/**
 * The device rail: which device gets a card in the active tab, and the state chips of a card (the correction or
 * calibration state and the run state). Pure functions, no Svelte.
 */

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
 * The cards of a tab, one per device it shows: the open devices in the server's list order, then the addresses that are
 * not open, in the tiles' order. A device no tile names has no card; an address the server has open twice (a leftover
 * of another run) keeps the first device of the list, the one its tiles resolve to.
 *
 * @param tiles the tiles of the active tab
 * @param devices the open devices of this server run
 *
 * @return the cards in rail order
 */
export function railCards(tiles: Tile[], devices: OpenDevice[]): RailCard[] {
  const shown = new Set(tiles.map((tile) => tile.device));
  const open: RailCard[] = [];
  for (const device of devices) {
    if (shown.has(device.address) && !open.some((entry) => entry.address === device.address)) {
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

/** One state chip of a card: its id, the text and whether it is a correction chip (the accent colour). */
export interface StateChip {
  id: string;
  label: string;
  cal: boolean;
  /** The tooltip, where the label is short of it. */
  title?: string;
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