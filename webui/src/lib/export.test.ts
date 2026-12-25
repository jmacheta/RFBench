import { describe, expect, it } from "vitest";
import { csvPlan, exportFileName, processingLines, tileCsvText, touchstonePlan, touchstoneText, xHeader, type CsvInput } from "./export";
import type { MeasureHeader } from "./measure";
import type { Axis, DecodedChannel, DecodedFrame, FrameHeader } from "./protocol";

/** A test frame: an x axis, the channels and the header fields a frame carries; the measure header when given. */
function makeFrame(x: Axis, channels: DecodedChannel[], measure?: Partial<MeasureHeader>, provenance?: Record<string, unknown>): DecodedFrame {
  const header: FrameHeader = {
    device: "sim_analyzer",
    stream: "spectrum",
    sequence: 1,
    settings_sequence: 1,
    time_start: "2026-12-18T10:00:00Z",
    time: "2026-12-18T10:00:01.5Z",
    device_sweep_count: null,
    x,
    y: null,
    channels: channels.map((channel) => ({ id: channel.id, unit: channel.unit, complex: channel.complex })),
    provenance: provenance ?? {},
    info: {},
    complete: true,
    gap: false,
    uncalibrated: false,
    overload: false,
  };
  if (measure !== undefined) {
    (header as FrameHeader & { measure?: MeasureHeader }).measure = { traces: [], markers: [], ...measure };
  }
  return { header, channels };
}

/** One real channel. */
function real(id: string, unit: string, values: number[]): DecodedChannel {
  return { id, unit, complex: false, values: Float32Array.from(values) };
}

/** One complex channel, re and im back to back. */
function complexChannel(id: string, values: number[]): DecodedChannel {
  return { id, unit: "", complex: true, values: Float32Array.from(values) };
}

/** The CSV input of a spectrum tile: one shown clear-write trace on the stream's first channel. */
function spectrumInput(frame: DecodedFrame, overrides: Partial<CsvInput> = {}): CsvInput {
  return {
    frame,
    device: "Simulated analyzer (sim)",
    stream: "spectrum",
    view: "trace",
    channels: ["trace[1]"],
    traces: [{ id: 1, source: "trace[1]", mode: "clear_write" }],
    hidden: [],
    files: {},
    shownMemories: [],
    settings: {},
    unwrap: false,
    timeDb: false,
    timeDistance: false,
    ...overrides,
  };
}

/** The CSV input of a VNA tile. */
function vnaInput(frame: DecodedFrame, overrides: Partial<CsvInput> = {}): CsvInput {
  return {
    frame,
    device: "Simulated network analyzer",
    stream: "s_parameters",
    view: "vna_logmag",
    channels: [],
    traces: [{ id: 1, source: "s11", mode: "clear_write" }],
    hidden: [],
    files: {},
    shownMemories: [],
    settings: {},
    unwrap: false,
    timeDb: false,
    timeDistance: false,
    ...overrides,
  };
}

/** The rows of a CSV text as cells: the comments dropped; the first row is the header. */
function allRows(text: string): string[][] {
  return text
    .split("\n")
    .filter((line) => line !== "" && !line.startsWith("# "))
    .map((line) => line.split(","));
}

/** The data rows of a CSV text as cells: the comments and the header row dropped. */
function dataRows(text: string): string[][] {
  return allRows(text).slice(1);
}

describe("exportFileName", () => {
  it("names the file device_stream_stamp and keeps every part filesystem-safe", () => {
    expect(exportFileName("R&S FSH20 · 55/030", "spectrum", "2026-12-18T12:34:56.789Z", "csv")).toBe("R_S_FSH20_55_030_spectrum_20261218-123456.csv");
  });

  it("stamps an unparseable time with zeros and keeps the extension", () => {
    expect(exportFileName("sim", "s_parameters", "not a time", "s2p")).toBe("sim_s_parameters_00000000-000000.s2p");
  });
});

