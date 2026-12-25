/**
 * What a section header of a device card says about its current values, so that they are read without opening it.
 * Drawn from the schema and the values alone. Pure functions, no Svelte.
 */

import { display_digits, formatQuantity, formatValue, windowText } from "./format";
import { chip_order, type Chip } from "./groups";
import { measurements, shownTraces, zero_span_measurements, type StreamSettings } from "./measure";
import { channelLabel } from "./views";
import type { JsonValue, SchemaJson, SchemaParameter, SchemaStream } from "./panel";
import { isFault } from "./rail";
import { inForce } from "./rendered";

/** The short names a header has room for, by tag; any other parameter keeps its label. */
const short_names: Record<string, string> = {
  "spectrum.ref_level": "ref",
  "spectrum.attenuation": "att",
  "spectrum.display_range": "range",
  "spectrum.rbw": "RBW",
  "spectrum.vbw": "VBW",
  "spectrum.sweep_time": "time",
  "spectrum.points": "points",
  "vna.if_bandwidth": "IFBW",
};

/** The values a header is offered; it shows the ones that fit whole. */
const summary_entries = 4;

const frequency_digits = 6;

function quantity(value: number, parameter: SchemaParameter, digits = /frequency|center/.test(parameter.tag ?? "") ? frequency_digits : display_digits): string {
  return formatQuantity(value, parameter.unit ?? "", digits);
}

/** A choice that does not name itself. */
const bare_choice = /^(off|on|auto|none)$/i;

/**
 * One value as a header says it: the value alone where it names itself, else with its short name; "" for one a header
 * cannot say (a table, no value yet).
 */
function entry(parameter: SchemaParameter, values: Record<string, JsonValue>, auto: SchemaParameter | undefined): string {
  const value = values[parameter.id];
  const short = short_names[parameter.tag ?? ""];
  const name = short ?? (parameter.label || parameter.id);
  if (auto !== undefined && values[auto.id] === true) {
    return typeof value === "number" ? `${name} ${quantity(value, parameter)} auto` : `${name} auto`;
  }
  if (typeof value === "boolean") {
    return `${name} ${value ? "on" : "off"}`;
  }
  if (typeof value === "number") {
    // The received band's centre and rate say what they are by their unit.
    const spoken = parameter.tag === "iq.center" || parameter.tag === "iq.sample_rate";
    return spoken ? quantity(value, parameter) : `${name} ${quantity(value, parameter)}`;
  }
  if (typeof value !== "string" || value === "") {
    return "";
  }
  const label = (parameter.choices ?? []).find((choice) => choice.id === value)?.label || formatValue(value);
  return bare_choice.test(label) ? `${name} ${label}` : label;
}

/**
 * The summary of one chip: a start and stop (or center and span) as a range, else the first values of the parameters in
 * force — the tagged ones first, in the chip's tag order, then the writable ones.
 *
 * @param schema the schema
 * @param values the current values
 * @param chip the chip
 *
 * @return the entries, the most important first; none when there is nothing to say
 */
