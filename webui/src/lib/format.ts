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

/** The significant digits of a read-only value, after the SI prefix choice. */
export const display_digits = 4;

/** The significant digits a field shows: 6, and never fewer than the integer part has, so 2.412345678 GHz keeps its hertz. */
function fieldDigits(value: number): number {
  const magnitude = Math.abs(value);
  return Math.min(15, Math.max(6, magnitude >= 1 ? Math.floor(Math.log10(magnitude)) + 1 : 0));
}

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
  // U+2212 as well: the UI renders a minus as U+2212 (numberText), so a rendered value re-commits.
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

/** Whether a text begins with a number, as far as {@link parseQuantity} reads one. */
export function isQuantityText(text: string): boolean {
  return quantity_number.test(text.trim().replaceAll(",", ".").replaceAll("−", "-"));
}

/**
 * The text of a number field one step up or down: the second significant digit of the shown number moves by one (100 to
 * 110, 88 to 89, 2.4 to 2.5), whatever stands after the number stays.
 *
 * @param text the field's text
 * @param up true for a larger value
 * @param coarse ten times the step
 * @param fixed the step to take instead, 0 for none
 *
 * @return the new text, or null when the text is no number
 */
export function stepText(text: string, up: boolean, coarse: boolean, fixed = 0): string | null {
  const plain = text.trim().replaceAll(",", ".").replaceAll("−", "-");
  const match = quantity_number.exec(plain);
  if (match === null) {
    return null;
  }
  const value = Number(match[0]);
  const step = (fixed > 0 ? fixed : value === 0 ? 1 : 10 ** (Math.floor(Math.log10(Math.abs(value))) - 1)) * (coarse ? 10 : 1);
  return numberText(Number((value + (up ? step : -step)).toPrecision(12))) + plain.slice(match[0].length);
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
  return String(Number(value.toPrecision(digits)));
}

/**
 * Shows a number: a `dB` unit, an integer of an empty unit and 0 stay plain; every other number takes the prefix chosen
 * so 1 ≤ |mantissa| < 1000, then the unit (the prefix symbol in front of it).
 *
 * @param value the number
 * @param unit the parameter's unit
 * @param digits the significant digits after the prefix choice, a field's by default; a read-only display passes
 * {@link display_digits}
 *
 * @return the text, the unit appended with a space when it is not empty
 */
export function formatQuantity(value: number, unit: string, digits = fieldDigits(value)): string {
  return numberText(plainQuantity(value, unit, digits));
}