describe("tileCsvText on a spectrum tile", () => {
  it("writes the comment block, the x grid and one column per shown trace at full precision", () => {
    const text = tileCsvText(
      spectrumInput(
        makeFrame(
          { start: 95e6, stop: 105e6, count: 3, unit: "Hz" },
          [real("trace[1]", "dBm", [-40.5, 0.1, 12.25])],
          { traces: [{ id: 1, source: "trace[1]", mode: "clear_write", average_count: 10, count: 1, sweeps: 1 }] },
          { "sweep.center": 1e8, "sweep.span": 1e7, rbw: 1e3, detector: "RMS" },
        ),
      ),
    );
    const lines = text.split("\n");
    expect(lines[0]).toBe("# device=Simulated analyzer (sim)");
    expect(lines[1]).toBe("# stream=spectrum");
    expect(lines[2]).toBe("# time=2026-12-18T10:00:01.5Z");
    expect(lines).toContain("# sweep.center=100000000");
    expect(lines).toContain("# sweep.span=10000000");
    expect(lines).toContain("# rbw=1000");
    expect(lines).toContain("# detector=RMS");
    // The shown trace's column carries its trace number: T1, the number the UI shows.
    expect(lines[7]).toBe("# T1=trace[1], clear_write");
    expect(lines[8]).toBe("frequency_Hz,T1_dBm");
    expect(lines[9]).toBe("95000000,-40.5");
    // 0.1 as a float32: the shortest text that reads back as the same float32.
    expect(lines[10]).toBe("100000000,0.1");
    expect(lines[11]).toBe("105000000,12.25");
    expect(lines[12]).toBe("");
  });

  it("heads the x column time_s in zero span", () => {
    const text = tileCsvText(spectrumInput(makeFrame({ start: 0, stop: 0.002, count: 2, unit: "s" }, [real("trace[1]", "dBm", [-40, -39])])));
    expect(text).toContain("time_s,T1_dBm");
    // −40 round-trips at one significant digit and is written −40, not −4e+1.
    expect(text).toContain("0,-40");
    expect(text).toContain("0.002,-39");
  });

  it("leaves a hidden trace out of the columns", () => {
    const text = tileCsvText(
      spectrumInput(
        makeFrame(
          { start: 0, stop: 2, count: 2, unit: "Hz" },
          [real("trace[1]", "dBm", [-40, -41]), real("trace[2]", "V", [0.5, 0.6])],
          {
            traces: [
              { id: 1, source: "trace[1]", mode: "clear_write", average_count: 10, count: 1, sweeps: 1 },
              { id: 2, source: "trace[2]", mode: "average", average_count: 4, count: 1, sweeps: 1 },
            ],
          },
        ),
        { channels: ["trace[1]", "trace[2]"], traces: [{ id: 1, source: "trace[1]", mode: "clear_write" }, { id: 2, source: "trace[1]", mode: "average" }], hidden: [1] },
      ),
    );
    expect(text).toContain("frequency_Hz,T2_V");
    expect(text).not.toContain("T1_dBm");
  });

  it("names the columns of two traces on one source by their trace numbers", () => {
    const text = tileCsvText(
      spectrumInput(
        makeFrame(
          { start: 0, stop: 2, count: 2, unit: "Hz" },
          [real("trace[1]", "dBm", [-40, -41]), real("trace[1]", "dBm", [-30, -31])],
          {
            traces: [
              { id: 1, source: "trace[1]", mode: "clear_write", average_count: 10, count: 1, sweeps: 1 },
              { id: 2, source: "trace[1]", mode: "max_hold", average_count: 10, count: 2, sweeps: 2 },
            ],
          },
        ),
        { channels: ["trace[1]"], traces: [{ id: 1, source: "trace[1]", mode: "clear_write" }, { id: 2, source: "trace[2]", mode: "max_hold" }] },
      ),
    );
    // The processor copies the source id to both traces' channels: the columns tell the traces apart by their numbers.
    expect(text).toContain("frequency_Hz,T1_dBm,T2_dBm");
    expect(dataRows(text)).toEqual([
      ["0", "-40", "-30"],
      ["2", "-41", "-31"],
    ]);
  });

  const two_traces = { traces: [1, 2].map((id) => ({ id, source: `trace[${id}]`, mode: "clear_write" as const, average_count: 10, count: 1, sweeps: 1 })) };
  const two_channels = { channels: ["trace[1]", "trace[2]"], traces: [1, 2].map((id) => ({ id, source: `trace[${id}]`, mode: "clear_write" as const, ...(id === 1 ? { math: "MEM" } : {}) })), shownMemories: [1, 2] };

  it("adds a column for each shown memory, without the ones on another axis", () => {
    const grid = { start: 0, stop: 2, count: 2, unit: "Hz" };
    const live = makeFrame(grid, [real("trace[1]", "dBm", [-40, -41]), real("trace[2]", "dBm", [-50, -51])], two_traces);
    const files = { 1: makeFrame({ ...grid, stop: 3 }, [real("trace[1]", "dBm", [-20, -21])]), 2: makeFrame(grid, [real("trace[2]", "dBm", [-30, -31])]) };
    const text = tileCsvText(spectrumInput(live, { ...two_channels, files }));
    expect(text).toContain("frequency_Hz,T1_dBm,T2_dBm,T2 mem_dBm");
    expect(dataRows(text)).toEqual([
      ["0", "-40", "-50", "-30"],
      ["2", "-41", "-51", "-31"],
    ]);
  });

  it("leaves out the memory a trace is divided by, unless the math does not apply", () => {
    const grid = { start: 0, stop: 2, count: 2, unit: "Hz" };
    const channels = [real("trace[1]", "dB", [0, 1]), real("trace[2]", "dBm", [-50, -51])];
    const files = { 1: makeFrame(grid, [real("trace[1]", "dBm", [-40, -42])]) };
    const header = (reason?: string) => ({ traces: two_traces.traces.map((entry) => (entry.id === 1 && reason !== undefined ? { ...entry, math_reason: reason } : entry)) });
    expect(allRows(tileCsvText(spectrumInput(makeFrame(grid, channels, header()), { ...two_channels, files })))[0]).toEqual(["frequency_Hz", "T1_dB", "T2_dBm"]);
    expect(allRows(tileCsvText(spectrumInput(makeFrame(grid, channels, header("the axes differ")), { ...two_channels, files })))[0]).toEqual(["frequency_Hz", "T1_dB", "T2_dBm", "T1 mem_dBm"]);
  });

  it("keeps the comment block intact when a provenance value carries a newline", () => {
    const text = tileCsvText(spectrumInput(makeFrame({ start: 0, stop: 2, count: 2, unit: "Hz" }, [real("trace[1]", "dBm", [-40, -41])], undefined, { note: "a\nb" })));
    const lines = text.split("\n");
    expect(lines).toContain("# note=a b");
    expect(lines.find((line) => line !== "" && !line.startsWith("# "))).toBe("frequency_Hz,T1_dBm");
  });
});