export function chipSummary(schema: SchemaJson, values: Record<string, JsonValue>, chip: Chip): string[] {
  const parameters = schema.parameters ?? [];
  const autos = new Map(parameters.filter((parameter) => parameter.auto_of).map((parameter) => [parameter.auto_of as string, parameter]));
  const tags = chip_order.find((candidate) => candidate.id === chip.id)?.tags ?? [];
  const rank = (parameter: SchemaParameter): number => {
    // The display range only scales the picture: it comes after what the measurement depends on.
    const at = parameter.tag === "spectrum.display_range" ? -1 : tags.indexOf(parameter.tag ?? "");
    return at >= 0 ? at : tags.length;
  };
  const inForceNow = chip.parameterIds
    .map((id) => parameters.find((parameter) => parameter.id === id))
    .filter((parameter): parameter is SchemaParameter => parameter !== undefined && !parameter.auto_of && !parameter.advanced && inForce(parameter, values, parameters))
    // Run/Stop already says whether the sweep is continuous; the level's unit is read off the level itself.
    .filter((parameter) => parameter.tag !== "spectrum.continuous" && parameter.tag !== "spectrum.level_unit");
  // A header says what is set, not what the device only reports; a playback's centre and rate are its band.
  const shown = inForceNow
    .filter((parameter) => parameter.access !== "read" || parameter.tag === "iq.center" || parameter.tag === "iq.sample_rate")
    .sort((a, b) => rank(a) - rank(b));
  const of = (tag: string): [SchemaParameter, number] | null => {
    const parameter = shown.find((candidate) => candidate.tag === tag);
    const value = parameter === undefined ? undefined : values[parameter.id];
    return parameter !== undefined && typeof value === "number" ? [parameter, value] : null;
  };
  const start = of("spectrum.start");
  const stop = of("spectrum.stop");
  if (start !== null && stop !== null && start[1] === stop[1]) {
    return [quantity(start[1], start[0], frequency_digits), "zero span"];
  }
  if (start !== null && stop !== null) {
    const low = windowText(start[1], start[0].unit ?? "", stop[1] - start[1]);
    const high = windowText(stop[1], stop[0].unit ?? "", stop[1] - start[1]);
    const unit = high.slice(high.lastIndexOf(" "));
    return [`${unit.length > 1 && low.endsWith(unit) ? low.slice(0, -unit.length) : low} – ${high}`];
  }
  const center = of("spectrum.center");
  const span = of("spectrum.span");
  if (center !== null && span !== null) {
    return [windowText(center[1], center[0].unit ?? "", span[1]), `span ${quantity(span[1], span[0])}`];
  }
  const said = [...new Set(shown.map((parameter) => entry(parameter, values, autos.get(parameter.id))).filter((entry) => entry !== ""))];
  // A sweep section with nothing else to say still says how the device sweeps.
  const continuous = chip.parameterIds.map((id) => parameters.find((parameter) => parameter.id === id)).find((parameter) => parameter?.tag === "spectrum.continuous");
  const value = continuous === undefined ? undefined : values[continuous.id];
  if (said.length > 0) {
    return said.slice(0, summary_entries);
  }
  return typeof value === "boolean" ? [value ? "continuous" : "single sweeps"] : [];
}

/**
 * The traces a header names, as the plot draws them: each shown trace with its mode, the plain clear-write left unsaid,
 * then by name every channel of the stream no trace takes — a computed spectrum's receivers, an S-parameter.
 */
export function traceSummary(settings: StreamSettings, hidden: number[], stream?: SchemaStream): string[] {
  const shown = shownTraces(settings.traces, hidden).map((id) => {
    const mode = settings.traces.find((trace) => trace.id === id)?.mode ?? "clear_write";
    return mode === "clear_write" ? `T${id}` : `T${id} ${mode.replace("_", " ")}`;
  });
  const channels = stream?.channels ?? [];
  // A trace without a source takes the stream's first channel.
  const taken = new Set(settings.traces.filter((trace) => trace.mode !== "blank").map((trace) => trace.source || channels[0]));
  const drawn = [...shown, ...channels.filter((channel) => !taken.has(channel)).map((channel) => channelLabel(stream, channel))];
  return drawn.length > 0 ? drawn : ["none"];
}

/** The markers that are on, or "none". */
export function markerSummary(settings: StreamSettings): string[] {
  const on = settings.markers.filter((marker) => marker.enabled !== false).map((marker) => marker.id);
  return on.length > 0 ? on : ["none"];
}

/** What layer 2 computes of the stream, or "off". */
export function measureSummary(settings: StreamSettings): string[] {
  const counted = (list: unknown[] | undefined, name: string): string => (list?.length ? `${list.length} ${name}${list.length > 1 ? "s" : ""}` : "");
  const said = [
    [...measurements, ...zero_span_measurements].find((entry) => entry.id === settings.measurement?.id)?.label ?? "",
    counted(settings.limits, "limit line"),
    counted(settings.ripple, "ripple table"),
    counted(settings.transducers, "transducer"),
    counted(settings.fixtures, "fixture"),
    settings.port_extension?.on ? "port extension" : "",
  ].filter((text) => text !== "");
  return said.length > 0 ? said : ["off"];
}

/**
 * A section of a device's own status: nothing to set and at least one fault flag, so one line says how it is.
 *
 * @param ids the section's parameters
 * @param schema the schema
 * @param values the current values
 *
 * @return the parameters that report a fault now, none when all is well; null when the section is no status section
 */
export function statusOf(ids: string[], schema: SchemaJson, values: Record<string, JsonValue>): string[] | null {
  const parameters = (schema.parameters ?? []).filter((parameter) => ids.includes(parameter.id));
  const status = parameters.every((parameter) => parameter.access === "read") && parameters.some((parameter) => parameter.tag === "device.fault");
  return status ? parameters.filter((parameter) => parameter.tag === "device.fault" && isFault(values[parameter.id])).map((parameter) => parameter.id) : null;
}
