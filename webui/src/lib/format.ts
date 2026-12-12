/** The message of a caught reason, for display. */
export function errorMessage(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/**
 * The SI prefixes of doc/webui.md#screens as a lookup for input; in a field whose unit is `Hz` `m` and `M` both mean
 * mega, in any other unit `m` is milli (the caller applies that rule).
 */
const input_prefixes: Record<string, number> = {
  p: 1e-12,
  n: 1e-9,
  u: 1e-6,
  "µ": 1e-6, // U+00B5, and U+03BC below: both spell micro
  "μ": 1e-6,
  m: 1e-3,
  k: 1e3,
  M: 1e6,
  G: 1e9,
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
 * The significant digits a read-only display shows, after the SI prefix choice (doc/webui.md#screens): the settings line
 * and the read-only value fields round to 4, an editable field keeps the exact value.
 */
export const display_digits = 4;

/** The number part of a quantity: a sign, digits, at most one point and an optional exponent. */
const quantity_number = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?/;

/**
 * Parses the text of a number field into the value it stands for (doc/webui.md#screens): a number, optional spaces,
 * an optional SI prefix `p n u µ m k M G T`, and an optional unit equal to the parameter's unit, case-insensitive. In
 * a field whose unit is `Hz`, `m` and `M` both mean mega; in any other unit `m` is milli. A unit with `dB` in it takes
 * no prefix.
 *
 * @param text the text of the field
 * @param unit the parameter's unit
 *
 * @return the number, or null when the text is no quantity of this unit
 */
export function parseQuantity(text: string, unit: string): number | null {
  const trimmed = text.trim();
  const match = quantity_number.exec(trimmed);
  if (match === null) {
    return null;
  }
  const value = Number(match[0]);
  let rest = trimmed.slice(match[0].length).trim();
  const lower = unit.toLowerCase();
  let factor = 1;
  if (rest !== "" && rest[0] in input_prefixes) {
    if (lower.includes("db")) {
      return null; // a unit with dB in it takes no prefix
    }
    const symbol = rest[0];
    factor = symbol === "m" && lower === "hz" ? 1e6 : input_prefixes[symbol];
    rest = rest.slice(1).trim();
  }
  if (rest !== "" && rest.toLowerCase() !== lower) {
    return null; // the unit text has to be the parameter's unit, case-insensitive
  }
  // Rounded to 15 digits so that 2.01k is 2010, not 2009.9999999999998.
  const result = Number((value * factor).toPrecision(15));
  return Number.isFinite(result) ? result : null;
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
 * Shows a number the way doc/webui.md#screens does: a `dB` unit, an integer of an empty unit and 0 stay plain; every
 * other number takes the prefix chosen so 1 ≤ |mantissa| < 1000, then the unit (the prefix symbol in front of it).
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

/**
 * One device value as doc/protocol.md#json-encoding-of-model-types encodes it, for the plain list.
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