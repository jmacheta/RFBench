/**
 * The chips of a device card: the parameters and actions of a schema mapped by their tags and their schema groups onto
 * the common chips, in a fixed chip order. Pure functions, no Svelte.
 */

import { vnaPorts } from "./calibration";
import type { SchemaJson, SchemaParameter } from "./panel";

/** One chip: a key of the card's chip row, the parameter ids and the action ids it opens. */
export interface Chip {
  id: string;
  label: string;
  parameterIds: string[];
  actionIds: string[];
}

/** The chips in their order; the id doubles as the schema group id that places a parameter there. */
export const chip_order: { id: string; label: string; tags: string[] }[] = [
  { id: "mode", label: "Mode", tags: ["device.mode"] }, // decides what the others are: the card shows it without a header
  { id: "frequency", label: "Frequency", tags: ["spectrum.start", "spectrum.stop", "spectrum.center", "spectrum.span", "spectrum.points", "iq.center", "iq.sample_rate"] },
  { id: "input", label: "Input", tags: [] }, // the receiver and its antenna, placed by the schema group
  { id: "bandwidth", label: "Bandwidth", tags: ["spectrum.rbw", "spectrum.vbw", "vna.if_bandwidth", "spectrum.enbw_ratio"] },
  {
    id: "amplitude",
    label: "Amplitude",
    tags: ["spectrum.level_unit", "spectrum.ref_level", "spectrum.display_range", "spectrum.attenuation", "spectrum.preamp", "correction.transducer"],
  },
  { id: "sweep", label: "Sweep", tags: ["spectrum.sweep_time", "spectrum.continuous", "spectrum.single_sweep"] },
  { id: "trigger", label: "Trigger", tags: ["spectrum.trigger"] },
  { id: "position", label: "Position", tags: ["device.position"] },
  { id: "setup", label: "Setup", tags: [] },
  { id: "traces", label: "Traces", tags: ["spectrum.detector", "spectrum.trace_mode", "spectrum.average_count", "spectrum.trace_enabled"] },
  { id: "markers", label: "Markers", tags: [] },
  { id: "measure", label: "Measure", tags: [] },
  { id: "generator", label: "Generator", tags: ["generator.frequency", "generator.level", "generator.output"] },
];

/** The switch the card's Run and Stop work on: the writable boolean tagged `spectrum.continuous`; null without one. */
export function runParameterOf(schema: SchemaJson | null): SchemaParameter | null {
  return (schema?.parameters ?? []).find((entry) => entry.tag === "spectrum.continuous" && entry.type === "boolean" && entry.access !== "read") ?? null;
}

/**
 * Whether the card draws a parameter or an action itself, so no chip repeats it: the Run/Stop and Single buttons and
 * the Calibration row of a VNA.
 *
 * @param schema the schema
 * @param id the parameter's or action's id
 *
 * @return true for what stands outside the chips
 */
export function drawnByCard(schema: SchemaJson, id: string): boolean {
  return (
    runParameterOf(schema)?.id === id ||
    (schema.actions ?? []).find((action) => action.tag === "spectrum.single_sweep")?.id === id ||
    (vnaPorts(schema) > 0 && (schema.parameters ?? []).find((parameter) => parameter.tag === "vna.calibration")?.id === id)
  );
}

/**
 * Maps the parameters and actions of a schema onto chips: a schema group that names a chip places the parameter there,
 * else its tag does, a parameter with `auto_of` belongs to the chip of its target, and everything else goes into Setup
 * — More is dissolved. A chip the schema leaves empty is not in the result.
 *
 * @param schema the schema as `device.schema` carries it
 *
 * @return the chips in chip order that hold something, each with its parameter and action ids
 */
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
  // The target of an auto switch decides its chip, so the switch and its value open together.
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
    // The mode stands over everything it changes, and a source without a switch is the stimulus of a sweep: its level
    // belongs to the levels.
    if (tag === "device.mode") {
      return "mode";
    }
    if (tag === "generator.level" && !switched) {
      return "amplitude";
    }
    // The device's own group decides first: the same tag can sit in different chips (tinySA's Points in Sweep, the
    // FSH's in Frequency), and a plugin names the chip by the group id when it wants that.
    if (group !== undefined && result.has(group)) {
      return group;
    }
    if (tag !== undefined && tag_to_chip.get(tag) !== undefined) {
      return tag_to_chip.get(tag)!;
    }
    return "setup";
  };
  // The Traces chip draws the device's traces only; where no stream has one (a VNA's s11...), its parameters are the sweep's.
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
  // An action is a key inside its chip; its tag or its group places it like a parameter's.
  for (const action of (schema.actions ?? []).filter((candidate) => !drawnByCard(schema, candidate.id))) {
    result.get(group_of(action.tag, action.group, action.id))?.actionIds.push(action.id);
  }
  // A chip the schema leaves empty has no key: the row shows only the chips the device fills.
  return [...result.values()].filter((chip) => chip.parameterIds.length > 0 || chip.actionIds.length > 0);
}

/**
 * The expert settings that wait under a section's "More": none where the section holds nothing else, as it would show
 * only that key.
 *
 * @param schema the schema
 * @param chip the chip
 * @param drawn the chip's parameters in force
 *
 * @return the ids under More
 */
export function underMore(schema: SchemaJson, chip: Chip, drawn: string[]): string[] {
  const expert = drawn.filter((id) => (schema.parameters ?? []).find((parameter) => parameter.id === id)?.advanced === true);
  return expert.length === drawn.length && chip.actionIds.length === 0 ? [] : expert;
}

/** One run of a chip's parameters under one heading; `tables` marks a group drawn as one selectable table. */
export interface Section {
  label: string;
  ids: string[];
  tables: boolean;
  /** The section goes on under the heading of the one before it. */
  continued?: boolean;
}

/**
 * A chip's parameters by their schema group: first those of the chip itself or of no group, then each other group under
 * its label. A group of more than two read-only tables is drawn as one table with a selector.
 *
 * @param schema the schema
 * @param chip the chip's id
 * @param ids the chip's parameter ids to draw
 *
 * @return the sections in the order their groups first appear
 */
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
