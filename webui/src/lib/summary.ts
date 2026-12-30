import { display_digits, formatQuantity, formatValue, numberText, windowText } from "./format";
import { chip_order, type Chip } from "./groups";
import { type StreamSettings, type TraceSetting } from "./measure";
import type { MeasurementMethod } from "./measurement";
import { isBase, isS, traceName } from "./traces";
import { channelLabel } from "./views";
import type { JsonValue, SchemaJson, SchemaParameter, SchemaStream } from "./panel";
import { isFault } from "./rail";
import { inForce } from "./rendered";

/** By tag; any other parameter keeps its label. */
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

/** The header shows the ones that fit whole. */
const summary_entries = 4;

const frequency_digits = 6;

function quantity(value: number, parameter: SchemaParameter, digits = /frequency|center/.test(parameter.tag ?? "") ? frequency_digits : display_digits): string {
  return formatQuantity(value, parameter.unit ?? "", digits);
}

/** A choice that does not name itself. */
const bare_choice = /^(off|on|auto|none)$/i;

/** "" for one a header cannot say: a table, no value yet. */
function entry(parameter: SchemaParameter, values: Record<string, JsonValue>, auto: SchemaParameter | undefined): string {
  const value = values[parameter.id];
  const short = short_names[parameter.tag ?? ""];
  const name = short ?? (parameter.label || parameter.id);
  if (auto !== undefined && values[auto.id] === true) {
    return typeof value === "number" ? `${name} ${quantity(value, parameter)} auto` : `${name} auto`;
  }
  if (typeof value === "boolean") {
    return value || short !== undefined || (parameter.tag ?? "") !== "" ? `${name} ${value ? "on" : "off"}` : "";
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

/** A start and stop (or center and span) as a range, else the first values in force, tagged ones first. */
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

/** The plain clear/write is left unsaid. */
export function traceSummary(settings: StreamSettings, hidden: number[], channels: string[], stream?: SchemaStream): string[] {
  const nameOf = (trace: TraceSetting): string => (stream?.channel_labels !== undefined && isBase(trace, channels) ? channelLabel(stream, trace.source) : traceName(trace, channels));
  const shown = settings.traces
    .filter((trace) => trace.mode !== "blank" && !hidden.includes(trace.id))
    .map((trace) => (trace.mode === "clear_write" || (!isBase(trace, channels) && isS(trace.source)) ? nameOf(trace) : `${nameOf(trace)} ${trace.mode.replace("_", " ")}`));
  return shown.length > 0 ? shown : ["none"];
}

export function markerSummary(settings: StreamSettings): string[] {
  const on = settings.markers.filter((marker) => marker.enabled !== false).map((marker) => marker.id);
  return on.length > 0 ? on : ["none"];
}

/** The Standards section says its measurement alone. */
export function measureSummary(methods: MeasurementMethod[], settings: StreamSettings, group: MeasurementMethod["group"] = "measure"): string[] {
  const counted = (list: unknown[] | undefined, name: string): string => (list?.length ? `${list.length} ${name}${list.length > 1 ? "s" : ""}` : "");
  const chosen = methods.find((method) => method.id === settings.measurement?.id && method.group === group)?.label ?? "";
  if (group === "standards") {
    return [chosen || "off"];
  }
  const said = [
    chosen,
    counted(settings.limits, "limit line"),
    counted(settings.ripple, "ripple table"),
    counted(settings.transducers, "transducer"),
    counted(settings.fixtures, "fixture"),
    settings.port_extension?.on ? "port extension" : "",
    (settings.reference_ohm ?? 50) === 50 ? "" : `Z0 ${numberText(settings.reference_ohm!)} Ω`,
  ].filter((text) => text !== "");
  return said.length > 0 ? said : ["off"];
}

/** Nothing to set and at least one fault flag, so one line says how it is. */
export function statusOf(ids: string[], schema: SchemaJson, values: Record<string, JsonValue>): string[] | null {
  const parameters = (schema.parameters ?? []).filter((parameter) => ids.includes(parameter.id));
  const status = parameters.every((parameter) => parameter.access === "read") && parameters.some((parameter) => parameter.tag === "device.fault");
  return status ? parameters.filter((parameter) => parameter.tag === "device.fault" && isFault(values[parameter.id])).map((parameter) => parameter.id) : null;
}

export interface ChipContext {
  schema: SchemaJson;
  values: Record<string, JsonValue>;
  recording: { active: boolean; seconds: number; bytes: number } | null | undefined;
  rbws: number[]; // of the computed spectra, 0 is auto
  offset: number; // layer 2's level offset in dB
  planTitle: string | null;
  settings: StreamSettings;
  hidden: number[];
  channels: string[];
  stream: SchemaStream | undefined;
  methods: MeasurementMethod[];
}

/** What a section's header says. */
export function chipText(chip: Chip, context: ChipContext): string[] {
  const { settings } = context;
  switch (chip.id) {
    case "record": {
      const status = context.recording;
      return status?.active === true ? [formatQuantity(status.seconds, "s", 3), formatQuantity(status.bytes, "B", 3)] : ["off"];
    }
    case "traces":
      return traceSummary(settings, context.hidden, context.channels, context.stream);
    case "markers":
      return markerSummary(settings);
    case "measure":
      return measureSummary(context.methods, settings, "measure");
    case "standards":
      return context.planTitle === null ? measureSummary(context.methods, settings, "standards") : [context.planTitle];
    default: {
      const fft = chip.id !== "bandwidth" || chip.parameterIds.length > 0 ? [] : context.rbws.map((rbw) => (rbw === 0 ? "RBW auto" : `RBW ${formatQuantity(rbw, "Hz", 4)}`));
      const offset = chip.id === "amplitude" && context.offset !== 0 ? [`offset ${numberText(context.offset)} dB`] : [];
      return [...offset, ...fft, ...chipSummary(context.schema, context.values, chip)];
    }
  }
}
