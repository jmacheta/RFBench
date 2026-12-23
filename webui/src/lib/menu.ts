/**
 * The context menu of the plots: which entries a press offers, from the data, the markers and the control state. Pure
 * functions, no Svelte.
 */

import { addMarker, deleteMarker, placeMarker, setReference, type MarkerSetting } from "./measure";
import type { SchemaParameter } from "./panel";

/** One entry; a disabled one carries the reason. */
export interface MenuItem {
  label: string;
  reason?: string;
  run: () => void;
}

/** What a press knows about its plot. */
export interface MenuContext {
  x: number | null;          // the x under the pointer in the frame's x unit; null where the plot has none
  hit: string;               // the marker under the pointer, or ""
  markers: MarkerSetting[] | null; // null: the view draws no markers
  activeId: string;
  activeX: number | null;    // the active marker's x from its readout
  channel?: string;          // the channel a new marker reads; the trace's when unset
  traceNo?: number;          // the trace a new marker sits on; trace 1 when unset
  xUnit: string;
  center?: SchemaParameter;  // the writable window parameters the schema has
  start?: SchemaParameter;
  stop?: SchemaParameter;
  hasControl: boolean;
  setMarkers: (markers: MarkerSetting[]) => void;
  write: (parameter: SchemaParameter, value: number) => void;
  autoscale?: { on: boolean; toggle: () => void };
  resetZoom?: () => void;
  axes?: MenuItem[];         // the range entries of the plot's value axes
  exports?: { label: string; reason?: string; run: () => void }[];
}

/**
 * The entries of one press, in the order they are listed.
 *
 * @param context the plot's state
 *
 * @return the entries; empty when the plot offers nothing
 */
export function plotMenu(context: MenuContext): MenuItem[] {
  const { x, hit, markers, activeId, activeX, xUnit, setMarkers } = context;
  const items: MenuItem[] = [];
  if (markers !== null) {
    // A new marker takes the pointer's x, on the plot's channel and trace.
    const placed = (): MarkerSetting[] => placeMarker(markers, "", x as number, context.channel, context.traceNo);
    if (x !== null) {
      items.push({ label: "Add marker here", run: () => setMarkers(placed()) });
    }
    items.push({
      label: "Add peak marker",
      run: () => {
        const next = addMarker(markers, "peak");
        const added = { ...next[next.length - 1], ...(context.channel === undefined ? {} : { channel: context.channel }), ...(context.traceNo === undefined ? {} : { trace_no: context.traceNo }) };
        setMarkers([...markers, added]);
      },
    });
    if (activeId !== "") {
      if (x !== null) {
        items.push({
          label: `Delta marker here from ${activeId}`,
          run: () => {
            const next = placed();
            setMarkers(setReference(next, next[next.length - 1].id, activeId));
          },
        });
      }
      items.push({ label: `Next peak left of ${activeId}`, run: () => setMarkers(addMarker(markers, "peak_left", undefined, activeId)) });
      items.push({ label: `Next peak right of ${activeId}`, run: () => setMarkers(addMarker(markers, "peak_right", undefined, activeId)) });
    }
    if (hit !== "") {
      items.push({ label: `Remove ${hit}`, run: () => setMarkers(deleteMarker(markers, hit)) });
    }
    if (markers.length > 0) {
      items.push({ label: "Remove all markers", run: () => setMarkers([]) });
    }
  }
  const reason = context.hasControl ? undefined : "take control of the device first";
  const write = (label: string, parameter: SchemaParameter | undefined, value: number | null): void => {
    if (parameter !== undefined && value !== null && xUnit === "Hz") {
      items.push({ label, reason, run: () => context.write(parameter, value) });
    }
  };
  write("Centre here", context.center, x);
  write("Set start here", context.start, x);
  write("Set stop here", context.stop, x);
  if (markers !== null && activeId !== "") {
    write(`Centre on ${activeId}`, context.center, activeX);
  }
  if (context.autoscale !== undefined) {
    items.push({ label: context.autoscale.on ? "Autoscale off" : "Autoscale on", run: context.autoscale.toggle });
  }
  if (context.resetZoom !== undefined) {
    items.push({ label: "Reset zoom", run: context.resetZoom });
  }
  items.push(...(context.axes ?? []), ...(context.exports ?? []));
  return items;
}
