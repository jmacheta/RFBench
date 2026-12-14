/**
 * The softkey groups of doc/plan.md#p5l: the parameters of a schema mapped by their tags (the tag table of
 * doc/device_model.md) onto the keys of the analyzer-style menu. Pure functions, no Svelte.
 */

import type { SchemaJson } from "./panel";

/** One softkey group: a key of the menu, the parameter ids and the action ids it opens. */
export interface SoftkeyGroup {
  id: string;
  label: string;
  parameterIds: string[];
  actionIds: string[];
}

/** The groups in menu order; parameters and actions no tag names go into "more". */
const group_order: { id: string; label: string; tags: string[] }[] = [
  {
    id: "frequency",
    label: "Frequency",
    tags: ["spectrum.start", "spectrum.stop", "spectrum.center", "spectrum.span", "spectrum.points"],
  },
  {
    id: "bandwidth",
    label: "Bandwidth",
    tags: [
      "spectrum.rbw",
      "vna.if_bandwidth",
      "spectrum.vbw",
      "spectrum.enbw_ratio",
      "spectrum.detector",
      "spectrum.trace_mode",
      "spectrum.average_domain",
      "spectrum.average_count",
    ],
  },
  {
    id: "amplitude",
    label: "Amplitude",
    tags: ["spectrum.level_unit", "spectrum.ref_level", "spectrum.display_range", "spectrum.attenuation", "spectrum.preamp"],
  },
  {
    id: "sweep",
    label: "Sweep",
    tags: ["spectrum.sweep_time", "spectrum.continuous", "spectrum.single_sweep"],
  },
  {
    id: "trigger",
    label: "Trigger",
    tags: ["spectrum.trigger"],
  },
  {
    id: "transducers",
    label: "Transducers",
    tags: ["correction.transducer"],
  },
  {
    id: "position",
    label: "Position",
    tags: ["device.position"],
  },
];

/** The key of the parameters and actions no tag maps onto a group. */
export const more_group_id = "more";

/**
 * Maps the parameters and actions of a schema onto softkey groups by their tags: a parameter with `auto_of` belongs to
 * the group of its target, everything no tag names goes into "more", and a group the schema leaves empty has no key.
 *
 * @param schema the schema as `device.schema` carries it
 *
 * @return the groups in menu order that hold something, each with its parameter and action ids
 */
export function softkeyGroups(schema: SchemaJson): SoftkeyGroup[] {
  const groups = new Map<string, SoftkeyGroup>();
  for (const entry of [...group_order, { id: more_group_id, label: "More", tags: [] }]) {
    groups.set(entry.id, { id: entry.id, label: entry.label, parameterIds: [], actionIds: [] });
  }
  const tag_to_group = new Map<string, string>();
  for (const entry of group_order) {
    for (const tag of entry.tags) {
      tag_to_group.set(tag, entry.id);
    }
  }
  // The target of an auto switch decides its group, so the switch and its value open together.
  const target_of = new Map<string, string>();
  for (const parameter of schema.parameters ?? []) {
    if (parameter.auto_of !== undefined && parameter.auto_of !== "") {
      target_of.set(parameter.id, parameter.auto_of);
    }
  }
  const group_of = (tag: string | undefined, id: string): string => {
    const target = target_of.get(id);
    if (target !== undefined) {
      const parameter = (schema.parameters ?? []).find((entry) => entry.id === target);
      return parameter === undefined ? more_group_id : group_of(parameter.tag, target);
    }
    return (tag !== undefined && tag_to_group.get(tag)) || more_group_id;
  };
  for (const parameter of schema.parameters ?? []) {
    groups.get(group_of(parameter.tag, parameter.id))?.parameterIds.push(parameter.id);
  }
  // An action is a key inside its group; its tag places it like a parameter's tag does.
  for (const action of schema.actions ?? []) {
    const group = group_of(action.tag, action.id);
    groups.get(group)?.actionIds.push(action.id);
  }
  // A group the schema leaves empty has no key: the menu shows only the groups the device has (doc/webui.md#screens).
  return [...groups.values()].filter((group) => group.parameterIds.length > 0 || group.actionIds.length > 0);
}