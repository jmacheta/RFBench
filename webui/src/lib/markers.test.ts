import { describe, expect, it } from "vitest";
import { referenceLevelOf, activeMarker, addMarker, deleteMarker, detectorParameter, markerKindLabel, markerSummary, noiseDetector, nextMarkerId, placeMarker, setReference, setTrack } from "./markers";
import { windowCentre } from "./measure";
import type { SchemaJson } from "./panel";

describe("marker list", () => {
  it("names markers M1, M2, … after the highest number in use", () => {
    expect(nextMarkerId([])).toBe("M1");
    expect(nextMarkerId([{ id: "M1", kind: "peak" }, { id: "M4", kind: "peak" }])).toBe("M5");
  });
  it("adds next peak and N dB down relative to the newest marker, and nothing without one", () => {
    expect(addMarker([], "next_peak")).toEqual([]);
    expect(addMarker([], "ndb")).toEqual([]);
    const peak = addMarker([], "peak");
    expect(peak).toEqual([{ id: "M1", kind: "peak" }]);
    const next = addMarker(peak, "next_peak");
    expect(next[1]).toEqual({ id: "M2", kind: "next_peak", of: "M1" });
    expect(addMarker(next, "ndb", 6)[2]).toEqual({ id: "M3", kind: "ndb", of: "M2", db: 6 });
    expect(addMarker([], "x", 1e8)).toEqual([{ id: "M1", kind: "x", x: 1e8 }]);
  });
  it("adds min, peak left, peak right and noise; the relative ones need a marker", () => {
    expect(addMarker([], "min")).toEqual([{ id: "M1", kind: "min" }]);
    expect(addMarker([], "peak_left")).toEqual([]);
    expect(addMarker([], "peak_right")).toEqual([]);
    expect(addMarker([], "noise", 1e8)).toEqual([{ id: "M1", kind: "noise", x: 1e8 }]);
    const peak = addMarker([], "peak");
    expect(addMarker(peak, "peak_left", undefined, "M1")[1]).toEqual({ id: "M2", kind: "peak_left", of: "M1" });
    expect(addMarker(peak, "peak_right", undefined, "M1")[1]).toEqual({ id: "M2", kind: "peak_right", of: "M1" });
    expect(addMarker(peak, "peak_left", undefined, "M9")).toBe(peak);
  });
  it("deletes the markers placed relative to a deleted one and clears deltas to them", () => {
    const markers = setReference(
      [
        { id: "M1", kind: "peak" },
        { id: "M2", kind: "next_peak", of: "M1" },
        { id: "M3", kind: "next_peak", of: "M2" },
        { id: "M4", kind: "x", x: 5 },
      ],
      "M4",
      "M2",
    );
    expect(deleteMarker(markers, "M2")).toEqual([
      { id: "M1", kind: "peak" },
      { id: "M4", kind: "x", x: 5, reference: undefined },
    ]);
  });
});

