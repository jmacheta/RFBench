import { describe, expect, it } from "vitest";
import { readAlike, commaNumber, display_digits, field_digits, fieldParts, formatValue, formatParts, formatQuantity, formatReadonly, formatSI, outcomeText, parseQuantity } from "./format";

// The prefix rules and the display examples of the UI.

/** The value a parsed quantity stands for; the test fails when the text is no quantity of the unit. */
function parsed(text: string, unit: string): number {
  const result = parseQuantity(text, unit);
  expect(result.ok, `"${text}" should parse`).toBe(true);
  return result.ok ? result.value : Number.NaN;
}

/** The reason parseQuantity refuses a text; the test fails when the text parses. */
function refused(text: string, unit: string): string {
  const result = parseQuantity(text, unit);
  expect(result.ok, `"${text}" should be refused`).toBe(false);
  return result.ok ? "" : result.reason;
}

describe("parseQuantity", () => {
  it("parses every display example", () => {
    expect(parsed("100M", "Hz")).toBe(100e6);
    expect(parsed("100 MHz", "Hz")).toBe(100e6);
    expect(parsed("100mhz", "Hz")).toBe(100e6);
    expect(parsed("2.4G", "Hz")).toBe(2.4e9);
    expect(parsed("1.5k", "Hz")).toBe(1500);
    expect(parsed("433.92 M", "Hz")).toBe(433.92e6);
    expect(parsed("-30", "dBm")).toBe(-30);
  });

  it("takes the prefixes case-insensitively where that is unambiguous", () => {
    // 1g, 1G, 1 GHz and 1ghz all give 1e9 in a Hz field.
    expect(parsed("1g", "Hz")).toBe(1e9);
    expect(parsed("1G", "Hz")).toBe(1e9);
    expect(parsed("1 GHz", "Hz")).toBe(1e9);
    expect(parsed("1ghz", "Hz")).toBe(1e9);
    expect(parsed("1k", "Hz")).toBe(1e3);
    expect(parsed("1K", "Hz")).toBe(1e3);
    expect(parsed("1t", "s")).toBe(1e12);
    expect(parsed("1T", "s")).toBe(1e12);
  });

  it("reads m as mega in a Hz unit and as milli in any other", () => {
    expect(parsed("5m", "Hz")).toBe(5e6);
    expect(parsed("5M", "Hz")).toBe(5e6);
    expect(parsed("5m", "s")).toBe(0.005);
    expect(parsed("5M", "s")).toBe(5e6);
    expect(parsed("200 ms", "s")).toBe(0.2);
  });

  it("takes the unit case-insensitively and with or without it", () => {
    expect(parsed("100 MHZ", "Hz")).toBe(100e6);
    expect(parsed("-30 DBM", "dBm")).toBe(-30);
    expect(parsed("450", "")).toBe(450);
    expect(parsed("1.5k", "")).toBe(1500);
    expect(parsed("  100   MHz  ", "Hz")).toBe(100e6);
  });

  it("parses micro as u or as the micro sign", () => {
    expect(parsed("5us", "s")).toBeCloseTo(5e-6, 15);
    expect(parsed("5µs", "s")).toBeCloseTo(5e-6, 15);
  });

  it("re-commits the minus sign the UI renders", () => {
    // commaNumber and formatSI render a minus as U+2212, so a box's own rendered value parses back.
    expect(parsed("−30", "dBm")).toBe(-30);
    expect(parsed("−1,5 ns", "s")).toBeCloseTo(-1.5e-9, 20);
  });

  it("refuses text that is no quantity with its reason", () => {
    expect(refused("", "Hz")).toBe("not a number");
    expect(refused("abc", "Hz")).toBe("not a number");
    expect(refused("M", "Hz")).toBe("not a number");
    expect(refused("100 X", "Hz")).toBe("unknown unit `X`");
    expect(refused("100 MHz", "s")).toBe("unknown unit `Hz`");
  });

  it("takes an exponent and scales without float noise", () => {
    expect(parsed("1e6", "Hz")).toBe(1e6);
    expect(parsed("1.5e3 k", "Hz")).toBe(1.5e6);
    expect(parsed("2.01k", "")).toBe(2010);
    expect(parsed("100 µs", "s")).toBe(1e-4);
  });

  it("marks a prefix on a dB unit invalid", () => {
    expect(refused("1k dBm", "dBm")).toBe("unknown unit `k dBm`");
    expect(refused("-30m", "dBm")).toBe("unknown unit `m`");
    expect(refused("1.5k", "dB")).toBe("unknown unit `k`");
  });
});

