export function errorMessage(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** Local `12:03:44`; "" without a valid time. */
export function clockText(time: string | number): string {
  const date = new Date(time);
  return Number.isNaN(date.getTime()) ? "" : date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

export function csvCell(text: string): string {
  return /[",\r\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
}

/** `M3` after `M1` and `M2`: one above the highest number behind a one-letter prefix. */
export const nextId = (prefix: string, items: { id: string }[]): string => `${prefix}${Math.max(0, ...items.map((item) => Number.parseInt(item.id.slice(1), 10)).filter(Number.isFinite)) + 1}`;

/** A part of a file name. */
export function safePart(text: string): string {
  return text.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+/, "").replace(/_+$/, "");
}

/** `m` is milli here; in a field in Hz the caller reads it as mega. */
const input_prefixes: Record<string, number> = {
  a: 1e-18,
  f: 1e-15,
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
  { symbol: "f", factor: 1e-15 },
  { symbol: "a", factor: 1e-18 }, // −150 dBm is 1 aW
];

export const display_digits = 4;

/** 6, and never fewer than the integer part has, so 2.412345678 GHz keeps its hertz. */
function fieldDigits(value: number): number {
  const magnitude = Math.abs(value);
  return Math.min(15, Math.max(6, magnitude >= 1 ? Math.floor(Math.log10(magnitude)) + 1 : 0));
}

const quantity_number = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?/;

export type QuantityResult = { ok: true; value: number } | { ok: false; reason: string };

/** A decimal comma and U+2212, which `numberText` writes, read as `Number` wants them. */
export const plainNumber = (text: string): string => text.trim().replaceAll(",", ".").replaceAll("−", "-");

/** A decimal comma or point, an SI prefix and the parameter's own unit are accepted. */
export function parseQuantity(text: string, unit: string, shown = unit): QuantityResult {
  const trimmed = plainNumber(text);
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
    return { ok: false, reason: `unknown unit \`${rest}\`` };
  }
  // 15 digits, so that 2.01k is 2010, not 2009.9999999999998.
  const result = Number((value * factor).toPrecision(15));
  return Number.isFinite(result) ? { ok: true, value: result } : { ok: false, reason: "not a number" };
}

export const isQuantityText = (text: string): boolean => quantity_number.test(plainNumber(text));

/** The second significant digit moves by one (100 to 110, 2.4 to 2.5); what stands after the number stays. */
export function stepText(text: string, up: boolean, coarse: boolean, fixed = 0): string | null {
  const plain = plainNumber(text);
  const match = quantity_number.exec(plain);
  if (match === null) {
    return null;
  }
  const value = Number(match[0]);
  const step = (fixed > 0 ? fixed : value === 0 ? 1 : 10 ** (Math.floor(Math.log10(Math.abs(value))) - 1)) * (coarse ? 10 : 1);
  return numberText(Number((value + (up ? step : -step)).toPrecision(12))) + plain.slice(match[0].length);
}

function significant(value: number, digits = 9): string {
  if (!Number.isFinite(value) || value === 0) {
    return String(value);
  }
  return String(Number(value.toPrecision(digits)));
}

export function formatQuantity(value: number, unit: string, digits = fieldDigits(value)): string {
  return numberText(plainQuantity(value, unit, digits));
}

/** Every other unit is shown as it is: 0.5 °, not 500 m°. */
export const prefixed_unit = /^(Hz|s|m|V|W|A|B|Ω|H|F|S|FS|S\/s|B\/s|Hz\/s)$/;

function plainQuantity(value: number, unit: string, digits: number): string {
  const suffix = unit === "" ? "" : ` ${unit}`;
  if (!Number.isFinite(value) || value === 0 || !prefixed_unit.test(unit)) {
    return significant(value, digits) + suffix;
  }
  // The prefix follows the rounded value, so 999.9999999 Hz shows as 1 kHz.
  const magnitude = Math.abs(Number(value.toPrecision(digits)));
  for (const prefix of display_prefixes) {
    if (magnitude < prefix.factor) {
      continue;
    }
    if (magnitude / prefix.factor >= 1000) {
      break;
    }
    const mantissa = significant(value / prefix.factor, digits);
    return `${mantissa} ${prefix.symbol}${unit}`;
  }
  return significant(value, digits) + suffix;
}

export function formatReadonly(value: unknown, unit: string): string {
  return typeof value === "number" ? formatQuantity(value, unit, display_digits) : formatValue(value);
}

export interface ValueParts {
  mantissa: string;
  unit: string;
}

/** U+2212 for a leading minus sign; what rounded to zero has none. */
export function numberText(value: number | string): string {
  return String(value).replace(/^-(?=0(\.0*)?(?![\d.]))/, "").replace(/^-/, "−");
}

/** dBm, dB, dBc/Hz: every other unit of a level is linear. */
export const isLog = (unit: string): boolean => /^dB/i.test(unit);

/** `digits` significant ones, zeros kept: a value that changes with every sweep keeps its width. */
export function fixedParts(value: number, unit: string, digits: number): ValueParts {
  const parts = formatParts(value, unit, digits);
  if (!Number.isFinite(value) || value === 0) {
    return parts;
  }
  const factor = display_prefixes.find((prefix) => prefix.symbol + unit === parts.unit)?.factor ?? 1;
  const mantissa = Number((value / factor).toPrecision(digits));
  const decimals = Math.max(0, digits - 1 - Math.floor(Math.log10(Math.abs(mantissa))));
  // below the smallest prefix the zeros would fill the column
  return { mantissa: numberText(decimals > 9 ? mantissa.toExponential(digits - 1) : mantissa.toFixed(decimals)), unit: parts.unit };
}

export const joined = (parts: ValueParts): string => (parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`);

/** A level as every view writes it: 1 decimal of dBm, 2 of a ratio in dB, a linear one with its prefix. */
export function levelParts(value: number, unit: string): ValueParts {
  if (isLog(unit) && Number.isFinite(value)) {
    return { mantissa: numberText(value.toFixed(/^dB(\/|$)/i.test(unit) ? 2 : 1)), unit };
  }
  return fixedParts(value, unit, display_digits);
}

export const levelText = (value: number, unit: string): string => joined(levelParts(value, unit));

/** For a column headed by `unit`: the number alone, unless it took a prefix. */
export function levelCell(value: number, unit: string): string {
  const parts = levelParts(value, unit);
  return parts.unit === unit ? parts.mantissa : joined(parts);
}

/** 20 kHz resolves to 10 kHz, which is 4. */
const decade = (step: number): number => Math.floor(Math.log10(step) + 1e-9);

/** Always as many decimals as the spacing carries, so a moving marker does not change its width. */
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

export function readoutText(value: number, unit: string, step: number): string {
  const parts = readoutParts(value, unit, step);
  return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
}

/** Unchanged when the resolution is 0 or less. */
export function roundTo(value: number, step: number): number {
  if (!(step > 0) || !Number.isFinite(value)) {
    return value;
  }
  const exponent = decade(step);
  // A power of ten below 1 is no exact number: dividing by its reciprocal keeps the decimal.
  const rounded = exponent >= 0 ? Math.round(value / 10 ** exponent) * 10 ** exponent : Math.round(value * 10 ** -exponent) / 10 ** -exponent;
  return Number(rounded.toPrecision(15));
}

/** 4 digits, or as many as tell a thousandth of the span apart. */
export function windowText(value: number, unit: string, span: number): string {
  const factor = si_hz.find((entry) => entry.unit === unit)?.factor ?? 1; // a scaled axis: 0.00015 GHz reads 150 kHz
  return formatQuantity(roundTo(value * factor, (Math.min(span, Math.abs(value)) * factor) / 1000), factor === 1 ? unit : "Hz", 15);
}

/** 0 when it has fewer than two */
export function pointSpacing(xs: ArrayLike<number>): number {
  return xs.length < 2 ? 0 : Math.abs(xs[xs.length - 1] - xs[0]) / (xs.length - 1);
}

// largest last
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

/** The unit with the shortest exact text, the larger one on a tie: 868 Hz, 8.68 kHz, 1.1 GHz, 120 ms. */
export function formatSI(exact: number, unit: string, digits = fieldDigits(exact)): ValueParts {
  if (unit !== "Hz" && unit !== "s") {
    return formatParts(exact, unit, digits);
  }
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
    // Five digits or more read worse than the fraction of the next unit: 502.326 MHz, not 502326 kHz.
    if (Math.abs(mantissa) >= 1 && Math.abs(mantissa) < 1e4 && (bestGe1 === null || parts.mantissa.length <= bestGe1.mantissa.length)) {
      bestGe1 = parts; // `<=` sends a tie to the larger unit
    }
    if (best === null || parts.mantissa.length <= best.mantissa.length) {
      best = parts;
    }
  }
  const chosen = bestGe1 ?? best;
  return chosen ?? { mantissa: numberText(significant(value, digits)), unit };
}

export function formatParts(value: number, unit: string, digits = fieldDigits(value)): ValueParts {
  const text = formatQuantity(value, unit, digits);
  const split = text.lastIndexOf(" ");
  if (split > 0) {
    return { mantissa: numberText(text.slice(0, split)), unit: text.slice(split + 1) };
  }
  return { mantissa: numberText(text), unit };
}

export function fieldParts(value: number, unit: string, digits = fieldDigits(value)): ValueParts {
  return formatSI(value, unit, digits);
}

export function readAlike(a: number, b: number, unit: string, digits = fieldDigits(a)): boolean {
  const [left, right] = [fieldParts(a, unit, digits), fieldParts(b, unit, digits)];
  return left.mantissa === right.mantissa && left.unit === right.unit;
}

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

/** Of a field that may stay empty: the fallback for an empty one only; an unreadable text is null without it. */
export function optionalQuantity(text: string, unit: string, fallback: number | null = null): number | null {
  if (text.trim() === "") {
    return fallback;
  }
  const parsed = parseQuantity(text, unit);
  return parsed.ok ? parsed.value : null;
}

/** Gives a field's number to `apply`, its own unit beside it or not; "" or why it takes nothing. */
export function commitNumber(input: { value: string }, label: string, unit: string, apply: (value: number) => void): string {
  const parsed = parseQuantity(input.value, unit);
  if (!parsed.ok) {
    return `${label}: ${parsed.reason}`;
  }
  apply(parsed.value);
  return "";
}
