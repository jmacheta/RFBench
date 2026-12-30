import { describe, expect, it } from "vitest";
import frameFixture from "./fixtures/run_frame.json";
import profileFixture from "./fixtures/run_profile.json";
import profilesFixture from "./fixtures/run_profiles.json";
import protocolFixture from "./fixtures/run_protocol.json";
import statusFixture from "./fixtures/run_status.json";
import type { DecodedFrame } from "./protocol";
import {
  continueSteps,
  durationText,
  rbwOf,
  customCopy,
  customProfile,
  headline,
  limitRows,
  parseProfile,
  pickProfile,
  plannedRun,
  profileText,
  repeatSteps,
  resultFrame,
  resultRange,
  rowLimits,
  rowSteps,
  runArt,
  runCsv,
  runPoints,
  runSpan,
  startParams,
  stepProgress,
  stepRows,
  stepSpan,
  stepText,
  verdictText,
  withProfile,
  type Profile,
  type ProfileStep,
  type RunFields,
  type RunPlan,
  type RunStatus,
} from "./run";

const runs = statusFixture.map((event) => event.run as unknown as RunStatus);
const [starting, running, stopped, failing, partial, broken] = runs;
const profile = profileFixture as unknown as Profile;
const form = profilesFixture.fields as unknown as RunFields; // as `run.profiles` sends it

/** What is empty is not sent. */
const bare = (value: unknown): unknown => JSON.parse(JSON.stringify(value, (_key, part: unknown) => (part === null || part === "" ? undefined : part)));

describe("the strip", () => {
  it("says where the run is", () => {
    expect(headline(starting)).toBe("Custom · step 1 of 5");
    expect(headline(running)).toBe("Custom · step 4 of 5 · 0:12 left");
    expect(headline(stopped)).toBe("Custom · stopped");
    expect(headline(failing)).toBe("Custom · done · FAIL");
    expect(headline(partial)).toBe("Custom · done · PASS, 2 of 3 ranges");
    expect(headline(broken)).toBe("Custom · failed: sim_1 did not take rbw: not writable now");
    expect(headline({ ...running, state: "stopping" })).toBe("Custom · stopping");
    expect(headline({ ...failing, passed: null })).toBe("Custom · done · no verdict");
  });

  it("says a step's state by word, with its margin", () => {
    expect(running.steps.map((step) => stepText(running, step))).toEqual([
      { text: "−40.0 dBm", tone: "done" },
      { text: "PASS 16.00 dB", tone: "pass" },
      { text: "PASS 31.20 dB", tone: "pass" },
      { text: "sweep 4/10", tone: "run" },
      { text: "waiting", tone: "wait" },
    ]);
    expect(stepText(failing, failing.steps[3])).toEqual({ text: "FAIL −7.98 dB", tone: "fail" });
    expect(stepText(partial, partial.steps[3])).toEqual({ text: "off", tone: "wait" });
    expect(stepText(partial, partial.steps[4])).toEqual({ text: "measured", tone: "done" });
    expect(stepProgress(running.steps[3])).toBe(0.4);
    expect(stepProgress(running.steps[1])).toBe(0);
  });

  it("never writes NaN, undefined or a negative zero", () => {
    const said = JSON.stringify(runs.map((run) => [headline(run), verdictText(run), run.steps.map((step) => stepText(run, { ...step, margin: -0.001 })), runCsv(run, "sim", "now")]));
    expect(said).not.toMatch(/NaN|undefined|−0\.00|null/);
  });

  it("shows a plan before its start, and what each button asks", () => {
    const plan: RunPlan = { profile, inputs: { carrier: 1e8 }, off: ["low"] };
    const planned = plannedRun(plan);
    expect(headline(planned)).toBe("Custom · 4 steps");
    expect(planned.steps.map((step) => [step.name, step.state])).toEqual([["Carrier", "waiting"], ["Near", "waiting"], ["30–80 MHz", "off"], ["150–350 MHz", "waiting"], ["Final", "waiting"]]);
    expect(startParams("spectrum", plan)).toEqual({ stream: "spectrum", profile, inputs: { carrier: 1e8 }, steps: ["power", "near", "high", "final"], start: undefined, stop: undefined });
    expect(startParams("spectrum", { ...plan, off: [] }).steps).toBeUndefined();
    expect(continueSteps(stopped, [])).toBeUndefined();
    expect(continueSteps(stopped, ["high"])).toEqual(["final"]);
    expect(repeatSteps(running, "high")).toEqual(["high", "final"]);
  });
});

