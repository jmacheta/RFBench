/**
 * The keyboard on a focused plot (doc/webui.md#layer-2): what one key press does to the markers of one stream. Pure
 * functions, no Svelte; the caller sends the marker list with `measure.set` and the centre write as a device write.
 */

import { addMarker, deleteMarker, nextMarkerId, placeMarker, type MarkerSetting } from "./measure";

/** What a key press asks for: a new marker list, or a write of the active marker's x to the centre. */
export type KeyAction = { type: "markers"; markers: MarkerSetting[] } | { type: "center"; x: number } | null;

/** The state a key press reads: the markers, the active one and its x, and the frame's x axis. */
export interface KeyContext {
  markers: MarkerSetting[];
  activeId: string;
  activeX: number | null; // the active marker's x from its readout, null when it has none
  step: number;           // one point of the x axis, in its unit
  window: number;         // the x window's width, in its unit
  centre: number;         // the x window's centre, in its unit
}

/** The help line the plot's tooltip lists (doc/webui.md#layer-2). */
export const key_help = "←/→ move the marker · Shift+←/→ a tenth of the window · ↑/↓ next peak right/left · p peak · n new marker · Delete remove · c to centre";

/**
 * The action of one key press. A move fixes the marker at its new x like a click; `↑`/`↓` add a Peak right / Peak left
 * marker of the active marker; `p`, `n` and `Delete` need or remove the active marker; `c` asks for the centre write,
 * which the caller allows only with a writable `spectrum.center` and control.
 *
 * @param key the event's key
 * @param shift whether Shift was held
 * @param context the marker and axis state
 *
 * @return the action, or null for no change
 */
export function keyAction(key: string, shift: boolean, context: KeyContext): KeyAction {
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