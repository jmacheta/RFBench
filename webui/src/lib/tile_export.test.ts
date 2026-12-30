import { describe, expect, it } from "vitest";
import type { DecodedFrame } from "./protocol";
import { csvState, touchstoneState } from "./tile_export";

const frame = (unit: string, ids: string[]): DecodedFrame =>
  ({ header: { x: { unit } }, channels: ids.map((id) => ({ id, complex: true, values: [] })) }) as unknown as DecodedFrame;

describe("tile export state", () => {
  it("says why a button is off", () => {
    expect(csvState(null)).toEqual({ reason: "no frame yet", title: "Export CSV — no frame yet" });
    expect(touchstoneState(null).title).toBe("Export Touchstone — no frame yet");
    expect(touchstoneState(frame("s", ["s11"])).reason).toContain("Touchstone needs a frequency axis");
  });

  it("names what an s1p leaves out", () => {
    expect(touchstoneState(frame("Hz", ["s11", "s21"])).title).toBe("Export Touchstone (.s1p) — s21 is left out");
  });
});
