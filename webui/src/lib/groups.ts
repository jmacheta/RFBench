/**
 * The chips of a device card: the parameters and actions of a schema mapped by their tags and their schema groups onto
 * the common chips, in a fixed chip order. Pure functions, no Svelte.
 */

import type { SchemaJson } from "./panel";

/** One chip: a key of the card's chip row, the parameter ids and the action ids it opens. */
export interface Chip {
  id: string;
  label: string;
  parameterIds: string[];
  actionIds: string[];
}

/** The chips in their order; the id doubles as the schema group id that places a parameter there. */
export const chip_order: { id: string; label: string; tags: string[] }[] = [
  { id: "frequency", label: "Frequency", tags: ["spectrum.start", "spectrum.stop", "spectrum.center", "spectrum.span", "spectrum.points"] },
  { id: "bandwidth", label: "Bandwidth", tags: ["spectrum.rbw", "spectrum.vbw", "vna.if_bandwidth", "spectrum.enbw_ratio"] },
  {
    id: "amplitude",
    label: "Amplitude",
    tags: ["spectrum.level_unit", "spectrum.ref_level", "spectrum.display_range", "spectrum.attenuation", "spectrum.preamp", "correction.transducer"],
  },
  { id: "sweep", label: "Sweep", tags: ["spectrum.sweep_time", "spectrum.continuous", "spectrum.single_sweep"] },
  { id: "trigger", label: "Trigger", tags: ["spectrum.trigger"] },
  { id: "position", label: "Position", tags: ["device.position"] },
  { id: "setup", label: "Setup", tags: ["device.mode"] },
  { id: "traces", label: "Traces", tags: ["spectrum.detector", "spectrum.trace_mode", "spectrum.average_count", "spectrum.average_domain", "spectrum.trace_enabled"] },
  { id: "markers", label: "Markers", tags: [] },
  { id: "measure", label: "Measure", tags: [] },
  { id: "generator", label: "Generator", tags: ["generator.frequency", "generator.level", "generator.output"] },
];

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
  const group_of = (tag: string | undefined, group: string | undefined, id: string): string => {
    const target = target_of.get(id);
    if (target !== undefined) {
      const parameter = (schema.parameters ?? []).find((entry) => entry.id === target);
      return parameter === undefined ? "setup" : group_of(parameter.tag, parameter.group, target);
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
  for (const parameter of schema.parameters ?? []) {
    const chip = group_of(parameter.tag, parameter.group, parameter.id);
    result.get(chip === "traces" && !traced ? "sweep" : chip)?.parameterIds.push(parameter.id);
  }
  // An action is a key inside its chip; its tag or its group places it like a parameter's.
  for (const action of schema.actions ?? []) {
    result.get(group_of(action.tag, action.group, action.id))?.actionIds.push(action.id);
  }
  // A chip the schema leaves empty has no key: the row shows only the chips the device fills.
  return [...result.values()].filter((chip) => chip.parameterIds.length > 0 || chip.actionIds.length > 0);
}