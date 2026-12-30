import { addMarker, deleteMarker, nextMarkerId, placeMarker } from "./markers";
import type { MarkerSetting } from "./measure";

export type KeyAction = { type: "markers"; markers: MarkerSetting[]; pick?: string } | { type: "center"; x: number } | null;

export interface KeyContext {
  markers: MarkerSetting[];
  activeId: string;
  activeX: number | null; // null when it has no readout
  step: number;           // one point of the x axis, in its unit
  window: number;         // in the x axis's unit
  centre: number;         // in the x axis's unit
}

/** One point of the x axis is its first step. */
export function keyContext(markers: MarkerSetting[], activeId: string, readouts: { id: string; found: boolean; x?: number }[], xs: ArrayLike<number>): KeyContext {
  const active = readouts.find((readout) => readout.id === activeId);
  return {
    markers,
    activeId,
    activeX: active !== undefined && active.found ? (active.x ?? null) : null,
    step: xs.length > 1 ? xs[1] - xs[0] : 0,
    window: xs[xs.length - 1] - xs[0],
    centre: (xs[0] + xs[xs.length - 1]) / 2,
  };
}

export const key_help = "←/→ move the marker · Shift+←/→ a tenth of the window · ↑/↓ next peak right/left · p peak · n new marker · Delete remove · c to centre";

/** A move fixes the marker at its new x; the caller allows `c` only with a writable centre. */
export function keyAction(press: Pick<KeyboardEvent, "key" | "shiftKey" | "ctrlKey" | "metaKey" | "altKey">, context: KeyContext): KeyAction {
  if (press.ctrlKey || press.metaKey || press.altKey) {
    return null;
  }
  const { key, shiftKey: shift } = press;
  const { markers, activeId, activeX, step, window: width, centre } = context;
  const move = (delta: number): KeyAction =>
    activeId === "" || activeX === null ? null : { type: "markers", markers: placeMarker(markers, activeId, activeX + delta) };
  const peak = (kind: "peak_left" | "peak_right"): KeyAction => {
    if (activeId === "") {
      return null;
    }
    const added = addMarker(markers, kind, undefined, activeId);
    return { type: "markers", markers: added, pick: added[added.length - 1].id };
  };
  switch (key) {
    case "ArrowLeft":
      return move(shift ? -width / 10 : -step);
    case "ArrowRight":
      return move(shift ? width / 10 : step);
    case "ArrowUp":
      return peak("peak_right");
    case "ArrowDown":
      return peak("peak_left");
    case "p":
      return { type: "markers", markers: addMarker(markers, "peak") };
    case "n":
      return { type: "markers", markers: [...markers, { id: nextMarkerId(markers), kind: "x", x: centre }] };
    case "Delete":
    case "Backspace":
      return activeId === "" ? null : { type: "markers", markers: deleteMarker(markers, activeId) };
    case "c":
      return activeId === "" || activeX === null ? null : { type: "center", x: activeX };
    default:
      return null;
  }
}

/** The letter or digit of an Alt shortcut; by the key's place where Option on macOS made another character of it. */
export function altKey(press: Pick<KeyboardEvent, "key" | "code">): string {
  const typed = press.key.toLowerCase();
  return /^[a-z0-9]$/.test(typed) ? typed : (/^(?:Key|Digit|Numpad)([A-Z0-9])$/.exec(press.code)?.[1].toLowerCase() ?? "");
}

/** The tab of a row of them that ←/→ goes to from `at`, around the ends; null for another key. */
export function tabByArrow(press: Pick<KeyboardEvent, "key" | "altKey">, at: number, count: number): number | null {
  const step = press.altKey ? 0 : press.key === "ArrowLeft" ? -1 : press.key === "ArrowRight" ? 1 : 0;
  return step === 0 ? null : (at + step + count) % count;
}
