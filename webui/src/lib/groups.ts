import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";
import { inForce } from "./rendered";

export interface Chip {
  id: string;
  label: string;
  parameterIds: string[];
  actionIds: string[];
}

/** The id doubles as the schema group that places a parameter there. */
export const chip_order: { id: string; label: string; tags: string[] }[] = [
  { id: "mode", label: "Mode", tags: ["device.mode"] }, // decides what the others are: the card shows it without a header
  { id: "receiver", label: "Receiver", tags: ["receiver.frequency", "receiver.detector"] },
  { id: "frequency", label: "Frequency", tags: ["spectrum.start", "spectrum.stop", "spectrum.center", "spectrum.span", "spectrum.points", "iq.center", "iq.sample_rate"] },
  { id: "input", label: "Input", tags: [] }, // placed by the schema group
  { id: "bandwidth", label: "Bandwidth", tags: ["spectrum.rbw", "spectrum.vbw", "vna.if_bandwidth", "spectrum.enbw_ratio"] },
  {
    id: "amplitude",
    label: "Amplitude",
    tags: ["spectrum.level_unit", "spectrum.ref_level", "spectrum.display_range", "spectrum.attenuation", "spectrum.preamp", "correction.transducer"],
  },
  { id: "sweep", label: "Sweep", tags: ["spectrum.sweep_time", "spectrum.continuous", "spectrum.single_sweep", "receiver.scan"] },
  { id: "trigger", label: "Trigger", tags: ["spectrum.trigger"] },
  { id: "position", label: "Position", tags: ["device.position"] },
  { id: "setup", label: "Setup", tags: [] },
  { id: "traces", label: "Traces", tags: ["spectrum.detector", "spectrum.trace_mode", "spectrum.average_count", "spectrum.trace_enabled"] },
  { id: "markers", label: "Markers", tags: [] },
  { id: "peaks", label: "Peaks", tags: ["receiver.peaks"] },
  { id: "measure", label: "Measure", tags: [] },
  { id: "standards", label: "Standards", tags: [] },
  { id: "generator", label: "Generator", tags: ["generator.frequency", "generator.level", "generator.output"] },
];

/** A device's own level offset; the card offers layer 2's where there is none. */
export const device_level_offset = "ref_level.offset";

/** null without one */
export function runParameterOf(schema: SchemaJson | null): SchemaParameter | null {
  return (schema?.parameters ?? []).find((entry) => entry.tag === "spectrum.continuous" && entry.type === "boolean" && entry.access !== "read") ?? null;
}

/** The Run/Stop, Single and Preset buttons and the Calibration row of a VNA. */
export function drawnByCard(schema: SchemaJson, id: string): boolean {
  return (
    runParameterOf(schema)?.id === id ||
    (schema.actions ?? []).some((action) => action.id === id && (action.tag === "spectrum.single_sweep" || action.tag === "device.preset")) ||
    (schema.parameters ?? []).find((parameter) => parameter.tag === "vna.calibration")?.id === id
  );
}

/** The schema group decides, else the tag; an auto switch goes with its target, the rest into Setup. */
export function chips(schema: SchemaJson): Chip[] {
  const result = new Map<string, Chip>();
  for (const entry of chip_order) {
    result.set(entry.id, { id: entry.id, label: entry.label, parameterIds: [], actionIds: [] });
  }
  const tag_to_chip = new Map<string, string>();
  for (const entry of chip_order) {
    for (const tag of entry.tags) {
      tag_to_chip.set(tag, entry.id);
    }
  }
  const target_of = new Map<string, string>();
  for (const parameter of schema.parameters ?? []) {
    if (parameter.auto_of !== undefined && parameter.auto_of !== "") {
      target_of.set(parameter.id, parameter.auto_of);
    }
  }
  const switched = (schema.parameters ?? []).some((parameter) => parameter.tag === "generator.output");
  const group_of = (tag: string | undefined, group: string | undefined, id: string): string => {
    const target = target_of.get(id);
    if (target !== undefined) {
      const parameter = (schema.parameters ?? []).find((entry) => entry.id === target);
      return parameter === undefined ? "setup" : group_of(parameter.tag, parameter.group, target);
    }
    // A source without a switch is the stimulus of a sweep: its level belongs to the levels.
    if (tag === "device.mode") {
      return "mode";
    }
    if (tag === "generator.level" && !switched) {
      return "amplitude";
    }
    // The same tag can sit in different chips, so the device's own group goes first.
    if (group !== undefined && result.has(group)) {
      return group;
    }
    if (tag !== undefined && tag_to_chip.get(tag) !== undefined) {
      return tag_to_chip.get(tag)!;
    }
    return "setup";
  };
  // Where no stream has device traces (a VNA's s11...), the parameters are the sweep's.
  const streams = schema.streams ?? [];
  const traced = streams.length === 0 || streams.some((stream) => (stream.channels ?? []).some((channel) => channel.startsWith("trace[")));
  for (const parameter of (schema.parameters ?? []).filter((candidate) => !drawnByCard(schema, candidate.id))) {
    const chip = group_of(parameter.tag, parameter.group, parameter.id);
    result.get(chip === "traces" && !traced ? "sweep" : chip)?.parameterIds.push(parameter.id);
  }
  // The noise bandwidth only explains the RBW: it stands after what the user sets.
  const bandwidth = result.get("bandwidth")!;
  const ratio = (id: string): number => ((schema.parameters ?? []).find((entry) => entry.id === id)?.tag === "spectrum.enbw_ratio" ? 1 : 0);
  bandwidth.parameterIds.sort((a, b) => ratio(a) - ratio(b));
  for (const action of (schema.actions ?? []).filter((candidate) => !drawnByCard(schema, candidate.id))) {
    result.get(group_of(action.tag, action.group, action.id))?.actionIds.push(action.id);
  }
  return [...result.values()].filter((chip) => chip.parameterIds.length > 0 || chip.actionIds.length > 0);
}

