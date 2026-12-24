/**
 * The mechanical calibration kits of the editor: the fields printed on kits, and the form as text to and from the
 * protocol's kit. No Svelte.
 */

/** A standard of a kit: the model's numbers, or a Touchstone file's text. A missing one is ideal. */
export type Standard = Record<string, number | string>;

export interface Kit {
  name: string;
  open?: Standard;
  short?: Standard;
  load?: Standard;
  through?: Standard;
}

export const standard_names = ["open", "short", "load", "through"] as const;
export type StandardName = (typeof standard_names)[number];

const line: [string, string][] = [
  ["delay_ps", "Offset delay (ps)"],
  ["loss_gohm_s", "Offset loss (GΩ/s)"],
  ["z0_ohm", "Offset Z0 (Ω)"],
];

/** The model's fields per standard with their printed units; an empty one is the ideal value. */
export const fields: Record<StandardName, [string, string][]> = {
  open: [...line, ["c0", "C0 (10⁻¹⁵ F)"], ["c1", "C1 (10⁻²⁷ F/Hz)"], ["c2", "C2 (10⁻³⁶ F/Hz²)"], ["c3", "C3 (10⁻⁴⁵ F/Hz³)"]],
  short: [...line, ["l0", "L0 (10⁻¹² H)"], ["l1", "L1 (10⁻²⁴ H/Hz)"], ["l2", "L2 (10⁻³³ H/Hz²)"], ["l3", "L3 (10⁻⁴² H/Hz³)"]],
  load: [...line, ["r_ohm", "Resistance (Ω)"], ["l0", "Series L (10⁻¹² H)"]],
  through: line,
};

/** The editor's state: the texts of every standard's fields, or its Touchstone file. */
export interface KitForm {
  name: string;
  standards: Record<StandardName, { values: Record<string, string>; touchstone: string | null }>;
}

export function formOf(kit: Kit): KitForm {
  const standards = Object.fromEntries(
    standard_names.map((name) => {
      const held = kit[name] ?? {};
      const touchstone = typeof held.touchstone === "string" ? held.touchstone : null;
      const values = Object.fromEntries(fields[name].map(([key]) => [key, typeof held[key] === "number" ? String(held[key]).replace(".", ",") : ""]));
      return [name, { values, touchstone }];
    }),
  ) as KitForm["standards"];
  return { name: kit.name, standards };
}

/** @return the kit, or why the form is none */
export function kitOf(form: KitForm): { kit: Kit } | { problem: string } {
  const name = form.name.trim();
  if (name === "") {
    return { problem: "The kit needs a name." };
  }
  const kit: Kit = { name };
  for (const standard of standard_names) {
    const { values, touchstone } = form.standards[standard];
    if (touchstone !== null) {
      kit[standard] = { touchstone };
      continue;
    }
    const held: Standard = {};
    for (const [key, label] of fields[standard]) {
      const text = values[key].trim();
      if (text === "") {
        continue;
      }
      const number = Number(text.replace(",", "."));
      if (!Number.isFinite(number)) {
        return { problem: `${standard}: ${label} is not a number.` };
      }
      held[key] = number;
    }
    if (Object.keys(held).length > 0) {
      kit[standard] = held;
    }
  }
  return { kit };
}