describe("placing and writing", () => {
  it("places the active marker at an x: a fixed one keeps its kind, a tracking one becomes a fixed x, none adds one", () => {
    expect(placeMarker([], "", 95e6)).toEqual([{ id: "M1", kind: "x", x: 95e6 }]);
    const fixed = [{ id: "M1", kind: "noise" as const, x: 90e6 }];
    expect(placeMarker(fixed, "M1", 95e6)).toEqual([{ id: "M1", kind: "noise", x: 95e6 }]);
    const tracking = [{ id: "M1", kind: "peak" as const }, { id: "M2", kind: "x" as const, x: 90e6, reference: "M1" }];
    expect(placeMarker(tracking, "M2", 95e6)).toEqual([
      { id: "M1", kind: "peak" },
      { id: "M2", kind: "x", x: 95e6, reference: "M1" },
    ]);
    expect(placeMarker(tracking, "M1", 95e6)).toEqual([
      { id: "M1", kind: "x", x: 95e6 },
      { id: "M2", kind: "x", x: 90e6, reference: "M1" },
    ]);
  });
  it("places a VNA tile's marker on the tile's channel and keeps it when no channel is passed", () => {
    const placed = placeMarker([], "", 2.5e9, "s21");
    expect(placed).toEqual([{ id: "M1", kind: "x", channel: "s21", x: 2.5e9 }]);
    expect(placeMarker(placed, "M1", 2.6e9)).toEqual([{ id: "M1", kind: "x", channel: "s21", x: 2.6e9 }]);
    expect(placeMarker(placed, "M1", 2.7e9, "s11")).toEqual([{ id: "M1", kind: "x", channel: "s11", x: 2.7e9 }]);
  });
  it("places a new marker on the trace number a plot is given and keeps it on a placed one", () => {
    const placed = placeMarker([], "", 100e6, undefined, 2);
    expect(placed).toEqual([{ id: "M1", kind: "x", trace_no: 2, x: 100e6 }]);
    expect(placeMarker(placed, "M1", 101e6, undefined, 3)).toEqual([{ id: "M1", kind: "x", trace_no: 2, x: 101e6 }]);
  });
  it("finds the window's centre from the schema's tags", () => {
    const schema = {
      parameters: [
        { id: "centre", tag: "spectrum.center", type: "real" },
        { id: "start", tag: "spectrum.start", type: "real" },
        { id: "stop", tag: "spectrum.stop", type: "real" },
      ],
    } as SchemaJson;
    expect(windowCentre(schema, { centre: 1e9 })).toBe(1e9);
    expect(windowCentre(schema, { start: 90e6, stop: 110e6 })).toBe(100e6);
    expect(windowCentre(schema, {})).toBe(0);
  });
});

describe("active marker and tracking", () => {
  const markers = [
    { id: "M1", kind: "peak" as const },
    { id: "M2", kind: "x" as const, x: 95e6 },
  ];
  it("is the picked marker while it exists, otherwise the newest", () => {
    expect(activeMarker([], "")).toBe("");
    expect(activeMarker(markers, "")).toBe("M2");
    expect(activeMarker(markers, "M1")).toBe("M1");
    expect(activeMarker(markers, "M7")).toBe("M2");
  });
  it("places next peak and N dB down relative to the active marker", () => {
    expect(addMarker(markers, "next_peak", undefined, "M1")[2]).toEqual({ id: "M3", kind: "next_peak", of: "M1" });
    expect(addMarker(markers, "ndb", 6, "M1")[2]).toEqual({ id: "M3", kind: "ndb", of: "M1", db: 6 });
    expect(addMarker(markers, "next_peak", undefined, "M9")).toBe(markers);
  });
  it("switches tracking off and on again", () => {
    const fixed = setTrack(markers, "M1", false);
    expect(fixed[0]).toEqual({ id: "M1", kind: "peak", track: false });
    expect(setTrack(fixed, "M1", true)[0]).toEqual({ id: "M1", kind: "peak", track: undefined });
  });
});