/** None where the section holds nothing else: it would show only that key. */
export function underMore(schema: SchemaJson, chip: Chip, drawn: string[]): string[] {
  const expert = drawn.filter((id) => id !== device_level_offset && (schema.parameters ?? []).find((parameter) => parameter.id === id)?.advanced === true);
  return expert.length === drawn.length && chip.actionIds.length === 0 ? [] : expert;
}

/** `tables` marks a group drawn as one table with a selector. */
export interface Section {
  label: string;
  ids: string[];
  tables: boolean;
  /** goes on under the heading of the one before it */
  continued?: boolean;
}

/** A group of more than two read-only tables becomes one with a selector. */
export function chipSections(schema: SchemaJson, chip: string, ids: string[]): Section[] {
  const parameters = new Map((schema.parameters ?? []).map((parameter) => [parameter.id, parameter]));
  const sections = new Map<string, Section>([["", { label: "", ids: [], tables: false }]]);
  for (const id of ids) {
    const group = parameters.get(id)?.group ?? "";
    const label = group === chip ? "" : ((schema.groups ?? []).find((entry) => entry.id === group)?.label ?? "");
    const section = sections.get(label) ?? { label, ids: [], tables: false };
    sections.set(label, section);
    section.ids.push(id);
  }
  const table = (id: string): boolean => parameters.get(id)?.type === "table" && parameters.get(id)?.access === "read";
  return [...sections.values()].flatMap((section) => {
    const tables = section.ids.filter(table);
    if (tables.length <= 2) {
      return section.ids.length === 0 ? [] : [section];
    }
    const rest = section.ids.filter((id) => !table(id));
    const picked: Section = { label: section.label, ids: tables, tables: true };
    return rest.length === 0 ? [picked] : [{ ...section, ids: rest }, { ...picked, continued: true }];
  });
}

/** What the card adds to the schema's chips. */
export interface CardRows {
  trace: boolean;
  standards: boolean;
  bandwidth: boolean;
  amplitude: boolean;
  record: boolean;
}

/** The card's sections in order: only those with something in force, `mode` stands above them. */
export function chipRow(schema: SchemaJson | null, values: Record<string, JsonValue>, rows: CardRows): Chip[] {
  const parameters = schema?.parameters ?? [];
  const applies = (id: string): boolean => inForce(parameters.find((parameter) => parameter.id === id), values, parameters);
  const list = schema === null ? [] : chips(schema).filter((chip) => chip.actionIds.length > 0 || chip.parameterIds.some(applies));
  const add = (id: string, label: string, wanted: boolean): void => {
    if (wanted && !list.some((chip) => chip.id === id)) {
      list.push({ id, label, parameterIds: [], actionIds: [] });
    }
  };
  add("traces", "Traces", rows.trace);
  add("markers", "Markers", rows.trace);
  add("measure", "Measure", rows.trace);
  add("standards", "Standards", rows.trace && rows.standards);
  add("bandwidth", "Bandwidth", rows.bandwidth);
  add("amplitude", "Amplitude", rows.amplitude);
  const rank = (id: string): number => {
    const at = chip_order.findIndex((entry) => entry.id === id);
    return at < 0 ? chip_order.length : at;
  };
  list.sort((left, right) => rank(left.id) - rank(right.id));
  add("record", "Record", rows.record);
  return list.filter((chip) => chip.id !== "mode");
}
