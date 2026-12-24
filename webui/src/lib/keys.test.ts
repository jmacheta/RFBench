import { describe, expect, it } from "vitest";
import { keyAction, key_help, type KeyContext } from "./keys";
import type { MarkerSetting } from "./measure";

/** A context with one peak marker active at 100 MHz on a 20 MHz window. */
const context: KeyContext = {
  markers: [{ id: "M1", kind: "peak" }],
  activeId: "M1",
  activeX: 100e6,
  step: 1e6,
  window: 20e6,
  centre: 100e6,
};
const none: KeyContext = { ...context, markers: [], activeId: "", activeX: null };

describe("key actions", () => {
  it("moves the active marker by one point, and a tenth of the window with Shift", () => {
    const left = keyAction("ArrowLeft", false, context);
    expect(left).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 99e6 }] });
    const right = keyAction("ArrowRight", true, context);
    expect(right).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 102e6 }] });
  });
  it("adds a peak right or left of the active marker with up and down", () => {
    expect(keyAction("ArrowUp", false, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak_right", of: "M1" }] });
    expect(keyAction("ArrowDown", false, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak_left", of: "M1" }] });
  });
  it("adds a peak with p and a new x marker at the centre with n", () => {
    expect(keyAction("p", false, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak" }] });
    expect(keyAction("n", false, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "x", x: 100e6 }] });
  });
  it("removes the active marker with Delete and asks for the centre write with c", () => {
    expect(keyAction("Delete", false, context)).toEqual({ type: "markers", markers: [] });
    expect(keyAction("c", false, context)).toEqual({ type: "center", x: 100e6 });
  });
  it("asks for nothing without an active marker or on another key", () => {
    expect(keyAction("ArrowLeft", false, none)).toBeNull();
    expect(keyAction("ArrowUp", false, none)).toBeNull();
    expect(keyAction("Delete", false, none)).toBeNull();
    expect(keyAction("c", false, none)).toBeNull();
    expect(keyAction("x", false, context)).toBeNull();
  });
  it("lists the moves in the help line", () => {
    for (const part of ["←/→", "Shift+←/→", "↑/↓", "p", "n", "Delete", "c"]) {
      expect(key_help).toContain(part);
    }
  });
});
describe("keys without what they act on", () => {
  it("moves no marker that has no x, and asks for no centre", () => {
    const unread: KeyContext = { ...context, activeX: null };
    expect(keyAction("ArrowRight", false, unread)).toBeNull();
    expect(keyAction("c", false, unread)).toBeNull();
    expect(keyAction("ArrowDown", false, none)).toBeNull();
  });
  it("moves a tenth of the window to the left with Shift, one point to the right without, and removes with Backspace", () => {
    expect(keyAction("ArrowLeft", true, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 98e6 }] });
    expect(keyAction("ArrowRight", false, context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 101e6 }] });
    expect(keyAction("Backspace", false, context)).toEqual({ type: "markers", markers: [] });
  });
});
