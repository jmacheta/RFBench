import { readdirSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { s_formats } from "./measure";
import { commitNumber, display_digits, prefixed_unit, fieldParts, formatParts, formatQuantity, formatReadonly, formatSI, formatValue, isQuantityText, levelText, numberText, outcomeText, optionalQuantity, parseQuantity, pointSpacing, readAlike, readoutText, roundTo, stepText, windowText } from "./format";

/** Fails the test when the text is no quantity of the unit. */
function parsed(text: string, unit: string): number {
  const result = parseQuantity(text, unit);
  expect(result.ok, `"${text}" should parse`).toBe(true);
  return result.ok ? result.value : Number.NaN;
}

/** Fails the test when the text parses. */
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
    // A rendered minus is U+2212, and a box's own value must parse back.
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
    expect(formatQuantity(-999999999.9, "Hz")).toBe("−1 GHz");
    expect(formatQuantity(0.9999999999e-3, "s")).toBe("1 ms");
    expect(formatQuantity(0.2, "s")).toBe("200 ms");
    expect(formatQuantity(-30, "dBm")).toBe("−30 dBm");
    expect(formatQuantity(450, "")).toBe("450");
  });

  it("scales to the prefix that keeps the mantissa in 1 to 999", () => {
    expect(formatQuantity(1000, "Hz")).toBe("1 kHz");
    expect(formatQuantity(30000, "Hz")).toBe("30 kHz");
    expect(formatQuantity(88e6, "Hz")).toBe("88 MHz");
    expect(formatQuantity(1e12, "Hz")).toBe("1 THz");
    expect(formatQuantity(0.0002, "s")).toBe("200 µs");
    expect(formatQuantity(-0.2, "s")).toBe("−200 ms");
  });

  it("keeps dB units, empty-unit integers and 0 plain", () => {
    expect(formatQuantity(-130, "dB")).toBe("−130 dB");
    expect(formatQuantity(10001, "")).toBe("10001");
    expect(formatQuantity(0, "Hz")).toBe("0 Hz");
    expect(formatQuantity(0, "")).toBe("0");
    expect(formatQuantity(1.065, "")).toBe("1.065");
  });

  it("keeps every whole hertz, six digits otherwise, and drops trailing zeros", () => {
    expect(formatQuantity(123456789, "Hz")).toBe("123.456789 MHz");
    expect(formatQuantity(100.0, "Hz")).toBe("100 Hz");
    expect(formatQuantity(0.1 + 0.2, "V")).toBe("300 mV"); // the prefix rule keeps the mantissa in 1..999
    expect(formatQuantity(1500.5, "")).toBe("1500.5");
  });

  it("shows at most four significant digits when a read-only display asks for them", () => {
    expect(formatQuantity(9863.28125, "Hz", display_digits)).toBe("9.863 kHz");
    expect(formatQuantity(100e6, "Hz", display_digits)).toBe("100 MHz");
    expect(formatQuantity(2.5e6, "S/s", display_digits)).toBe("2.5 MS/s");
    expect(formatQuantity(123456789, "Hz", display_digits)).toBe("123.5 MHz");
    expect(formatQuantity(9863.28125, "Hz")).toBe("9.86328 kHz");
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
    expect(refused("1,1x", "Hz")).toBe("unknown unit `x`");
    expect(refused("", "s")).toBe("not a number");
    expect(parsed("100M", "Hz")).toBe(100e6);
  });

  it("shows an Hz value in the unit with the shortest exact representation", () => {
    expect(formatSI(868, "Hz")).toEqual({ mantissa: "868", unit: "Hz" });
    expect(formatSI(8680, "Hz")).toEqual({ mantissa: "8.68", unit: "kHz" }); // the tie goes to the larger unit
    expect(formatSI(450e6, "Hz")).toEqual({ mantissa: "450", unit: "MHz" });
    expect(formatSI(1101e6, "Hz")).toEqual({ mantissa: "1101", unit: "MHz" });
    expect(formatSI(1100e6, "Hz")).toEqual({ mantissa: "1.1", unit: "GHz" });
    expect(formatSI(868.5e6, "Hz")).toEqual({ mantissa: "868.5", unit: "MHz" });
    expect(formatSI(100e3, "Hz")).toEqual({ mantissa: "100", unit: "kHz" });
    expect(formatSI(0, "Hz")).toEqual({ mantissa: "0", unit: "Hz" });
  });

  it("shows a long mantissa as a fraction of the next unit", () => {
    expect(formatSI(502_326_000, "Hz")).toEqual({ mantissa: "502.326", unit: "MHz" });
    expect(formatSI(9999e3, "Hz")).toEqual({ mantissa: "9999", unit: "kHz" });
  });

  it("tells values apart only as far as a field shows them", () => {
    expect(readAlike(500e6, 500e6 - 0.3, "Hz")).toBe(true);
    expect(readAlike(500e6, 500e6 + 1, "Hz")).toBe(false);
    expect(readAlike(-20, -20.0000000001, "dBm")).toBe(true);
    expect(readAlike(-20, -20.5, "dBm")).toBe(false);
  });

  it("shows a time value the same way", () => {
    expect(formatSI(0.12, "s")).toEqual({ mantissa: "120", unit: "ms" });
    expect(formatSI(23.31, "s")).toEqual({ mantissa: "23.31", unit: "s" });
    expect(formatSI(0.01, "s")).toEqual({ mantissa: "10", unit: "ms" });
    expect(formatSI(1e-9, "s")).toEqual({ mantissa: "1", unit: "ns" });
  });

  it("splits the other units into a mantissa and the scaled unit", () => {
    expect(formatParts(-20, "dBm")).toEqual({ mantissa: "−20", unit: "dBm" });
    expect(formatParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(formatParts(50, "%")).toEqual({ mantissa: "50", unit: "%" });
    expect(formatParts(450, "")).toEqual({ mantissa: "450", unit: "" });
    expect(formatParts(9863.28125, "Hz", display_digits)).toEqual({ mantissa: "9.863", unit: "kHz" });
  });

  it("writes the decimal point and the minus sign of the readouts", () => {
    expect(numberText(-24.04)).toBe("−24.04");
    expect(numberText("23.31")).toBe("23.31");
    for (const text of ["-0", "-0.0", "-0.00 dBc"]) {
      expect(numberText(text)).toBe(text.slice(1));
    }
    expect(numberText("-0.01")).toBe("−0.01");
    expect(numberText("-0.5e-3")).toBe("−0.5e-3");
    expect(levelText(-0.04, "dBc")).toBe("0.0 dBc");
  });
});

