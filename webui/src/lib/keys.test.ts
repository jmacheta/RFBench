import { describe, expect, it } from "vitest";
import { altKey, shortcutOf, keyAction, keyContext, key_help, type KeyContext, tabByArrow } from "./keys";
import { writeToCenter } from "./plot_gestures";
import type { DeviceSession } from "./session.svelte";

/** One peak marker active at 100 MHz on a 20 MHz window. */
const context: KeyContext = {
  markers: [{ id: "M1", kind: "peak" }],
  activeId: "M1",
  activeX: 100e6,
  step: 1e6,
  window: 20e6,
  centre: 100e6,
};
const none: KeyContext = { ...context, markers: [], activeId: "", activeX: null };

const press = (key: string, shiftKey = false) => ({ key, shiftKey, ctrlKey: false, metaKey: false, altKey: false });

describe("key actions", () => {
  it("moves the active marker by one point, and a tenth of the window with Shift", () => {
    const left = keyAction(press("ArrowLeft", false), context);
    expect(left).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 99e6 }] });
    const right = keyAction(press("ArrowRight", true), context);
    expect(right).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 102e6 }] });
  });
  it("adds a peak right or left of the active marker with up and down, and picks it so that the next press goes on from it", () => {
    expect(keyAction(press("ArrowUp", false), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak_right", of: "M1" }], pick: "M2" });
    expect(keyAction(press("ArrowDown", false), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak_left", of: "M1" }], pick: "M2" });
  });
  it("adds a peak with p and a new x marker at the centre with n", () => {
    expect(keyAction(press("p", false), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "peak" }], pick: "M2" });
    expect(keyAction(press("n", false), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "peak" }, { id: "M2", kind: "x", x: 100e6 }], pick: "M2" });
  });
  it("removes the active marker with Delete and asks for the centre write with c", () => {
    expect(keyAction(press("Delete", false), context)).toEqual({ type: "markers", markers: [] });
    expect(keyAction(press("c", false), context)).toEqual({ type: "center", x: 100e6 });
  });
  it("asks for nothing without an active marker or on another key", () => {
    expect(keyAction(press("ArrowLeft", false), none)).toBeNull();
    expect(keyAction(press("ArrowUp", false), none)).toBeNull();
    expect(keyAction(press("Delete", false), none)).toBeNull();
    expect(keyAction(press("c", false), none)).toBeNull();
    expect(keyAction(press("x", false), context)).toBeNull();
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
    expect(keyAction(press("ArrowRight", false), unread)).toBeNull();
    expect(keyAction(press("c", false), unread)).toBeNull();
    expect(keyAction(press("ArrowDown", false), none)).toBeNull();
  });
  it("moves a tenth of the window to the left with Shift, one point to the right without, and removes with Backspace", () => {
    expect(keyAction(press("ArrowLeft", true), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 98e6 }] });
    expect(keyAction(press("ArrowRight", false), context)).toEqual({ type: "markers", markers: [{ id: "M1", kind: "x", x: 101e6 }] });
    expect(keyAction(press("Backspace", false), context)).toEqual({ type: "markers", markers: [] });
  });
});

describe("a key held with Ctrl, Cmd or Alt", () => {
  it("belongs to the browser: nothing is moved, added or written", () => {
    for (const held of ["ctrlKey", "metaKey", "altKey"]) {
      for (const key of ["c", "p", "ArrowLeft"]) {
        expect(keyAction({ ...press(key), [held]: true }, context)).toBeNull();
      }
    }
  });
});

describe("altKey", () => {
  it("is the typed letter, whatever the layout", () => {
    expect(altKey({ key: "M", code: "Semicolon" })).toBe("m");
    expect(altKey({ key: "2", code: "Digit2" })).toBe("2");
  });
  it("is the key's place where the character is another one", () => {
    expect(altKey({ key: "µ", code: "KeyM" })).toBe("m");
    expect(altKey({ key: "&", code: "Digit1" })).toBe("1");
    expect(altKey({ key: "ArrowLeft", code: "ArrowLeft" })).toBe("");
  });
});

describe("p and n on a plot", () => {
  const xs = [0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100];

  it("put the marker on the tile's channel or trace", () => {
    const tile = keyContext([], "", [], xs, { channel: "s21", traceNo: 2 });
    expect(keyAction(press("p"), tile)).toMatchObject({ markers: [{ kind: "peak", channel: "s21", trace_no: 2 }] });
    expect(keyAction(press("n"), tile)).toMatchObject({ markers: [{ kind: "x", channel: "s21", trace_no: 2, x: 50 }] });
  });

  it("take the centre and the tenth from the window on screen", () => {
    const zoomed = keyContext([{ id: "M1", kind: "x", x: 5 }], "M1", [{ id: "M1", found: true, x: 5 }], xs, { shown: [0, 20] });
    expect(keyAction(press("n"), zoomed)).toMatchObject({ markers: [{}, { x: 10 }] });
    expect(keyAction(press("ArrowRight", true), zoomed)).toMatchObject({ markers: [{ x: 7 }] });
  });
});

describe("writeToCenter", () => {
  it("writes a frequency only", async () => {
    const written: unknown[] = [];
    const session = { schema: { parameters: [{ id: "center", tag: "spectrum.center" }] }, values: {}, command: (changes: unknown) => written.push(changes) } as unknown as DeviceSession;
    await writeToCenter(session, 0.005, "s");
    expect(written).toEqual([]);
    await writeToCenter(session, 1e8, "Hz");
    expect(written).toEqual([[["center", 1e8]]]);
  });
});

describe("shortcutOf", () => {
  const alt = { key: "s", code: "KeyS", altKey: true, ctrlKey: false, metaKey: false, repeat: false, target: null, getModifierState: () => false };
  const field = (selector: string) => ({ matches: (asked: string) => asked.includes(selector) }) as unknown as EventTarget;

  it("is the letter of Alt alone, also with the focus on a button", () => {
    expect(shortcutOf(alt)).toBe("s");
  });

  it("is nothing while the user types, for AltGr, or for a held key", () => {
    expect(shortcutOf({ ...alt, key: "ś", ctrlKey: true })).toBe("");
    expect(shortcutOf({ ...alt, getModifierState: (name: string) => name === "AltGraph" })).toBe("");
    expect(shortcutOf({ ...alt, metaKey: true })).toBe("");
    expect(shortcutOf({ ...alt, repeat: true })).toBe("");
    expect(shortcutOf({ ...alt, altKey: false })).toBe("");
    expect(shortcutOf({ ...alt, target: field("textarea") })).toBe("");
  });
});

describe("tabByArrow", () => {
  it("goes around the ends and leaves other keys", () => {
    expect(tabByArrow({ key: "ArrowLeft", altKey: false }, 0, 3)).toBe(2);
    expect(tabByArrow({ key: "ArrowRight", altKey: false }, 2, 3)).toBe(0);
    expect(tabByArrow({ key: "ArrowRight", altKey: true }, 0, 3)).toBeNull();
    expect(tabByArrow({ key: "a", altKey: false }, 0, 3)).toBeNull();
  });
});
