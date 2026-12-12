/**
 * The settings line above the spectrum plot (doc/plan.md#p5l): the current settings of an analyzer as label/value
 * pairs, values in the `formatQuantity` form of doc/webui.md#screens. Pure functions, no Svelte.
 */

import { display_digits, formatQuantity } from "./format";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";

/** One entry of the settings line. */
export interface SettingsEntry {
  label: string;
  text: string;
}

/** The tags whose parameters the settings line shows, in line order. */
const setting_tags: { tag: string; label: string }[] = [
  { tag: "spectrum.center", label: "Center" },
  { tag: "spectrum.span", label: "Span" },
  { tag: "spectrum.start", label: "Start" },
  { tag: "spectrum.stop", label: "Stop" },
  { tag: "spectrum.rbw", label: "RBW" },
  { tag: "spectrum.vbw", label: "VBW" },
  { tag: "spectrum.ref_level", label: "Ref level" },
  { tag: "spectrum.sweep_time", label: "Sweep" },
];

/**
 * Builds the settings line of a schema: one entry per tag the schema carries, a tag without a parameter or a value
 * dropped, the value shown with `formatQuantity`.
 *
 * @param schema the schema as `device.schema` carries it
 * @param values the current device values
 *
 * @return the entries of the settings line, in line order
 */
export function settingsEntries(schema: SchemaJson, values: Record<string, JsonValue>): SettingsEntry[] {
  const entries: SettingsEntry[] = [];
  for (const { tag, label } of setting_tags) {
    const parameter = (schema.parameters ?? []).find((candidate: SchemaParameter) => candidate.tag === tag);
    if (parameter === undefined) {
      continue;
    }
    const value = values[parameter.id];
    if (typeof value !== "number") {
      continue;
    }
    entries.push({ label, text: formatQuantity(value, parameter.unit ?? "", display_digits) });
  }
  return entries;
}