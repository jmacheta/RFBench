import { describe, expect, it } from "vitest";
import { display_digits, formatQuantity, formatReadonly, parseQuantity } from "./format";

// The prefix rules and the display examples of doc/webui.md#screens.

describe("parseQuantity", () => {
  it("parses every example of doc/webui.md#screens", () => {
    expect(parseQuantity("100M", "Hz")).toBe(100e6);
    expect(parseQuantity("100 MHz", "Hz")).toBe(100e6);
    expect(parseQuantity("100mhz", "Hz")).toBe(100e6);
    expect(parseQuantity("2.4G", "Hz")).toBe(2.4e9);
    expect(parseQuantity("1.5k", "Hz")).toBe(1500);
    expect(parseQuantity("433.92 M", "Hz")).toBe(433.92e6);
    expect(parseQuantity("-30", "dBm")).toBe(-30);
  });

  it("reads m as mega in a Hz unit and as milli in any other", () => {
    expect(parseQuantity("5m", "Hz")).toBe(5e6);
    expect(parseQuantity("5M", "Hz")).toBe(5e6);
    expect(parseQuantity("5m", "s")).toBe(0.005);
    expect(parseQuantity("5M", "s")).toBe(5e6);
    expect(parseQuantity("200 ms", "s")).toBe(0.2);
  });

  it("takes the unit case-insensitively and with or without it", () => {
    expect(parseQuantity("100 MHZ", "Hz")).toBe(100e6);
    expect(parseQuantity("-30 DBM", "dBm")).toBe(-30);
    expect(parseQuantity("450", "")).toBe(450);
    expect(parseQuantity("1.5k", "")).toBe(1500);
    expect(parseQuantity("  100   MHz  ", "Hz")).toBe(100e6);
  });

  it("parses micro as u or as the micro sign", () => {
    expect(parseQuantity("5us", "s")).toBeCloseTo(5e-6, 15);
    expect(parseQuantity("5µs", "s")).toBeCloseTo(5e-6, 15);
  });

  it("marks text that is no quantity of the unit", () => {
    expect(parseQuantity("", "Hz")).toBeNull();
    expect(parseQuantity("abc", "Hz")).toBeNull();
    expect(parseQuantity("100 X", "Hz")).toBeNull();
    expect(parseQuantity("M", "Hz")).toBeNull();
    expect(parseQuantity("100 MHz", "s")).toBeNull();
  });

  it("takes an exponent and scales without float noise", () => {
    expect(parseQuantity("1e6", "Hz")).toBe(1e6);
    expect(parseQuantity("1.5e3 k", "Hz")).toBe(1.5e6);
    expect(parseQuantity("2.01k", "")).toBe(2010);
    expect(parseQuantity("100 µs", "s")).toBe(1e-4);
  });

  it("marks a prefix on a dB unit invalid", () => {
    expect(parseQuantity("1k dBm", "dBm")).toBeNull();
    expect(parseQuantity("-30m", "dBm")).toBeNull();
    expect(parseQuantity("1.5k", "dB")).toBeNull();
  });
});

describe("formatQuantity", () => {
  it("shows every example of doc/webui.md#screens", () => {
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
    expect(formatQuantity(9863.28125, "Hz")).toBe("9.86328125 kHz"); // an editable field keeps the exact value
  });

  it("formats a read-only value: a number in the SI form, anything else as JSON", () => {
    expect(formatReadonly(9863.28125, "Hz")).toBe("9.863 kHz");
    expect(formatReadonly("LNAW", "")).toBe("LNAW");
    expect(formatReadonly(null, "Hz")).toBe("—");
  });
});