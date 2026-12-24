/** The message of a caught reason, for display. */
export function errorMessage(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/**
 * The SI prefixes as a lookup for input, case-insensitive where that is unambiguous; in a field whose unit is `Hz` `m`
 * and `M` both mean mega, in any other unit `m` is milli (the caller applies that rule).
 */
const input_prefixes: Record<string, number> = {
  p: 1e-12,
  n: 1e-9,
  u: 1e-6,
  "µ": 1e-6, // U+00B5, and U+03BC below: both spell micro
  "μ": 1e-6,
  m: 1e-3,
  k: 1e3,
  K: 1e3,
  M: 1e6,
  g: 1e9,
  G: 1e9,
  t: 1e12,
  T: 1e12,
};

/** The SI prefixes for display, largest first; the empty symbol is the unit itself. */
const display_prefixes: { symbol: string; factor: number }[] = [
  { symbol: "T", factor: 1e12 },
  { symbol: "G", factor: 1e9 },
  { symbol: "M", factor: 1e6 },
  { symbol: "k", factor: 1e3 },
  { symbol: "", factor: 1 },
  { symbol: "m", factor: 1e-3 },
  { symbol: "µ", factor: 1e-6 },
  { symbol: "n", factor: 1e-9 },
  { symbol: "p", factor: 1e-12 },
];

/**
 * The significant digits a read-only display shows, after the SI prefix choice: the settings line and the read-only
 * value fields round to 4.
 */
export const display_digits = 4;

/** The significant digits the field's own text shows, after the SI prefix choice. */
export const field_digits = 6;

/** The number part of a quantity: a sign, digits, at most one point and an optional exponent. */
const quantity_number = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?/;

/** The result of parsing a quantity's text: the value it stands for, or the reason the text is no quantity of it. */
export type QuantityResult = { ok: true; value: number } | { ok: false; reason: string };

/**
 * Parses the text of a number field into the value it stands for: a number with a decimal comma or point, optional
 * spaces, an optional SI prefix, and an optional unit equal to the parameter's unit, case-insensitive. The prefixes are
 * case-insensitive where that is unambiguous (`k`/`K`, `g`/`G`, `t`/`T`); `M` is mega and `m` is mega in a field whose
 * unit is `Hz` but milli in any other unit; `u`/`µ` are micro. A unit with `dB` in it takes no prefix.
 *
 * @param text the text of the field
 * @param unit the parameter's unit
 * @param shown the unit the field shows beside the number, such as `MHz`; a bare number is in it
 *
 * @return the value, or the reason the text is no quantity of this unit
 */
export function parseQuantity(text: string, unit: string, shown = unit): QuantityResult {
  // U+2212 as well: the UI renders a minus as U+2212 (commaNumber), so a rendered value re-commits.
  const trimmed = text.trim().replaceAll(",", ".").replaceAll("−", "-");
  const match = quantity_number.exec(trimmed);
  if (match === null) {
    return { ok: false, reason: "not a number" };
  }
  const value = Number(match[0]);
  let rest = trimmed.slice(match[0].length).trim();
  const lower = unit.toLowerCase();
  let factor = 1;
  if (rest === "") {
    factor = display_prefixes.find((prefix) => prefix.symbol + unit === shown)?.factor ?? 1;
  } else if (rest.toLowerCase() !== lower && rest[0] in input_prefixes) {
    if (lower.includes("db")) {
      return { ok: false, reason: `unknown unit \`${rest}\`` }; // a unit with dB in it takes no prefix
    }
    const symbol = rest[0];
    factor = symbol === "m" && lower === "hz" ? 1e6 : input_prefixes[symbol];
    rest = rest.slice(1).trim();
  }
  if (rest !== "" && rest.toLowerCase() !== lower) {
    return { ok: false, reason: `unknown unit \`${rest}\`` }; // the unit text has to be the parameter's unit, case-insensitive
  }
  // Rounded to 15 digits so that 2.01k is 2010, not 2009.9999999999998.
  const result = Number((value * factor).toPrecision(15));
  return Number.isFinite(result) ? { ok: true, value: result } : { ok: false, reason: "not a number" };
}

/**
 * A number with up to `digits` significant digits, no exponent for the ranges the UI shows, and trailing zeros dropped.
 *
 * @param value the number
 * @param digits the significant digits, 9 by default
 *
 * @return its text
 */
function significant(value: number, digits = 9): string {
  if (!Number.isFinite(value) || value === 0) {
    return String(value);
  }
  let text = String(Number(value.toPrecision(digits)));
  if (text.includes(".")) {
    text = text.replace(/0+$/, "").replace(/\.$/, "");
  }
  return text;
}

/**
 * Shows a number: a `dB` unit, an integer of an empty unit and 0 stay plain; every other number takes the prefix chosen
 * so 1 ≤ |mantissa| < 1000, then the unit (the prefix symbol in front of it).
 *
 * @param value the number
 * @param unit the parameter's unit
 * @param digits the significant digits after the prefix choice, 9 by default; a read-only display passes
 * {@link display_digits}
 *
 * @return the text, the unit appended with a space when it is not empty
 */
export function formatQuantity(value: number, unit: string, digits = 9): string {
  const suffix = unit === "" ? "" : ` ${unit}`;
  const plain = unit.toLowerCase().includes("db") || (unit === "" && Number.isInteger(value));
  if (!Number.isFinite(value) || value === 0 || plain) {
    return significant(value, digits) + suffix;
  }
  // The prefix follows the value rounded to `digits`, so 999.9999999 Hz shows as 1 kHz.
  const magnitude = Math.abs(Number(value.toPrecision(digits)));
  for (const prefix of display_prefixes) {
    if (magnitude < prefix.factor) {
      continue; // no prefix reaches this small; the plain form shows
    }
    if (magnitude / prefix.factor >= 1000) {
      break; // the mantissa would leave 1..999; the plain form shows
    }
    const mantissa = significant(value / prefix.factor, digits);
    const label = prefix.symbol + unit;
    return label === "" ? mantissa : `${mantissa} ${label}`;
  }
  return significant(value, digits) + suffix;
}

/**
 * One device value as the text of a read-only field: a number in the SI form with at most {@link display_digits}
 * significant digits, anything else as {@link formatValue} shows it.
 *
 * @param value the JSON value of the parameter
 * @param unit the parameter's unit
 *
 * @return the text
 */
export function formatReadonly(value: unknown, unit: string): string {
  return typeof value === "number" ? formatQuantity(value, unit, display_digits) : formatValue(value);
}

/** A text from the server, such as a calibration's label, with decimal commas in its numbers. */
export function commaDecimals(text: string): string {
  return text.replace(/(\d)\.(?=\d)/g, "$1,");
}

/** {@link formatQuantity} with the decimal comma of the readouts. */
export function commaQuantity(value: number, unit: string, digits?: number): string {
  return commaNumber(formatQuantity(value, unit, digits));
}

/** A number as the chip grid shows it: the mantissa in the value box, the unit in the unit column. */
export interface ValueParts {
  mantissa: string;
  unit: string;
}

/**
 * The text of a number with a decimal comma and U+2212 for a minus sign, as the chip grid and the readout corner show
 * it; an already-formatted text passes through the same two replacements.
 *
 * @param value the number, or its text
 *
 * @return its text with the comma decimal
 */
export function commaNumber(value: number | string): string {
  return String(value).replace(".", ",").replace("-", "−");
}

// The SI tables of the Hz and s fields: the unit and its factor, largest last.
const si_hz: { unit: string; factor: number }[] = [
  { unit: "Hz", factor: 1 },
  { unit: "kHz", factor: 1e3 },
  { unit: "MHz", factor: 1e6 },
  { unit: "GHz", factor: 1e9 },
  { unit: "THz", factor: 1e12 },
];
const si_s: { unit: string; factor: number }[] = [
  { unit: "ns", factor: 1e-9 },
  { unit: "µs", factor: 1e-6 },
  { unit: "ms", factor: 1e-3 },
  { unit: "s", factor: 1 },
];

/**
 * Shows a value of an `Hz` or `s` field: the unit with the shortest exact representation, a mantissa of at least 1
 * and below 10 000 preferred, the larger unit on a tie, and a decimal comma (`868` Hz, `8,68` kHz, `1101` MHz, `1,1` GHz, `120` ms). A
 * value no unit represents exactly stays plain.
 *
 * @param value the value in the parameter's unit
 * @param unit the parameter's unit, `Hz` or `s`
 * @param digits the significant digits of the plain fallback
 *
 * @return the mantissa and the unit as separate texts
 */
export function formatSI(value: number, unit: string, digits = field_digits): ValueParts {
  const table = unit === "s" ? si_s : si_hz;
  if (!Number.isFinite(value) || value === 0) {
    return { mantissa: commaNumber(value), unit };
  }
  let best: ValueParts | null = null;
  let bestGe1: ValueParts | null = null;
  for (const { unit: name, factor } of table) {
    const mantissa = value / factor;
    const rounded = Math.round(mantissa * 1e9);
    if (Math.abs(mantissa * 1e9 - rounded) > 1e-2 || !Number.isSafeInteger(rounded)) {
      continue; // not an exact decimal of this unit
    }
    const parts = { mantissa: commaNumber(significant(mantissa, digits)), unit: name };
    // A mantissa of five digits or more reads worse than the fraction of the next unit (502,326 MHz, not 502326 kHz).
    if (mantissa >= 1 && mantissa < 1e4 && (bestGe1 === null || parts.mantissa.length <= bestGe1.mantissa.length)) {
      bestGe1 = parts; // `<=` sends a tie to the larger unit, the table's order
    }
    if (best === null || parts.mantissa.length <= best.mantissa.length) {
      best = parts;
    }
  }
  const chosen = bestGe1 ?? best;
  return chosen ?? { mantissa: commaNumber(significant(value, digits)), unit };
}

/**
 * Shows a value of any other numeric field as {@link formatQuantity} does — the prefix that keeps the mantissa in
 * 1..999 — but with the mantissa and the unit split for the chip grid's columns, and the decimal comma of
 * {@link formatSI}.
 *
 * @param value the value in the parameter's unit
 * @param unit the parameter's unit
 * @param digits the significant digits after the prefix choice
 *
 * @return the mantissa and the unit as separate texts
 */
export function formatParts(value: number, unit: string, digits = field_digits): ValueParts {
  const text = formatQuantity(value, unit, digits);
  const split = text.lastIndexOf(" ");
  if (split > 0) {
    // The scaled unit sits after the space (`300 mV`, `1 kHz`, `1.5005 k` for an empty unit).
    return { mantissa: commaNumber(text.slice(0, split)), unit: text.slice(split + 1) };
  }
  return { mantissa: commaNumber(text), unit };
}

/** A value as a number field shows it: SI form for `Hz` and `s`, else the display prefix rule. */
export function fieldParts(value: number, unit: string, digits = field_digits): ValueParts {
  return unit === "Hz" || unit === "s" ? formatSI(value, unit, digits) : formatParts(value, unit, digits);
}

/** Whether a field shows two values as the same text, so that telling one was turned into the other says nothing. */
export function readAlike(a: number, b: number, unit: string, digits = field_digits): boolean {
  const [left, right] = [fieldParts(a, unit, digits), fieldParts(b, unit, digits)];
  return left.mantissa === right.mantissa && left.unit === right.unit;
}

/**
 * The text of a write outcome beside its field: a `coerced` outcome shows the value the device applied in the settings
 * line's form, a `rejected` one the plugin's message.
 *
 * @param outcome the outcome name, `coerced` or `rejected`
 * @param value the result's value as read back
 * @param message the plugin's message
 * @param unit the parameter's unit
 *
 * @return the text to show
 */
export function outcomeText(outcome: string, value: unknown, message: string, unit: string): string {
  if (outcome === "coerced" && typeof value === "number") {
    return `coerced to ${commaQuantity(value, unit, display_digits)}`;
  }
  return message === "" ? outcome : `${outcome}: ${message}`;
}

/**
 * One device value as its JSON encoding shows it, for the plain list.
 *
 * @param value the JSON value of one parameter
 *
 * @return the value as text; null shows as an em dash, anything else as JSON
 */
export function formatValue(value: unknown): string {
  if (value === null || value === undefined) {
    return "—";
  }
  if (typeof value === "boolean") {
    return value ? "true" : "false";
  }
  if (typeof value === "number" || typeof value === "string") {
    return String(value);
  }
  return JSON.stringify(value);
}