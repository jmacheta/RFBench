import { addMarker, addPeak, deleteMarker, placeMarker } from "./markers";
import type { MarkerSetting } from "./measure";

export type KeyAction = { type: "markers"; markers: MarkerSetting[]; pick?: string } | { type: "center"; x: number } | null;

export interface KeyContext {
  markers: MarkerSetting[];
  activeId: string;
  activeX: number | null; // null when it has no readout
  step: number;           // one point of the x axis, in its unit
  window: number;         // in the x axis's unit
  centre: number;         // in the x axis's unit
  channel?: string;       // of the plot, for a new marker
  traceNo?: number;
}

/** What a plot adds to the keys: where a new marker goes, and the zoomed window. */
export interface PlotContext {
  channel?: string;
  traceNo?: number;
  shown?: [number, number]; // in the x axis's unit; else all of it
}

/** One point of the x axis is its first step. */
export function keyContext(markers: MarkerSetting[], activeId: string, readouts: { id: string; found: boolean; x?: number }[], xs: ArrayLike<number>, plot: PlotContext = {}): KeyContext {
  const active = readouts.find((readout) => readout.id === activeId);
  const [from, to] = plot.shown ?? [xs[0], xs[xs.length - 1]];
  return {
    markers,
    activeId,
    activeX: active !== undefined && active.found ? (active.x ?? null) : null,
    step: xs.length > 1 ? xs[1] - xs[0] : 0,
    window: to - from,
    centre: (from + to) / 2,
    channel: plot.channel,
    traceNo: plot.traceNo,
  };
}

export const key_help = "←/→ move the marker · Shift+←/→ a tenth of the window · ↑/↓ next peak right/left · p peak · n new marker · Delete remove · c to centre";

/** A move fixes the marker at its new x; the caller allows `c` only with a writable centre. */
export function keyAction(press: Pick<KeyboardEvent, "key" | "shiftKey" | "ctrlKey" | "metaKey" | "altKey">, context: KeyContext): KeyAction {
  if (press.ctrlKey || press.metaKey || press.altKey) {
    return null;
  }
  const { key, shiftKey: shift } = press;
  const { markers, activeId, activeX, step, window: width, centre, channel, traceNo } = context;
  const added = (list: MarkerSetting[]): KeyAction => ({ type: "markers", markers: list, pick: list[list.length - 1].id });
  const move = (delta: number): KeyAction =>
    activeId === "" || activeX === null ? null : { type: "markers", markers: placeMarker(markers, activeId, activeX + delta) };
  const peak = (kind: "peak_left" | "peak_right"): KeyAction => (activeId === "" ? null : added(addMarker(markers, kind, undefined, activeId)));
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
      return added(addPeak(markers, channel, traceNo));
    case "n":
      return added(placeMarker(markers, "", centre, channel, traceNo));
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

type Press = Pick<KeyboardEvent, "key" | "code" | "altKey" | "ctrlKey" | "metaKey" | "repeat" | "target" | "getModifierState">;

const text_target = 'textarea, input:not([type="checkbox"], [type="radio"], [type="range"])';

/** Whether an Alt shortcut may act: AltGr writes letters, and a dialog or a text field has the keys. */
export function shortcutAllowed(press: Press): boolean {
  if (!press.altKey || press.ctrlKey || press.metaKey || press.repeat || press.getModifierState("AltGraph")) {
    return false;
  }
  if ((press.target as Element | null)?.matches?.(text_target) === true) {
    return false;
  }
  return typeof document === "undefined" || document.querySelector("dialog[open]") === null;
}

/** `altKey` of an allowed shortcut, else "". */
export const shortcutOf = (press: Press): string => (shortcutAllowed(press) ? altKey(press) : "");

/** The tab of a row of them that ←/→ goes to from `at`, around the ends; null for another key. */
export function tabByArrow(press: Pick<KeyboardEvent, "key" | "altKey">, at: number, count: number): number | null {
  const step = press.altKey ? 0 : press.key === "ArrowLeft" ? -1 : press.key === "ArrowRight" ? 1 : 0;
  return step === 0 ? null : (at + step + count) % count;
}