describe("tileCsvText on a VNA tile", () => {
  it("writes one dB column per shown channel in the format shown", () => {
    const mag05 = String(10 * Math.log10(0.25));
    const mag4 = String(10 * Math.log10(4));
    const text = tileCsvText(
      vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [1, 0, 0.5, 0]), complexChannel("s21", [2, 0, 1, 0])]), {
        channels: ["s11", "s21"],
        settings: { channel: "all" },
      }),
    );
    expect(text).toContain("frequency_Hz,S11_dB,S21_dB");
    expect(dataRows(text)).toEqual([
      ["1000000000", "0", mag4],
      ["2000000000", mag05, "0"],
    ]);
  });

  it("writes the phase in degrees, wrapped by default and the server's unwrapped when the tile unwraps", () => {
    const channels = [complexChannel("s11", [0, 1, -1, 0])];
    const axis = { start: 1e9, stop: 2e9, count: 2, unit: "Hz" };
    const wrapped = dataRows(tileCsvText(vnaInput(makeFrame(axis, channels), { view: "vna_phase", channels: ["s11"] })));
    expect(wrapped[0][1]).toBeCloseTo(90, 9);
    expect(wrapped[1][1]).toBeCloseTo(180, 9);
    const unwrapped = dataRows(tileCsvText(vnaInput(makeFrame(axis, channels, { unwrap: [[486.9, 487.2]] }), { view: "vna_phase", channels: ["s11"], unwrap: true })));
    expect(unwrapped[0][1]).toBe("486.9");
    expect(unwrapped[1][1]).toBe("487.2");
  });

  it("writes the mag + phase view as a dB and a deg column of one channel", () => {
    const mag2 = String(10 * Math.log10(2));
    const text = tileCsvText(vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 1, unit: "Hz" }, [complexChannel("s11", [1, 1])]), { view: "vna_magphase", channels: ["s11"] }));
    expect(text).toContain("frequency_Hz,S11_dB,S11_deg");
    const rows = dataRows(text);
    expect(rows[0][1]).toBe(mag2);
    expect(Number(rows[0][2])).toBeCloseTo(45, 9);
  });

  it("writes the Smith chart's raw re and im columns at full precision", () => {
    const text = tileCsvText(
      vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [0.3, 0.4, -0.5, 0.25])]), { view: "vna_smith", channels: ["s11"] }),
    );
    expect(text).toContain("frequency_Hz,S11_re,S11_im");
    // The raw float32 values as the shortest text that reads back as the same float32.
    expect(dataRows(text)).toEqual([
      ["1000000000", "0.3", "0.4"],
      ["2000000000", "-0.5", "0.25"],
    ]);
  });

  it("writes the VSWR view as one unitless column", () => {
    const text = tileCsvText(vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 1, unit: "Hz" }, [complexChannel("s11", [0.6, 0])]), { view: "vna_vswr", channels: ["s11"] }));
    const rows = allRows(text);
    expect(rows[0]).toEqual(["frequency_Hz", "S11"]);
    // (1 + 0.6) / (1 − 0.6) = 4, within the float32 rounding of 0.6.
    expect(Number(rows[1][1])).toBeCloseTo(4, 6);
  });

  it("writes the return loss view as a dB column", () => {
    const text =
      tileCsvText(vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 1, unit: "Hz" }, [complexChannel("s11", [0.6, 0])]), { view: "vna_returnloss", channels: ["s11"] }));
    const rows = allRows(text);
    expect(rows[0]).toEqual(["frequency_Hz", "S11_dB"]);
    // −20·log10(0.6) = 4.437 dB, within the float32 rounding of 0.6.
    expect(Number(rows[1][1])).toBeCloseTo(4.436975, 5);
  });

  it("writes the group delay view in ns from the server's delay header", () => {
    const text = tileCsvText(
      vnaInput(
        makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [0, 1, 0, 1])], { delay: [[1.2e-9, 2.5e-9]] }),
        { view: "vna_delay", channels: ["s11"] },
      ),
    );
    const rows = allRows(text);
    expect(rows[0]).toEqual(["frequency_Hz", "S11_ns"]);
    expect(Number(rows[1][1])).toBeCloseTo(1.2, 9);
    expect(Number(rows[2][1])).toBeCloseTo(2.5, 9);
  });

  it("writes the group delay view in ns from the browser's −dφ/dω when the frame carries no delay", () => {
    const text = tileCsvText(vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [1, 0, 1, 1])]), { view: "vna_delay", channels: ["s11"] }));
    const rows = allRows(text);
    // The phase steps 0° → 45° over 1 GHz: −45 / (360 · 1e9) s = −0.125 ns at both points.
    expect(Number(rows[1][1])).toBeCloseTo(-0.125, 9);
    expect(Number(rows[2][1])).toBeCloseTo(-0.125, 9);
  });

  it("writes the traces and the memory of the Γ-plane chart's S-parameter", () => {
    const axis = { start: 1e9, stop: 2e9, count: 1, unit: "Hz" };
    const entry = (id: number, source: string, mode: "clear_write" | "average") => ({ id, source, mode, average_count: 16, count: 1, sweeps: 1 });
    const live = makeFrame(axis, [complexChannel("s11", [1, 0]), complexChannel("s21", [0, 0]), complexChannel("s11", [0.25, 0])], { traces: [entry(1, "s11", "clear_write"), entry(2, "s21", "clear_write"), entry(5, "s11", "average")] });
    const text = tileCsvText(
      vnaInput(live, {
        view: "vna_smith",
        channels: ["s11", "s21"],
        traces: [{ id: 1, source: "s11", mode: "clear_write" }, { id: 2, source: "s21", mode: "clear_write" }, { id: 5, source: "s11", mode: "average", count: 16 }],
        files: { 1: makeFrame(axis, [complexChannel("s11", [0.5, 0.5])]), 2: makeFrame(axis, [complexChannel("s21", [1, 0])]) },
        shownMemories: [1, 2],
      }),
    );
    const rows = allRows(text);
    expect(rows[0]).toEqual(["frequency_Hz", "S11_re", "S11_im", "S11 avg 16_re", "S11 avg 16_im", "S11 mem_re", "S11 mem_im"]);
    expect(rows[1]).toEqual(["1000000000", "1", "0", "0.25", "0", "0.5", "0.5"]);
  });

  it("writes the time domain view against the server's time grid, in s or metres", () => {
    const time = {
      mode: "bandpass",
      reason: "",
      warnings: [],
      time: [0, 1e-9],
      distance: { reflection: [0, 0.15], transmission: [0, 0.3] },
      channels: [[0.5, 0.25]],
      faults: [],
    };
    const axis = { start: 1e9, stop: 2e9, count: 2, unit: "Hz" };
    const seconds = dataRows(tileCsvText(vnaInput(makeFrame(axis, [complexChannel("s11", [1, 0, 1, 0])], { time_domain: time }), { view: "vna_time", channels: ["s11"], timeDb: true })));
    expect(seconds[0]).toEqual(["0", String(20 * Math.log10(0.5))]);
    expect(seconds[1]).toEqual(["1e-9", String(20 * Math.log10(0.25))]);
    const metresText = tileCsvText(vnaInput(makeFrame(axis, [complexChannel("s11", [1, 0, 1, 0])], { time_domain: time }), { view: "vna_time", channels: ["s11"], timeDb: true, timeDistance: true }));
    expect(metresText).toContain("distance_m,S11_dB");
    const metres = dataRows(metresText);
    expect(metres[0][0]).toBe("0");
    expect(metres[1][0]).toBe("0.15");
  });

  it("writes the linear time domain column without a unit", () => {
    const time = {
      mode: "lowpass_impulse",
      reason: "",
      warnings: [],
      time: [0, 1e-9],
      distance: { reflection: [0, 0.15], transmission: [0, 0.3] },
      channels: [[0.5, 0.25]],
      faults: [],
    };
    const axis = { start: 1e9, stop: 2e9, count: 2, unit: "Hz" };
    const text = tileCsvText(vnaInput(makeFrame(axis, [complexChannel("s11", [1, 0, 1, 0])], { time_domain: time }), { view: "vna_time", channels: ["s11"] }));
    expect(text).toContain("time_s,S11");
    expect(dataRows(text)).toEqual([
      ["0", "0.5"],
      ["1e-9", "0.25"],
    ]);
  });

  it("writes the shown memory's column at the cartesian view's format", () => {
    const axis = { start: 1e9, stop: 2e9, count: 2, unit: "Hz" };
    const mag05 = String(10 * Math.log10(0.25));
    const live = makeFrame(axis, [complexChannel("s11", [1, 0, 0.5, 0])]);
    const memory = makeFrame(axis, [complexChannel("s11", [0.5, 0, 1, 0])]);
    const text = tileCsvText(vnaInput(live, { channels: ["s11"], files: { 1: memory }, shownMemories: [1] }));
    expect(allRows(text)[0]).toEqual(["frequency_Hz", "S11_dB", "S11 mem_dB"]);
    expect(dataRows(text)).toEqual([
      ["1000000000", "0", mag05],
      ["2000000000", mag05, "0"],
    ]);
  });
});