it("sends only what was typed: the server has the defaults", () => {
  const inputs: Profile["inputs"] = [{ id: "width", label: "Width", kind: "number", default: 2e5 }];
  const plan: RunPlan = { profile: { ...customProfile({ start: 0, stop: 1 }), inputs }, inputs: {}, off: [] };
  expect(startParams("spectrum", plan).inputs).toEqual({});
});

it("words the time and takes the suggested RBW until one is chosen", () => {
  expect([null, undefined, 0.2, 40, 59.6, 250, 4800].map(durationText)).toEqual(["", "", "≈ 1 s", "≈ 40 s", "≈ 1 min", "≈ 4 min", "≈ 1 h 20 min"]);
  const plan: RunPlan = { profile: customProfile({ start: 0, stop: 1 }), inputs: {}, off: [] };
  const estimate = { steps: [], seconds: 10, single: { seconds: 9, rbw_hz: 10e3 }, suggested: "single" as const };
  expect([rbwOf(plan, null), rbwOf(plan, estimate), rbwOf({ ...plan, rbw: "profile" }, estimate)]).toEqual(["profile", "single", "profile"]);
  expect(startParams("spectrum", { ...plan, rbw: "single" }).rbw).toBe("single");
});

it("draws the planned limit line grey from what the plan alone says", () => {
  const inputs: Profile["inputs"] = [
    { id: "carrier", label: "Carrier", kind: "number" },
    { id: "width", label: "Width", kind: "number", default: 1e5 },
  ];
  const limits: Profile["limits"] = [
    { start: 1e6, stop: 3e6, from: "zero", level: -36, unit: "dBm" },
    { start: { widths: 1, at_least: 2e5 }, stop: { widths: 5 }, from: "carrier", level: -20, level_stop: -30, unit: "dBm" },
    { start: 0, stop: 1e6, level: -40, unit: "dBc" },
  ];
  const profile: Profile = { ...customProfile({ start: 0, stop: 1 }), inputs, limits };
  const piece = (from: number, to: number, y: number, y2: number) => ({ from, to, y, y2, step: "", state: null });
  expect(plannedRun({ profile, inputs: { carrier: 1e7 }, off: [] }).limits).toEqual([
    piece(1e6, 3e6, -36, -36),
    piece(9.5e6, 9.8e6, -30, -20),
    piece(10.2e6, 10.5e6, -20, -30),
  ]);
  // clipped to the overall range, the level follows the slope; no carrier, no windows around it
  expect(plannedRun({ profile, inputs: { carrier: 1e7 }, off: [], start: 2e6, stop: 9.65e6 }).limits).toEqual([piece(2e6, 3e6, -36, -36), piece(9.5e6, 9.65e6, -30, -25)]);
  expect(plannedRun({ profile, inputs: {}, off: [] }).limits).toEqual([piece(1e6, 3e6, -36, -36)]);
});

describe("the result plot", () => {
  it("holds the limit line, the running window and the emissions", () => {
    const art = runArt(running);
    expect(art.segments).toHaveLength(4);
    expect(art.segments![0]).toEqual({ from: 98e6, to: 99.5e6, y: -90, y2: -80, state: "close" });
    expect(art.segments!.map((segment) => segment.state)).toEqual(["close", "close", "pass", "fail"]);
    expect(art.segments![3].label).toBe("Limit");
    expect(art.bands).toEqual([{ from: 150e6, to: 350e6 }]);
    expect(runArt(stopped).bands).toEqual([]);
    expect(runPoints(running).map(({ x, y, final, fail }) => [x, y, final, fail])).toEqual([[200e6, -28, false, true], [300e6, -38.5, false, false]]);
    expect(runPoints(failing).map((point) => point.final)).toEqual([true, true]);
    expect(stepSpan(running.steps[1])).toEqual({ start: 98e6, stop: 102e6 });
    expect(stepSpan(running.steps[4])).toBeNull();
  });

  it("has its whole axis from the start, with gaps where nothing is measured", () => {
    expect(runSpan(starting)).toEqual([30e6, 350e6]);
    const empty = resultFrame(null, starting, "sim_1", "spectrum.run", "trace[1]")!;
    expect(empty.header.x.points).toEqual([30e6, 350e6]);
    expect(empty.channels[0].unit).toBe("dBm");
    expect(Array.from(empty.channels[0].values)).toEqual([NaN, NaN]);
    const whole: DecodedFrame = { header: frameFixture.header as unknown as DecodedFrame["header"], channels: [{ id: "trace[1]", unit: "dBm", complex: false, values: Float32Array.from(frameFixture.y, (value) => value ?? NaN) }] };
    expect(resultFrame(whole, running, "sim_1", "spectrum.run", "trace[1]")).toBe(whole);
    const short: DecodedFrame = { header: { ...whole.header, x: { unit: "Hz", points: [100e6, 101e6] } }, channels: [{ ...whole.channels[0], values: Float32Array.of(-50, -60) }] };
    const padded = resultFrame(short, running, "sim_1", "spectrum.run", "trace[1]")!;
    expect(padded.header.x.points).toEqual([30e6, 100e6, 101e6, 350e6]);
    expect(Array.from(padded.channels[0].values)).toEqual([NaN, -50, -60, NaN]);
  });

  it("holds its level axis: it grows and never shrinks", () => {
    const first = resultRange(null, starting, [-105, NaN])!;
    expect(first).toEqual({ min: -120, max: -20 });
    expect(resultRange(first, starting, [-80, -70])).toEqual(first);
    expect(resultRange(first, starting, [-12])).toEqual({ min: -120, max: 0 });
    expect(resultRange(null, { ...starting, limits: [] }, [])).toBeNull();
  });
});

