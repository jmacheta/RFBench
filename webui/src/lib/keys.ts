import { addMarker, deleteMarker, nextMarkerId, placeMarker } from "./markers";
import type { MarkerSetting } from "./measure";

export type KeyAction = { type: "markers"; markers: MarkerSetting[] } | { type: "center"; x: number } | null;

export interface KeyContext {
  markers: MarkerSetting[];
  activeId: string;
  activeX: number | null; // null when it has no readout
  step: number;           // one point of the x axis, in its unit
  window: number;         // in the x axis's unit
  centre: number;         // in the x axis's unit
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
  switch (key) {
    case "ArrowLeft":
      return move(shift ? -width / 10 : -step);
    case "ArrowRight":
      return move(shift ? width / 10 : step);
    case "ArrowUp":
      return activeId === "" ? null : { type: "markers", markers: addMarker(markers, "peak_right", undefined, activeId) };
    case "ArrowDown":
      return activeId === "" ? null : { type: "markers", markers: addMarker(markers, "peak_left", undefined, activeId) };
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