describe("touchstone", () => {
  it("plans s1p for one reflection channel and writes its raw RI, the transmissions left out", () => {
    const frame = makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [0.5, 0, 0, 0.5]), complexChannel("s21", [1, 0, 1, 0])]);
    const plan = touchstonePlan(frame);
    expect(plan.kind).toBe("s1p");
    expect(plan.reflection).toBe("s11");
    // The plan names the transmission the one-port file leaves out.
    expect(plan.leftOut).toEqual(["s21"]);
    const text = touchstoneText(frame, plan, "Simulated network analyzer");
    const lines = text.split("\n");
    expect(lines[0]).toBe("! RFBench export, S11, device Simulated network analyzer, time 2026-12-18T10:00:01.5Z");
    expect(lines[1]).toBe("# Hz S RI R 50");
    expect(lines[2]).toBe("1000000000 0.5 0");
    expect(lines[3]).toBe("2000000000 0 0.5");
    expect(lines[4]).toBe("");
  });

  it("plans s2p for all four and keeps the spec's column order whatever the frame's channels order is", () => {
    const frame = makeFrame(
      { start: 1e9, stop: 2e9, count: 1, unit: "Hz" },
      [complexChannel("s22", [11, 0]), complexChannel("s12", [12, 0]), complexChannel("s21", [21, 0]), complexChannel("s11", [1, 0])],
    );
    const plan = touchstonePlan(frame);
    expect(plan.kind).toBe("s2p");
    const text = touchstoneText(frame, plan, "dev");
    expect(text.split("\n")[2]).toBe("1000000000 1 0 21 0 12 0 11 0");
  });

  it("refuses a frame without one reflection or all four, naming the missing channels", () => {
    const axis = { start: 1e9, stop: 2e9, count: 1, unit: "Hz" };
    const onlyTransmission = touchstonePlan(makeFrame(axis, [complexChannel("s21", [1, 0])]));
    expect(onlyTransmission.kind).toBeNull();
    expect(onlyTransmission.reason).toBe("Touchstone needs one reflection channel or all four S-parameters; the frame lacks s11, s12, s22");
    const twoReflections = touchstonePlan(makeFrame(axis, [complexChannel("s11", [1, 0]), complexChannel("s22", [0, 1])]));
    expect(twoReflections.kind).toBeNull();
    expect(twoReflections.reason).toBe("Touchstone needs one reflection channel or all four S-parameters; the frame lacks s21, s12");
    const realOnly = touchstonePlan(makeFrame(axis, [real("s11", "", [1])]));
    expect(realOnly.kind).toBeNull();
    expect(realOnly.reason).toBe("Touchstone needs one reflection channel or all four S-parameters; the frame lacks s11, s21, s12, s22");
  });

  it("refuses a frame whose x axis is not Hz, naming its unit", () => {
    const seconds = touchstonePlan(makeFrame({ start: 0, stop: 2e-9, count: 1, unit: "s" }, [complexChannel("s11", [1, 0])]));
    expect(seconds.kind).toBeNull();
    expect(seconds.reason).toBe("Touchstone needs a frequency axis in Hz; the frame's x is s");
    const unitless = touchstonePlan(makeFrame({ start: 0, stop: 1, count: 1 }, [complexChannel("s11", [1, 0])]));
    expect(unitless.kind).toBeNull();
    expect(unitless.reason).toBe("Touchstone needs a frequency axis in Hz; the frame's x is unitless");
  });
});