describe("the profile", () => {
  it("comes back from the rows of its tables", () => {
    expect(bare(rowSteps(stepRows(profile.steps, form.steps), form.steps))).toEqual(bare(profile.steps));
    expect(bare(rowLimits(limitRows(profile.limits, form.limits), form.limits))).toEqual(bare(profile.limits));
  });

  const steps: ProfileStep[] = [
    { id: "low", action: "sweep", start: { input: "band_start" }, stop: { widths: 10, at_least: 500e3 }, from: "carrier", exclude: { from: "carrier", widths: 2.5 }, conditions: { rbw: { widths: 0.02, at_least: 100 }, trace_mode: { input: "trace" } } } as ProfileStep,
    { id: "obw", action: "obw", start: 0, stop: { widths: 1 }, from: "carrier", percent: 99, inside: "width", min_width: { widths: 0.8 } } as ProfileStep,
    { id: "six", action: "obw", start: 0, stop: { widths: 1 }, from: "carrier", down_db: 6, min_width: 500e3 } as ProfileStep,
    { id: "final", action: "remeasure", within: 6, on_above: -26, conditions: { zero_span: true } } as ProfileStep,
  ];
  const limits = [{ start: 0, stop: { widths: 1 }, level: -13, unit: "dBm", bandwidth: { widths: 0.7 }, or_dbc: -70 } as unknown as Profile["limits"][number]];

  it("has a column for each key, and says in words only what is an input", () => {
    const rows = stepRows(steps, form.steps);
    expect([rows[0].start, rows[0]["stop.widths"], rows[0].stop, rows[0]["conditions.rbw.widths"], rows[0]["conditions.rbw"], rows[0]["exclude.widths"], rows[0]["conditions.trace_mode"]]).toEqual(["input band_start", 10, 500e3, 0.02, 100, 2.5, "input trace"]);
    expect(rows.map((row) => Object.keys(JSON.parse(String(row.kept)) as { words: object }).sort())).toEqual(rows.map(() => ["id", "words"]));
    expect(Object.keys((JSON.parse(String(rows[0].kept)) as { words: object }).words)).toEqual(["start", "conditions.trace_mode"]);
    const limit = limitRows(limits, form.limits)[0];
    expect([limit["bandwidth.widths"], limit.or_dbc, limit.kept]).toEqual([0.7, -70, undefined]);
    expect(rowSteps(rows, form.steps)).toEqual(steps);
    expect(rowLimits(limitRows(limits, form.limits), form.limits)).toEqual(limits);
    // An edit changes its own field alone.
    expect(rowSteps([{ ...rows[0], "conditions.rbw": 1000 }], form.steps)[0]).toEqual({ ...steps[0], conditions: { ...steps[0].conditions, rbw: { widths: 0.02, at_least: 1000 } } });
    expect(rowLimits([{ ...limit, level: -36 }], form.limits)[0]).toEqual({ ...limits[0], level: -36 });
  });

  it("leaves out what belongs to another action", () => {
    const [row] = stepRows(steps.slice(1, 2), form.steps);
    expect(rowSteps([{ ...row, action: "sweep" }], form.steps)[0]).toEqual({ id: "obw", action: "sweep", start: 0, stop: { widths: 1 }, from: "carrier" });
  });

  it("names a planned step from any edge, and an occupied bandwidth by its width", () => {
    const planned = plannedRun({ profile: { ...profile, steps }, inputs: {}, off: [] }, form.steps);
    expect(planned.steps.map((step) => step.name)).toEqual(["input band_start–10 × width, ≥ 500 kHz", "Occupied bandwidth", "Occupied bandwidth", "Remeasure"]);
    const measured = { ...planned.steps[1], state: "measured" as const, value: 12.5e3 };
    expect(stepText(planned, measured).text).toBe("12.5 kHz");
    expect(stepText(planned, { ...measured, passed: false, margin: -3 }).text).toBe("FAIL 12.5 kHz");
  });

  it("gives a copied step an id of its own", () => {
    const rows = stepRows(profile.steps.slice(0, 1), form.steps);
    expect(rowSteps([...rows, ...rows], form.steps).map((step) => step.id)).toEqual(["power", "s1"]);
  });

  it("reads its own export and says why a file is none", () => {
    expect(parseProfile(profileText(customCopy(profile)))).toEqual(customCopy(profile));
    // A file is nobody's standard: its limits may have been changed.
    const claimed = { ...profile, id: "en_x", standard: "EN X", version: "1", test: "Spurious" };
    expect(parseProfile(profileText(claimed))).toEqual(customCopy(profile));
    expect(parseProfile("{")).toBe("the file is not JSON");
    expect(parseProfile('{"steps":[]}')).toBe("the file is not a profile: it needs inputs, limits and steps");
    expect(parseProfile('{"inputs":[],"limits":[],"steps":[null]}')).toMatch(/not a profile/);
  });

  it("is what the server's requests take", () => {
    const start = protocolFixture[0].request.params as { profile: Profile };
    expect(Object.keys(startParams("spectrum", { profile: start.profile, inputs: {}, off: [] }))).toEqual(expect.arrayContaining(["stream", "profile", "inputs"]));
  });
});