describe("formatQuantity", () => {
  it("shows every display example", () => {
    expect(formatQuantity(100e6, "Hz")).toBe("100 MHz");
    expect(formatQuantity(433.92e6, "Hz")).toBe("433.92 MHz");
    expect(formatQuantity(2.4e9, "Hz")).toBe("2.4 GHz");
    expect(formatQuantity(999, "Hz")).toBe("999 Hz");
    expect(formatQuantity(999.9999999, "Hz")).toBe("1 kHz");
    expect(formatQuantity(-999999999.9, "Hz")).toBe("-1 GHz");
    expect(formatQuantity(0.9999999999e-3, "s")).toBe("1 ms");
    expect(formatQuantity(0.2, "s")).toBe("200 ms");
    expect(formatQuantity(-30, "dBm")).toBe("-30 dBm");
    expect(formatQuantity(450, "")).toBe("450");
  });

  it("scales to the prefix that keeps the mantissa in 1 to 999", () => {
    expect(formatQuantity(1000, "Hz")).toBe("1 kHz");
    expect(formatQuantity(30000, "Hz")).toBe("30 kHz");
    expect(formatQuantity(88e6, "Hz")).toBe("88 MHz");
    expect(formatQuantity(1e12, "Hz")).toBe("1 THz");
    expect(formatQuantity(0.0002, "s")).toBe("200 µs");
    expect(formatQuantity(-0.2, "s")).toBe("-200 ms");
  });

  it("keeps dB units, empty-unit integers and 0 plain", () => {
    expect(formatQuantity(-130, "dB")).toBe("-130 dB");
    expect(formatQuantity(10001, "")).toBe("10001");
    expect(formatQuantity(0, "Hz")).toBe("0 Hz");
    expect(formatQuantity(0, "")).toBe("0");
    expect(formatQuantity(1.065, "")).toBe("1.065");
  });

  it("shows up to nine significant digits and drops trailing zeros", () => {
    expect(formatQuantity(123456789, "Hz")).toBe("123.456789 MHz");
    expect(formatQuantity(100.0, "Hz")).toBe("100 Hz");
    expect(formatQuantity(0.1 + 0.2, "V")).toBe("300 mV"); // the prefix rule keeps the mantissa in 1..999
    expect(formatQuantity(1500.5, "")).toBe("1.5005 k");
  });

  it("shows at most four significant digits when a read-only display asks for them", () => {
    expect(formatQuantity(9863.28125, "Hz", display_digits)).toBe("9.863 kHz");
    expect(formatQuantity(100e6, "Hz", display_digits)).toBe("100 MHz");
    expect(formatQuantity(2.5e6, "S/s", display_digits)).toBe("2.5 MS/s");
    expect(formatQuantity(123456789, "Hz", display_digits)).toBe("123.5 MHz");
    expect(formatQuantity(9863.28125, "Hz")).toBe("9.86328125 kHz"); // the default form keeps nine digits
  });

  it("shows at most six significant digits for the field's own text", () => {
    expect(formatQuantity(12347.4121, "Hz", field_digits)).toBe("12.3474 kHz");
    expect(formatQuantity(123456789, "Hz", field_digits)).toBe("123.457 MHz");
    expect(formatQuantity(9863.28125, "Hz", field_digits)).toBe("9.86328 kHz");
  });

  it("formats a read-only value: a number in the SI form, anything else as JSON", () => {
    expect(formatReadonly(9863.28125, "Hz")).toBe("9.863 kHz");
    expect(formatReadonly("LNAW", "")).toBe("LNAW");
    expect(formatReadonly(null, "Hz")).toBe("—");
  });
});