describe("the processing lines", () => {
  it("writes a line exactly when its processing is on", () => {
    expect(processingLines({})).toEqual([]);
    expect(processingLines({ time_domain: { gate: { on: false, start: 1e-9, stop: 2e-9 } } })).toEqual([]);
    expect(processingLines({ time_domain: { gate: { on: true, start: 1e-9, stop: 2e-9 } } })).toEqual(["! time gate 1e-9..2e-9 s"]);
    const s11 = (more: object) => processingLines({ traces: [{ id: 1, source: "s11", mode: "clear_write", count: 10, ...more }] }, {}, ["s11"]);
    expect(s11({})).toEqual([]);
    expect(s11({ mode: "average", count: 7 })).toEqual(["! S11 averaging 7"]);
    expect(s11({ mode: "max_hold", math: "MEM", smoothing: 20 })).toEqual(["! S11 max_hold, math ÷ memory, smoothing 20 %"]);
  });

  it("names the exported traces only: no derived one, none of another channel", () => {
    const traces = [{ id: 1, source: "s11", mode: "average" as const, count: 7 }, { id: 2, source: "s21", mode: "average" as const, count: 8 }, { id: 5, source: "s11", mode: "average" as const, count: 9 }];
    expect(processingLines({ traces }, {}, ["s11"])).toEqual(["! S11 averaging 7"]);
  });

  it("names the port extension and the fixtures only when the frame's provenance does", () => {
    expect(processingLines({}, { port_extension: "port 1: 1e-10 s", fixtures: "port 1: de-embed pad\nx" })).toEqual([
      "! port extension port 1: 1e-10 s",
      "! fixtures port 1: de-embed pad x",
    ]);
    expect(processingLines({}, { time_gate: {} })).toEqual([]);
  });

  it("names the processing and the device on one line in the Touchstone header", () => {
    const frame = makeFrame({ start: 1e9, stop: 2e9, count: 1, unit: "Hz" }, [complexChannel("s11", [1, 0])]);
    const lines = touchstoneText(frame, touchstonePlan(frame), "dev\nname", ["! smoothing 20 %", "! averaging 7"]).split("\n");
    // The device name's newline reads as a space: a comment breaks at a newline.
    expect(lines[0]).toBe("! RFBench export, S11, device dev name, time 2026-12-18T10:00:01.5Z");
    expect(lines[1]).toBe("! smoothing 20 %");
    expect(lines[2]).toBe("! averaging 7");
    expect(lines[3]).toBe("# Hz S RI R 50");
  });
});