describe("noiseDetector", () => {
  const schema = {
    parameters: [{ id: "detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "peak", label: "Peak", tag_value: "peak" }, { id: "avg", label: "Average", tag_value: "rms" }] }],
  } as unknown as SchemaJson;
  it("names the write that lets a noise density be read, and nothing where it can be or never will", () => {
    expect(noiseDetector(schema, "trace[1]", { detector: "peak" })).toEqual({ id: "detector", value: "avg", label: "Average" });
    expect(noiseDetector(schema, "trace[1]", { detector: "avg" })).toBeNull();
    expect(noiseDetector({ parameters: [] } as unknown as SchemaJson, "trace[1]", {})).toBeNull();
  });
});

describe("device traces", () => {
  // trace[1] has the stream's detector and mode, trace[2] its own detector.
  const analyzer = {
    parameters: [
      { id: "detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "pos", label: "Positive peak" }] },
      { id: "trace[1].mode", tag: "spectrum.trace_mode", type: "choice", choices: [{ id: "average", label: "Average" }] },
      { id: "trace[1].average_count", tag: "spectrum.average_count", type: "integer" },
      { id: "trace[2].detector", tag: "spectrum.detector", type: "choice", choices: [{ id: "neg", label: "Negative peak" }] },
    ],
    streams: [{ id: "spectrum", channels: ["trace[1]", "trace[2]", "i"] }],
  } as SchemaJson;
  it("takes the detector of trace[1] from the stream and of trace[n] from its own parameter", () => {
    expect(detectorParameter(analyzer, "trace[1]")?.id).toBe("detector");
    expect(detectorParameter(analyzer, "trace[2]")?.id).toBe("trace[2].detector");
    expect(detectorParameter(analyzer, "i")).toBeUndefined();
    expect(detectorParameter(null, "trace[1]")).toBeUndefined();
  });
});

describe("marker and memory summaries", () => {
  it("labels every marker kind", () => {
    expect(markerKindLabel("x")).toBe("Fixed");
    expect(markerKindLabel("peak")).toBe("Peak");
    expect(markerKindLabel("min")).toBe("Min");
    expect(markerKindLabel("next_peak")).toBe("Next peak");
    expect(markerKindLabel("peak_left")).toBe("Peak left");
    expect(markerKindLabel("peak_right")).toBe("Peak right");
    expect(markerKindLabel("ndb")).toBe("N dB down");
    expect(markerKindLabel("noise")).toBe("Noise");
  });
  it("summarises a marker by kind, trace, delta reference and off", () => {
    expect(markerSummary({ id: "M2", kind: "next_peak", of: "M1", trace_no: 1, reference: "M1" })).toBe("Next peak · Δ M1");
    expect(markerSummary({ id: "M3", kind: "peak", enabled: false })).toBe("Peak · off");
    expect(markerSummary({ id: "M4", kind: "x", x: 95e6, memory: 1 }, "S11 mem")).toBe("Fixed · S11 mem");
  });
  it("names the reference and the state only where there is one", () => {
    expect(markerSummary({ id: "M1", kind: "peak", reference: "", enabled: true })).toBe("Peak");
    expect(markerSummary({ id: "M1", kind: "noise", trace_no: 2, reference: "M2", enabled: false }, "T2")).toBe("Noise · T2 · Δ M2 · off");
  });
});

describe("marker edits", () => {
  const chain = [
    { id: "M1", kind: "peak" as const },
    { id: "M2", kind: "next_peak" as const, of: "M1" },
    { id: "M3", kind: "next_peak" as const, of: "M2" },
    { id: "M4", kind: "peak" as const, reference: "M2" },
    { id: "M5", kind: "x" as const, x: 1, reference: "M4" },
  ];
  it("deletes what hangs on a marker and only the deltas to the deleted", () => {
    expect(deleteMarker(chain, "M1")).toEqual([{ id: "M4", kind: "peak", reference: undefined }, { id: "M5", kind: "x", x: 1, reference: "M4" }]);
  });
  it("changes only the marker named", () => {
    expect(setTrack(chain, "M2", false).map((marker) => marker.track)).toEqual([undefined, false, undefined, undefined, undefined]);
    expect(setReference(chain, "M1", "M5")[0].reference).toBe("M5");
    expect(setReference(chain, "M4", "")[3].reference).toBeUndefined();
    expect(setReference(chain, "M4", "")[4].reference).toBe("M4");
  });
  it("places a fixed marker or a new one, leaving the others", () => {
    expect(placeMarker(chain, "M5", 7)[4]).toEqual({ id: "M5", kind: "x", x: 7, reference: "M4" });
    expect(placeMarker(chain, "M5", 7)[0]).toBe(chain[0]);
    expect(placeMarker(chain, "", 7).at(-1)).toEqual({ id: "M6", kind: "x", x: 7 });
    expect(placeMarker(chain, "", 7, "c", 2).at(-1)).toEqual({ id: "M6", kind: "x", channel: "c", trace_no: 2, x: 7 });
  });
});

describe("referenceLevelOf", () => {
  it("takes the calibration and the offset off, and no difference", () => {
    expect(referenceLevelOf({ y: -10, unit: "dBm" }, { level_offset: 20 }, -40)).toBe(10);
    expect(referenceLevelOf({ y: -10, unit: "dB" }, null, null)).toBeNull();
    expect(referenceLevelOf({ unit: "dBm" }, null, null)).toBeNull();
  });
});