describe("the SI input rule", () => {
  it("parses a decimal comma and the prefix examples", () => {
    expect(parsed("1,1g", "Hz")).toBe(1.1e9);
    expect(parsed("868,5M", "Hz")).toBe(868.5e6);
    expect(parsed("450MHz", "Hz")).toBe(450e6);
    expect(parsed("450 M", "Hz")).toBe(450e6);
    expect(parsed("0,12", "s")).toBe(0.12);
    expect(parsed("120ms", "s")).toBe(0.12);
    expect(parsed("23.31", "s")).toBe(23.31);
  });

  it("keeps the old value on text that is no quantity: the parser refuses and the value stays", () => {
    // An invalid input sends nothing, so the field keeps showing the value it had.
    expect(refused("1,1x", "Hz")).toBe("unknown unit `x`");
    expect(refused("", "s")).toBe("not a number");
    expect(parsed("100M", "Hz")).toBe(100e6); // the value of the field itself never changes in the parser
  });

  it("shows an Hz value in the unit with the shortest exact representation", () => {
    expect(formatSI(868, "Hz")).toEqual({ mantissa: "868", unit: "Hz" });
    expect(formatSI(8680, "Hz")).toEqual({ mantissa: "8,68", unit: "kHz" }); // the tie goes to the larger unit
    expect(formatSI(450e6, "Hz")).toEqual({ mantissa: "450", unit: "MHz" });
    expect(formatSI(1101e6, "Hz")).toEqual({ mantissa: "1101", unit: "MHz" });
    expect(formatSI(1100e6, "Hz")).toEqual({ mantissa: "1,1", unit: "GHz" });
    expect(formatSI(868.5e6, "Hz")).toEqual({ mantissa: "868,5", unit: "MHz" });
    expect(formatSI(100e3, "Hz")).toEqual({ mantissa: "100", unit: "kHz" });
    expect(formatSI(0, "Hz")).toEqual({ mantissa: "0", unit: "Hz" });
  });

  it("shows a long mantissa as a fraction of the next unit", () => {
    expect(formatSI(502_326_000, "Hz")).toEqual({ mantissa: "502,326", unit: "MHz" });
    expect(formatSI(9999e3, "Hz")).toEqual({ mantissa: "9999", unit: "kHz" });
  });

  it("tells values apart only as far as a field shows them", () => {
    expect(readAlike(500e6, 500e6 - 0.3, "Hz")).toBe(true);
    expect(readAlike(500e6, 500e6 + 1e3, "Hz")).toBe(false);
    expect(readAlike(-20, -20.0000000001, "dBm")).toBe(true);
    expect(readAlike(-20, -20.5, "dBm")).toBe(false);
  });

  it("shows a time value the same way", () => {
    expect(formatSI(0.12, "s")).toEqual({ mantissa: "120", unit: "ms" });
    expect(formatSI(23.31, "s")).toEqual({ mantissa: "23,31", unit: "s" });
    expect(formatSI(0.01, "s")).toEqual({ mantissa: "10", unit: "ms" });
    expect(formatSI(1e-9, "s")).toEqual({ mantissa: "1", unit: "ns" });
  });

  it("splits the other units into a mantissa and the scaled unit", () => {
    expect(formatParts(-20, "dBm")).toEqual({ mantissa: "−20", unit: "dBm" });
    expect(formatParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(formatParts(50, "%")).toEqual({ mantissa: "50", unit: "%" });
    expect(formatParts(450, "")).toEqual({ mantissa: "450", unit: "" });
    expect(formatParts(9863.28125, "Hz", display_digits)).toEqual({ mantissa: "9,863", unit: "kHz" });
  });

  it("writes the decimal comma and the minus sign of the readouts", () => {
    expect(commaNumber(-24.04)).toBe("−24,04");
    expect(commaNumber("23.31")).toBe("23,31");
  });
});

describe("outcomeText", () => {
  it("shows the applied value of a coerced outcome in the settings line's form", () => {
    expect(outcomeText("coerced", 12350, "", "Hz")).toBe("coerced to 12,35 kHz");
    expect(outcomeText("coerced", 3000, "", "Hz")).toBe("coerced to 3 kHz");
    expect(outcomeText("coerced", -30, "a message", "dBm")).toBe("coerced to −30 dBm");
  });

  it("falls back to the message when a coerced result carries no number", () => {
    expect(outcomeText("coerced", null, "the window collapsed", "Hz")).toBe("coerced: the window collapsed");
    expect(outcomeText("coerced", null, "", "Hz")).toBe("coerced");
  });

  it("shows the plugin's message for a rejected outcome", () => {
    expect(outcomeText("rejected", null, "outside 0-31 dB", "dB")).toBe("rejected: outside 0-31 dB");
    expect(outcomeText("rejected", null, "", "dB")).toBe("rejected");
  });
});
describe("a bare number takes the shown unit", () => {
  it("is in the box's unit, and an explicit unit or prefix wins", () => {
    expect(parseQuantity("110", "Hz", "MHz")).toEqual({ ok: true, value: 110e6 });
    expect(parseQuantity("1,5", "s", "ms")).toEqual({ ok: true, value: 1.5e-3 });
    expect(parseQuantity("1.5", "V", "mV")).toEqual({ ok: true, value: 1.5e-3 });
    expect(parseQuantity("110 Hz", "Hz", "MHz")).toEqual({ ok: true, value: 110 });
    expect(parseQuantity("2k", "Hz", "MHz")).toEqual({ ok: true, value: 2000 });
    expect(parseQuantity("5m", "m")).toEqual({ ok: true, value: 5 });
  });
});

describe("the edges of parsing and showing", () => {
  const value = (text: string, unit: string, shown?: string) => parseQuantity(text, unit, shown);
  it("reads a unit after a prefix and space, and refuses what is no number at all", () => {
    expect(value("2 k Hz", "Hz")).toEqual({ ok: true, value: 2000 });
    expect(value("1e999", "V")).toEqual({ ok: false, reason: "not a number" });
    expect(value("5 kx", "Hz")).toEqual({ ok: false, reason: "unknown unit `x`" });
  });
  it("drops trailing zeros and shows infinity and zero plainly", () => {
    expect(formatQuantity(1.5, "V")).toBe("1.5 V");
    expect(formatQuantity(100, "V", 2)).toBe("100 V");
    expect(formatQuantity(0, "V")).toBe("0 V");
    expect(formatQuantity(Infinity, "Hz")).toBe("Infinity Hz");
    expect(formatQuantity(2500, "DBm")).toBe("2500 DBm");
    expect(formatQuantity(2.5e15, "Hz")).toBe("2500000000000000 Hz");
    expect(formatQuantity(1e-15, "s")).toBe("1e-15 s");
    expect(formatQuantity(1234, "")).toBe("1234");
    expect(formatQuantity(1234.5, "")).toBe("1.2345 k");
  });
  it("keeps a value no unit of a frequency holds exactly, and one past the largest", () => {
    expect(formatSI(Math.PI, "s")).toEqual({ mantissa: "3,14159", unit: "s" });
    expect(formatSI(2e-10, "s")).toEqual({ mantissa: "0,2", unit: "ns" });
    expect(formatSI(0.5, "Hz")).toEqual({ mantissa: "0,5", unit: "Hz" });
    expect(formatSI(2e16, "Hz").unit).toBe("THz");
    expect(formatSI(10000, "Hz")).toEqual({ mantissa: "10", unit: "kHz" });
    expect(formatSI(1, "s")).toEqual({ mantissa: "1", unit: "s" });
    expect(formatSI(-5, "Hz")).toEqual({ mantissa: "−5", unit: "Hz" });
  });
  it("splits other units into mantissa and prefixed unit", () => {
    expect(formatParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(formatParts(7, "")).toEqual({ mantissa: "7", unit: "" });
    expect(fieldParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(fieldParts(1500, "Hz")).toEqual({ mantissa: "1,5", unit: "kHz" });
    expect(fieldParts(1500, "s")).toEqual({ mantissa: "1500", unit: "s" });
    expect(readAlike(1.0000001, 1.0000002, "V")).toBe(true);
    expect(readAlike(1, 1000, "Hz")).toBe(false);
  });
  it("tells a coerced number in the device's unit and every value as text", () => {
    expect(outcomeText("coerced", "auto", "", "Hz")).toBe("coerced");
    expect(outcomeText("rejected", 5, "no", "Hz")).toBe("rejected: no");
    expect([null, undefined, true, false, 2, "a", [1]].map(formatValue)).toEqual(["—", "—", "true", "false", "2", "a", "[1]"]);
  });
});