describe("outcomeText", () => {
  it("says what the device made of a value, and which limit it met", () => {
    const ranges = [{ min: 0, max: 6e9 }];
    expect(outcomeText("coerced", 12350, "", "Hz")).toBe("adjusted to 12.35 kHz");
    expect(outcomeText("coerced", 6e9, "", "Hz", ranges)).toBe("limited to 6 GHz (maximum)");
    expect(outcomeText("coerced", 0, "", "Hz", ranges)).toBe("limited to 0 Hz (minimum)");
    expect(outcomeText("coerced", 10001, "", "", [{ min: 11, max: 10001 }])).toBe("limited to 10001 (maximum)");
    expect(outcomeText("coerced", 3e9, "", "Hz", ranges)).toBe("adjusted to 3 GHz");
  });

  it("falls back to the message", () => {
    expect(outcomeText("coerced", null, "the window collapsed", "Hz")).toBe("adjusted: the window collapsed");
    expect(outcomeText("coerced", "auto", "", "Hz")).toBe("adjusted");
    expect(outcomeText("rejected", null, "outside 0-31 dB", "dB")).toBe("not accepted: outside 0-31 dB");
    expect(outcomeText("rejected", 5, "", "dB")).toBe("not accepted");
  });
});

describe("the read-outs", () => {
  it("carry the decimals of the point spacing, always as many", () => {
    expect(readoutText(100.678312e6, "Hz", 20e3)).toBe("100.68 MHz");
    expect(readoutText(100e6, "Hz", 20e3)).toBe("100.00 MHz");
    expect(readoutText(2.412345678e9, "Hz", 25)).toBe("2.41234568 GHz");
    expect(readoutText(999.996e6, "Hz", 20e3)).toBe("1.00000 GHz");
    expect(readoutText(-3260650, "Hz", 1e4)).toBe("−3.26 MHz");
    expect(readoutText(0.012, "s", 1e-4)).toBe("12.0 ms");
    expect(readoutText(0, "Hz", 1e4)).toBe("0 Hz");
    expect(readoutText(1234567, "Hz", 0)).toBe("1.234567 MHz");
    expect(readoutText(9e3, "Hz", 2e6)).toBe("9.0 kHz");
    expect([windowText(9e3, "Hz", 108e6), windowText(2.41234e9, "Hz", 10e3), windowText(0, "Hz", 1e6), windowText(0.00015, "GHz", 1)]).toEqual(["9 kHz", "2.41234 GHz", "0 Hz", "150 kHz"]);
  });
  it("round a level by its unit: a ratio to 0.01 dB, an absolute level to 0.1", () => {
    expect([levelText(-3.456, "dB"), levelText(-40.14, "dBm"), levelText(-80.06, "dBc/Hz"), levelText(1.514, "dB/m"), levelText(0.5, "V")]).toEqual(["−3.46 dB", "−40.1 dBm", "−80.1 dBc/Hz", "1.51 dB/m", "500.0 mV"]);
  });
  it("round to the decade of a step, without float noise", () => {
    expect([roundTo(0.123456, 0.002), roundTo(2412345678, 2000), roundTo(5, 0), pointSpacing([1, 2, 5]), pointSpacing([1])]).toEqual([0.123, 2412346000, 5, 2, 0]);
  });
});