describe("the CSV plan", () => {
  it("plans the columns of a frame that has them", () => {
    const frame = makeFrame(
      { start: 0, stop: 2, count: 2, unit: "Hz" },
      [real("trace[1]", "dBm", [-40, -41])],
      { traces: [{ id: 1, source: "trace[1]", mode: "clear_write", average_count: 10, count: 1, sweeps: 1 }] },
    );
    const plan = csvPlan(spectrumInput(frame));
    expect(plan.reason).toBeNull();
    // The plan's columns are the data columns; the CSV text heads them with the x column.
    expect(plan.columns.map((column) => column.header)).toEqual(["T1_dBm"]);
  });

  it("names why a 2-D frame and a time view without the transform have no columns", () => {
    const flat = makeFrame({ start: 0, stop: 2, count: 2, unit: "Hz" }, [real("trace[1]", "dBm", [-40, -41])]);
    flat.header.y = { unit: "dBm", start: -100, stop: 0 };
    const twoD = csvPlan(spectrumInput(flat));
    expect(twoD.columns).toEqual([]);
    expect(twoD.reason).toBe("the frame's channels are 2-D; the plot draws no data");
    const time = csvPlan(vnaInput(makeFrame({ start: 1e9, stop: 2e9, count: 2, unit: "Hz" }, [complexChannel("s11", [1, 0])]), { view: "vna_time", channels: ["s11"] }));
    expect(time.columns).toEqual([]);
    expect(time.reason).toBe("the time domain view draws no data without the server's transform");
  });
});
describe("views of IQ and the odd columns", () => {
  const grid: Axis = { unit: "s", start: 0, stop: 1, count: 2 };
  const rows = (input: CsvInput) => tileCsvText(input).trim().split("\n").filter((line) => !line.startsWith("#"));
  const iq = makeFrame(grid, [real("i", "FS", [1, 2]), real("q", "FS", [3, 4]), real("phase", "deg", [5, 6])]);

  it("exports the channels an IQ view draws, and a constellation's points as I and Q", () => {
    expect(rows(spectrumInput(iq, { view: "iq_iq" }))).toEqual(["time_s,i_FS,q_FS", "0,1,3", "1,2,4"]);
    expect(rows(spectrumInput(iq, { view: "iq_phase" }))[0]).toBe("time_s,phase_deg");
    const cloud = makeFrame(grid, [complexChannel("iq", [1, 2, 3, 4])]);
    expect(rows(spectrumInput(cloud, { view: "iq_constellation" }))).toEqual(["time_s,i,q", "0,1,2", "1,3,4"]);
  });

  it("writes a float32 as its shortest text, a missing row as empty, and a header per axis unit", () => {
    const short = makeFrame({ unit: "m", start: 0, stop: 1, count: 3 }, [real("trace[1]", "", [Math.fround(0.1), Infinity])]);
    expect(rows(spectrumInput(short))).toEqual(["distance_m,T1", "0,0.1", "0.5,Infinity", "1,"]);
    expect([xHeader("Hz"), xHeader("s"), xHeader("m"), xHeader(""), xHeader("V")]).toEqual(["frequency_Hz", "time_s", "distance_m", "x", "x_V"]);
  });

  it("names why a plot has no columns", () => {
    expect(csvPlan(vnaInput(iq, { view: "vna_time" })).reason).toBe("the time domain view draws no data without the server's transform");
    expect(csvPlan(spectrumInput(makeFrame(grid, []), { view: "iq_iq" })).reason).toBe("the frame has no data columns");
    expect(csvPlan(spectrumInput(iq, { view: "iq_iq" })).reason).toBeNull();
  });

  it("names every kind of processing, and none that is off", () => {
    expect(processingLines({})).toEqual([]);
    expect(processingLines({ time_domain: { gate: { on: true, start: 1 } } })).toEqual([]);
  });

  it("writes NaN for a parameter a frame lacks and names an unusable time and name", () => {
    const one = makeFrame({ unit: "Hz", start: 1, stop: 1, count: 1 }, [complexChannel("s11", [0.5, -0.5])]);
    const text = touchstoneText(one, { kind: "s2p", reason: null, reflection: "", leftOut: [] }, "d");
    expect(text.trim().split("\n").at(-1)).toBe("1 0.5 -0.5 NaN NaN NaN NaN NaN NaN");
    expect(touchstonePlan(makeFrame(grid, [])).reason).toBe("Touchstone needs a frequency axis in Hz; the frame's x is s");
    expect(touchstonePlan(makeFrame({ unit: "Hz", start: 0, stop: 1, count: 2 }, [complexChannel("s11x", [0, 0])])).kind).toBeNull();
    expect(exportFileName("__a b__", "s/1", "never", "csv")).toBe("a_b_s_1_00000000-000000.csv");
    expect(exportFileName("d", "s", "2026-01-02T03:04:05Z", "csv")).toBe("d_s_20260102-030405.csv");
  });
});
