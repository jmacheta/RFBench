import { describe, expect, it } from "vitest";
import type { SchemaJson } from "./panel";
import { kindSignature, noDataText, offersOf, startPreset, viewsFor, views } from "./views";

const analyzer: SchemaJson = {
  parameters: [
    { id: "center", tag: "spectrum.center", type: "real" } as never,
    { id: "factor", tag: "correction.transducer.select", type: "choice" } as never,
    { id: "plain", type: "real" } as never,
  ],
  streams: [{ id: "spectrum", kind: "trace", channels: ["trace[1]"] }],
};
const sdr: SchemaJson = {
  parameters: [{ id: "freq", tag: "spectrum.center", type: "real" } as never],
  streams: [
    { id: "spectrum", channels: ["a"] },
    { id: "iq", kind: "iq", channels: ["i"] },
  ],
};

describe("view registry accepts", () => {
  it("offers the trace and the waterfall views for a trace stream, whatever the device", () => {
    const stream = analyzer.streams![0];
    expect(viewsFor(analyzer, stream).map((view) => view.id)).toEqual(["trace", "waterfall", "noise_curve", "trend"]);
  });
  it("takes a stream with no kind as a trace and refuses an iq stream and an empty channel list", () => {
    expect(viewsFor(sdr, sdr.streams![0]).map((view) => view.id)).toEqual(["trace", "waterfall", "noise_curve", "trend"]);
    expect(viewsFor(sdr, sdr.streams![1])).toEqual([]);
    expect(viewsFor(sdr, { id: "empty", kind: "trace", channels: [] })).toEqual([]);
  });
});

describe("S-parameter views", () => {
  const vna: SchemaJson = {
    parameters: [{ id: "select", tag: "vna.parameters", type: "choice", choices: [{ id: "forward", label: "", tag_value: "s11,s21" }] } as never],
    streams: [{ id: "s_parameters", kind: "trace", channels: ["s11", "s21"] }],
  };
  it("offers the VNA views, not the trace and the waterfall, for a stream the vna.parameters tag names", () => {
    expect(viewsFor(vna, vna.streams![0]).map((view) => view.id)).toEqual([
      "vna_logmag",
      "vna_smith",
      "vna_magphase",
      "vna_vswr",
      "vna_returnloss",
      "vna_phase",
      "vna_polar",
      "vna_delay",
      "vna_time",
      "vna_trend",
    ]);
    expect(viewsFor(analyzer, analyzer.streams![0]).some((view) => view.id.startsWith("vna_"))).toBe(false);
    expect(views.length).toBe(26);
  });
  it("starts a kind with an S-parameter stream from the 2×2 preset and every other kind from one tile", () => {
    expect(startPreset(vna)).toBe("2x2");
    expect(startPreset(analyzer)).toBe("1");
    expect(startPreset(sdr)).toBe("1");
  });
});

describe("offersOf", () => {
  it("lists every stream through the first view, then through the next", () => {
    const two: SchemaJson = { streams: [{ id: "a" }, { id: "b" }, { id: "raw", kind: "iq" }] };
    expect(offersOf(two)).toEqual([
      { stream: "a", view: "trace" },
      { stream: "b", view: "trace" },
      { stream: "a", view: "waterfall" },
      { stream: "b", view: "waterfall" },
      { stream: "a", view: "noise_curve" },
      { stream: "b", view: "noise_curve" },
      { stream: "a", view: "trend" },
      { stream: "b", view: "trend" },
    ]);
    expect(offersOf({})).toEqual([]);
  });
});

describe("kindSignature", () => {
  it("is the stream kinds and the tag namespaces", () => {
    expect(kindSignature(analyzer)).toBe("trace:correction+spectrum");
    expect(kindSignature(sdr)).toBe("iq+trace:spectrum");
    expect(kindSignature({})).toBe("none:none");
  });
  it("does not depend on ids, labels or the order of the schema", () => {
    const shuffled: SchemaJson = {
      device_label: "another name",
      parameters: [...analyzer.parameters!].reverse().map((parameter) => ({ ...parameter, id: `x_${parameter.id}` })),
      streams: [{ id: "other", kind: "trace", label: "Other" }],
    };
    expect(kindSignature(shuffled)).toBe(kindSignature(analyzer));
  });
});

describe("the text of a plot without data", () => {
  it("says what the plot waits for", () => {
    expect(noDataText(false, true, { fraction: 0.256, note: "averaging" }, "waiting")).toBe("Sweeping… 26 % — averaging");
    expect(noDataText(false, true, { fraction: null, note: "" }, "")).toBe("Sweeping…");
    expect(noDataText(true, false, null, "Waiting for a trigger")).toBe("Waiting for a trigger");
    expect(noDataText(true, false, null, "")).toBe("Stopped: the plot shows data from before the last change.");
    expect(noDataText(false, false, null, "")).toBe("Stopped: press Run or Single for a sweep.");
    expect(noDataText(true, null, null, "")).toBe("Waiting for a sweep with the new settings…");
    expect(noDataText(false, true, null, "")).toBe("Waiting for the first sweep…");
  });
});
