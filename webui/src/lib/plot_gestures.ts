import type uPlot from "uplot";
import { keyContext, keyAction, type KeyAction, type PlotContext } from "./keys";
import type { MarkerSetting } from "./measure";
import type { MeasureState } from "./measure.svelte";
import { writableParameter } from "./rendered";
import { frameX } from "./readout";
import { nearestMarker, plotPoint } from "./plot";
import type { SchemaJson } from "./panel";
import type { DeviceSession } from "./session.svelte";

export interface GestureHost {
  plot: () => uPlot | null;
  box: () => HTMLElement | null;
  xUnit: () => string; // the plot's
  /** x and y in the plot's units; without y a marker is taken at any height */
  markers: () => { id: string; x: number; y?: number }[];
  onPick: (id: string) => void;
  onMove: (id: string, x: number) => void;
}

/** Dragging a marker across a uPlot; a press beside them is uPlot's zoom. */
export function plotGestures(host: GestureHost) {
  let dragId = "";
  let downClientX = 0;
  let dragged = false;

  function frameXAt(event: MouseEvent): number | null {
    const plot = host.plot();
    if (plot === null) {
      return null;
    }
    const value = plot.posToVal(plotPoint(plot, event).px, "x");
    return Number.isFinite(value) ? frameX(value, host.xUnit()) : null;
  }

  function markerAt(event: MouseEvent): string {
    const plot = host.plot();
    if (plot === null) {
      return "";
    }
    const { px, py } = plotPoint(plot, event);
    const at = host.markers().map((marker) => ({ id: marker.id, px: plot.valToPos(marker.x, "x", false), py: marker.y === undefined ? undefined : plot.valToPos(marker.y, "y", false) }));
    return nearestMarker(at.filter((marker) => marker.py === undefined || Number.isFinite(marker.py)), px, py);
  }

  function cursor(style: string): void {
    const box = host.box();
    if (box !== null) {
      box.style.cursor = style;
    }
  }

  return {
    frameXAt,
    markerAt,
    onPointerDown(event: PointerEvent): void {
      if (event.button !== 0) {
        return;
      }
      downClientX = event.clientX;
      dragged = false;
      dragId = markerAt(event);
      // uPlot reads drag.x live, so its zoom stays off for the whole gesture.
      const plot = host.plot();
      if (plot !== null && plot.cursor.drag !== undefined) {
        plot.cursor.drag.x = dragId === "";
      }
      if (dragId !== "") {
        host.onPick(dragId);
        // The drag goes on over the axes; uPlot's zoom gesture is off for it.
        host.box()?.setPointerCapture(event.pointerId);
        cursor("grabbing");
      }
    },
    onPointerMove(event: PointerEvent): void {
      if (Math.abs(event.clientX - downClientX) > 3) {
        dragged = true;
      }
      if (dragId === "") {
        cursor(markerAt(event) === "" ? "" : "grab");
        return;
      }
      const x = dragged ? frameXAt(event) : null;
      if (x !== null) {
        host.onMove(dragId, x);
      }
    },
    onPointerUp(): void {
      dragId = "";
      cursor("");
    },
  };
}

/** The zoomed window in the frame's x unit, null when all of `xs` shows; `left` is the plot area's left edge. */
export function zoomOf(u: uPlot, xs: ArrayLike<number>, xUnit: string): { min: number; max: number; left: number } | null {
  const { min, max } = u.scales.x;
  const slack = 1e-9 * (xs[xs.length - 1] - xs[0]);
  if (min === undefined || max === undefined || (min <= xs[0] + slack && max >= xs[xs.length - 1] - slack)) {
    return null;
  }
  return { min: frameX(min, xUnit), max: frameX(max, xUnit), left: u.over.offsetLeft };
}

/** The marker keys of a plot with `xs` on its x axis. */
export function markerKey(
  event: KeyboardEvent,
  xs: ArrayLike<number>,
  markers: MarkerSetting[],
  activeId: string,
  readouts: { id: string; found: boolean; x?: number }[],
  onAction: (action: NonNullable<KeyAction>) => void,
  plot: PlotContext = {},
): void {
  if (xs.length === 0) {
    return;
  }
  const action = keyAction(event, keyContext(markers, activeId, readouts, xs, plot));
  if (action === null) {
    return;
  }
  event.preventDefault();
  onAction(action);
}

export function applyKeyAction(measure: MeasureState, streamId: string, action: NonNullable<KeyAction>, center: (x: number) => void): void {
  if (action.type === "center") {
    center(action.x);
    return;
  }
  void measure.update(streamId, { markers: action.markers });
  if (action.pick !== undefined) {
    measure.pick(streamId, action.pick);
  }
}

/** `x` in `unit`, the frame's x unit: a time or a level is no centre. */
export async function writeToCenter(session: DeviceSession, x: number, unit: string): Promise<void> {
  if (unit !== "Hz") {
    return;
  }
  const parameter = writableParameter(session.schema as SchemaJson, "spectrum.center", session.values);
  if (parameter !== undefined) {
    await session.command([[parameter.id, x]]);
  }
}