it("writes the run as CSV", () => {
  const lines = runCsv(running, "sim", "now").split("\n");
  expect(lines.slice(0, 6)).toEqual(["# device=sim", "# title=Custom", "# time=now", "# unit=dBm", "# state=running", "# verdict=none"]);
  expect(lines).toContain("# warning=150–350 MHz: noise less than 12 dB below the limit");
  expect(lines).toContain("150–350 MHz,running,,-8,200000000,-28,-36,-8,prescan,2");
  expect(lines).toContain("Near,measured,PASS,16,,,,,,");
});

describe("the profiles of the standards", () => {
  const profiles = profilesFixture.profiles as unknown as Profile[];

  it("picks the newest version and keeps the test's name across versions", () => {
    expect(pickProfile(profiles, "EN 300 220-2")).toMatchObject({ version: "V3.3.1 (2025-03)", test: "Spurious, transmit" });
    expect(pickProfile(profiles, "EN 300 220-2", "V3.1.1 (2017-02)", "Band edge")).toMatchObject({ version: "V3.1.1 (2017-02)", test: "Band edge" });
    // a test the version does not have
    expect(pickProfile(profiles, "EN 300 220-2", "V3.3.1 (2025-03)", "Adjacent channel power, OCW below 20 kHz")?.test).toBe("Spurious, transmit");
    expect(pickProfile(profiles, "none")).toBeUndefined();
  });

  it("keeps what was typed for the inputs the next profile asks for", () => {
    const transmit = pickProfile(profiles, "EN 300 220-2")!;
    const plan = { profile: transmit, inputs: { carrier: 1e8, width: 2e5 }, off: ["9k"], start: 1e6 };
    const receive = pickProfile(profiles, "EN 300 220-2", undefined, "Spurious, receive")!;
    expect(withProfile(plan, receive)).toEqual({ profile: receive, inputs: {}, off: [], start: 1e6, stop: undefined });
    expect(withProfile(plan, transmit).inputs).toEqual({ carrier: 1e8, width: 2e5 });
  });

  it("copies to Custom with its steps, limits and sources", () => {
    const copy = customCopy(pickProfile(profiles, "EN 300 220-2")!);
    expect(plannedRun({ profile: copy, inputs: {}, off: [] }).title).toBe("Custom");
    expect([copy.standard, copy.version, copy.limits[0].source, copy.steps[0].source]).toEqual(["", "", "Table 5", "Tables 27, 28"]);
  });

  // every shipped profile is shown by the strip and the tables, and its tables give it back unchanged
  it.each(profiles)("$standard $version $test", (profile) => {
    const planned = plannedRun({ profile, inputs: { carrier: 868e6, width: 25e3, band_start: 863e6, band_stop: 870e6 }, off: [] });
    expect(planned.title).toBe(`${profile.standard} ${profile.version} ${profile.test}`);
    expect(JSON.stringify([planned.steps.map((step) => step.name), planned.limits, stepRows(profile.steps, form.steps), limitRows(profile.limits, form.limits)])).not.toMatch(/NaN|undefined|\[object/);
    expect(rowSteps(stepRows(profile.steps, form.steps), form.steps)).toEqual(profile.steps);
    expect(rowLimits(limitRows(profile.limits, form.limits), form.limits)).toEqual(profile.limits);
  });
});