describe("stepText", () => {
  it("moves the second digit, ten times as far when coarse, and keeps the unit", () => {
    expect(["100", "88", "2.4", "2.4 GHz", "0", "−20"].map((text) => stepText(text, true, false))).toEqual(["110", "89", "2.5", "2.5 GHz", "1", "−19"]);
    expect(stepText("88", false, true)).toBe("78");
    expect(stepText("-5", true, false, 1)).toBe("−4");
    expect(stepText("abc", true, false)).toBeNull();
    expect([isQuantityText("1,5 M"), isQuantityText("−3"), isQuantityText("abc"), isQuantityText("")]).toEqual([true, true, false, false]);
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
    expect(formatQuantity(1e-15, "s")).toBe("1 fs");
    expect(formatQuantity(3.574e-15, "W")).toBe("3.574 fW");
    expect(formatQuantity(1e-21, "W")).toBe("1e-21 W");
    expect(parseQuantity("2 fW", "W")).toMatchObject({ ok: true, value: 2e-15 });
    expect(formatQuantity(1234, "")).toBe("1234");
    expect(formatQuantity(1234.5, "")).toBe("1234.5");
  });
  it("keeps a value no unit of a frequency holds exactly, and one past the largest", () => {
    expect(formatSI(Math.PI, "s")).toEqual({ mantissa: "3.14159", unit: "s" });
    expect(formatSI(2e-10, "s")).toEqual({ mantissa: "0.2", unit: "ns" });
    expect(formatSI(0.5, "Hz")).toEqual({ mantissa: "0.5", unit: "Hz" });
    expect(formatSI(2e16, "Hz").unit).toBe("THz");
    expect(formatSI(10000, "Hz")).toEqual({ mantissa: "10", unit: "kHz" });
    expect(formatSI(1, "s")).toEqual({ mantissa: "1", unit: "s" });
    expect(formatSI(-5, "Hz")).toEqual({ mantissa: "−5", unit: "Hz" });
    expect(formatSI(-500e3, "Hz")).toEqual({ mantissa: "−500", unit: "kHz" });
    expect(formatSI(-200, "Hz")).toEqual({ mantissa: "−200", unit: "Hz" });
    expect(formatSI(-100e-9, "s")).toEqual({ mantissa: "−100", unit: "ns" });
  });
  it("splits other units into mantissa and prefixed unit", () => {
    expect(formatParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(formatParts(7, "")).toEqual({ mantissa: "7", unit: "" });
    expect(fieldParts(0.3, "V")).toEqual({ mantissa: "300", unit: "mV" });
    expect(fieldParts(1500, "Hz")).toEqual({ mantissa: "1.5", unit: "kHz" });
    expect(fieldParts(1500, "s")).toEqual({ mantissa: "1500", unit: "s" });
    expect(readAlike(1.0000001, 1.0000002, "V")).toBe(true);
    expect(readAlike(1, 1000, "Hz")).toBe(false);
  });
  it("shows every value as text", () => {
    expect([null, undefined, true, false, 2, "a", [1]].map(formatValue)).toEqual(["—", "—", "true", "false", "2", "a", "[1]"]);
  });
});

describe("a field that may stay empty", () => {
  it("takes the fallback only when empty, never for a text it cannot read", () => {
    expect(optionalQuantity("", "Hz", 5)).toBe(5);
    expect(optionalQuantity("  ", "Hz")).toBeNull();
    expect(optionalQuantity("900 MHz", "Hz", 5)).toBe(9e8);
    expect(optionalQuantity("900 MHzz", "Hz", 5)).toBeNull();
  });
});

describe("a number typed beside its unit", () => {
  it("takes the unit, and says why it takes nothing", () => {
    const taken: number[] = [];
    const commit = (value: string, unit: string): string => commitNumber({ value }, "Offset", unit, (number) => taken.push(number));
    expect([commit("-3 dB", "dB"), commit("20 %", "%"), commit("7", "")]).toEqual(["", "", ""]);
    expect(commit("-3 dBm", "dB")).toBe("Offset: unknown unit `dBm`");
    expect(commit("x", "")).toBe("Offset: not a number");
    expect(taken).toEqual([-3, 20, 7]);
  });
});

/** Shown as they are: ratios, angles, levels, and the field kinds of a method (x, level, hz, db, percent). */
const plain_units = ["", "%", "°", "°C", "dB", "dBc", "dBc/Hz", "dBFS", "dB/m", "dBm", "dBm/Hz", "dBµV", "MHz", "ppm", "rad", "x", "level", "hz", "db", "percent"];

describe("a unit that takes no SI prefix", () => {
  it("is shown as it is, and a bare number stays itself", () => {
    expect([formatQuantity(0.5, "°"), formatQuantity(-1500, "°"), formatQuantity(0.5, ""), formatQuantity(0.5, "%"), formatQuantity(0.5, "ns"), formatQuantity(1500, "ns")]).toEqual(["0.5 °", "−1500 °", "0.5", "0.5 %", "0.5 ns", "1500 ns"]);
    for (const { unit } of s_formats.filter((format) => !prefixed_unit.test(format.unit))) {
      expect(parseQuantity("0.7", unit, fieldParts(0.5, unit).unit), unit).toEqual({ ok: true, value: 0.7 });
    }
  });

  it("is every unit of the fixtures and of the S formats that the list of prefixed units does not have", () => {
    const fixtures = new URL("./fixtures/", import.meta.url);
    const found = readdirSync(fixtures).flatMap((file) => [...readFileSync(new URL(file, fixtures), "utf8").matchAll(/"(?:[xy]_)?unit": *"([^"]*)"/g)].map((match) => match[1]));
    const units = [...new Set([...found, ...s_formats.map((format) => format.unit)])];
    expect(units.length).toBeGreaterThan(10);
    expect(units.filter((unit) => !prefixed_unit.test(unit) && !plain_units.includes(unit))).toEqual([]);
  });
});