function plainQuantity(value: number, unit: string, digits: number): string {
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

/** A number as the chip grid shows it: the mantissa in the value box, the unit in the unit column. */
export interface ValueParts {
  mantissa: string;
  unit: string;
}

/** A number, or its text, with a decimal point and U+2212 for a leading minus sign. */
export function numberText(value: number | string): string {
  return String(value).replace(/^-/, "−");
}

/** The decimals of a level read-out: 2 for a ratio in dB, 1 for an absolute level such as dBm. */
function levelDecimals(unit: string): number {
  return /^dB(\/|$)/i.test(unit) ? 2 : 1;
}

/** A measured level without its unit, rounded by the one rule of {@link levelDecimals}. */
export function levelNumber(value: number, unit: string): string {
  return numberText(value.toFixed(levelDecimals(unit)));
}

/** A measured value with its unit: a level by {@link levelNumber}, anything else with 4 digits after the prefix choice. */
export function levelText(value: number, unit: string): string {
  return unit.toLowerCase().includes("db") && Number.isFinite(value) ? `${levelNumber(value, unit)} ${unit}` : formatQuantity(value, unit, display_digits);
}

/** The decimal exponent of a resolution: 20 kHz resolves to 10 kHz, which is 4. */
const decade = (step: number): number => Math.floor(Math.log10(step) + 1e-9);

/**
 * A measured x as a read-out shows it: with the decimals the resolution carries and no more, always as many, so that a
 * moving marker does not change its width.
 *
 * @param value the value in the base unit
 * @param unit the base unit
 * @param spacing the distance of two points of the measurement; 0 or less when unknown: 6 significant digits
 *
 * @return the mantissa and the unit
 */
export function readoutParts(value: number, unit: string, spacing: number): ValueParts {
  const step = Math.min(spacing, Math.abs(value) / 10); // a value below the spacing keeps two digits
  const rounded = roundTo(value, step);
  const parts = formatParts(rounded, unit, 15);
  if (!(step > 0) || !Number.isFinite(value) || value === 0) {
    return formatParts(value, unit);
  }
  const factor = display_prefixes.find((prefix) => prefix.symbol + unit === parts.unit)?.factor ?? 1;
  const decimals = Math.min(12, Math.max(0, Math.round(Math.log10(factor)) - decade(step)));
  return { mantissa: numberText((rounded / factor).toFixed(decimals)), unit: parts.unit };
}

/** {@link readoutParts} as one text. */
export function readoutText(value: number, unit: string, step: number): string {
  const parts = readoutParts(value, unit, step);
  return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
}

/** A value rounded to the decade of a resolution; unchanged when the resolution is 0 or less. */
export function roundTo(value: number, step: number): number {
  if (!(step > 0) || !Number.isFinite(value)) {
    return value;
  }
  const exponent = decade(step);
  // A power of ten below 1 is no exact number: dividing by its reciprocal keeps the decimal.
  const rounded = exponent >= 0 ? Math.round(value / 10 ** exponent) * 10 ** exponent : Math.round(value * 10 ** -exponent) / 10 ** -exponent;
  return Number(rounded.toPrecision(15));
}

/** An end or the center of a window: with 4 digits, or as many as tell a thousandth of its span apart. */
export function windowText(value: number, unit: string, span: number): string {
  return formatQuantity(roundTo(value, Math.min(span, Math.abs(value)) / 1000), unit, 15);
}

/** The distance of two points of an x axis, 0 when it has fewer than two. */
export function pointSpacing(xs: ArrayLike<number>): number {
  return xs.length < 2 ? 0 : Math.abs(xs[xs.length - 1] - xs[0]) / (xs.length - 1);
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
 * and below 10 000 preferred, the larger unit on a tie (`868` Hz, `8.68` kHz, `1101` MHz, `1.1` GHz, `120` ms). A
 * value no unit represents exactly stays plain.
 *
 * @param exact the value in the parameter's unit
 * @param unit the parameter's unit, `Hz` or `s`
 * @param digits the significant digits
 *
 * @return the mantissa and the unit as separate texts
 */
export function formatSI(exact: number, unit: string, digits = fieldDigits(exact)): ValueParts {
  const value = Number.isFinite(exact) ? Number(exact.toPrecision(digits)) : exact;
  const table = unit === "s" ? si_s : si_hz;
  if (!Number.isFinite(value) || value === 0) {
    return { mantissa: numberText(value), unit };
  }
  let best: ValueParts | null = null;
  let bestGe1: ValueParts | null = null;
  for (const { unit: name, factor } of table) {
    const mantissa = value / factor;
    const rounded = Math.round(mantissa * 1e9);
    if (Math.abs(mantissa * 1e9 - rounded) > 1e-2 || !Number.isSafeInteger(rounded)) {
      continue; // not an exact decimal of this unit
    }
    const parts = { mantissa: numberText(significant(mantissa, 15)), unit: name };
    // A mantissa of five digits or more reads worse than the fraction of the next unit (502.326 MHz, not 502326 kHz).
    if (mantissa >= 1 && mantissa < 1e4 && (bestGe1 === null || parts.mantissa.length <= bestGe1.mantissa.length)) {
      bestGe1 = parts; // `<=` sends a tie to the larger unit, the table's order
    }
    if (best === null || parts.mantissa.length <= best.mantissa.length) {
      best = parts;
    }
  }
  const chosen = bestGe1 ?? best;
  return chosen ?? { mantissa: numberText(significant(value, digits)), unit };
}

/**
 * Shows a value of any other numeric field as {@link formatQuantity} does — the prefix that keeps the mantissa in
 * 1..999 — but with the mantissa and the unit split for the chip grid's columns.
 *
 * @param value the value in the parameter's unit
 * @param unit the parameter's unit
 * @param digits the significant digits after the prefix choice
 *
 * @return the mantissa and the unit as separate texts
 */
export function formatParts(value: number, unit: string, digits = fieldDigits(value)): ValueParts {
  const text = formatQuantity(value, unit, digits);
  const split = text.lastIndexOf(" ");
  if (split > 0) {
    // The scaled unit sits after the space (`300 mV`, `1 kHz`, `1.5005 k` for an empty unit).
    return { mantissa: numberText(text.slice(0, split)), unit: text.slice(split + 1) };
  }
  return { mantissa: numberText(text), unit };
}

/** A value as a number field shows it: SI form for `Hz` and `s`, else the display prefix rule. */
export function fieldParts(value: number, unit: string, digits = fieldDigits(value)): ValueParts {
  return unit === "Hz" || unit === "s" ? formatSI(value, unit, digits) : formatParts(value, unit, digits);
}

/** Whether a field shows two values as the same text, so that telling one was turned into the other says nothing. */
export function readAlike(a: number, b: number, unit: string, digits = fieldDigits(a)): boolean {
  const [left, right] = [fieldParts(a, unit, digits), fieldParts(b, unit, digits)];
  return left.mantissa === right.mantissa && left.unit === right.unit;
}

/**
 * The text of a write outcome beside its field: what the device made of a `coerced` value, and which limit it met, or
 * why it refused one.
 *
 * @param outcome the outcome name, `coerced` or `rejected`
 * @param value the result's value as read back
 * @param message the plugin's message
 * @param unit the parameter's unit
 * @param ranges the parameter's ranges
 *
 * @return the text to show
 */
export function outcomeText(outcome: string, value: unknown, message: string, unit: string, ranges: { min?: number; max?: number }[] = []): string {
  if (outcome !== "coerced") {
    return message === "" ? "not accepted" : `not accepted: ${message}`;
  }
  if (typeof value !== "number") {
    return message === "" ? "adjusted" : `adjusted: ${message}`;
  }
  const parts = fieldParts(value, unit);
  const text = parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
  const lowest = Math.min(...ranges.map((range) => range.min ?? -Infinity));
  const highest = Math.max(...ranges.map((range) => range.max ?? Infinity));
  if (ranges.length > 0 && (value === lowest || value === highest)) {
    return `limited to ${text} (${value === highest ? "maximum" : "minimum"})`;
  }
  return `adjusted to ${text}`;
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