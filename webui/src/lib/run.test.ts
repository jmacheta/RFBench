import { describe, expect, it } from "vitest";
import frameFixture from "./fixtures/run_frame.json";
import profileFixture from "./fixtures/run_profile.json";
import protocolFixture from "./fixtures/run_protocol.json";
import statusFixture from "./fixtures/run_status.json";
import type { DecodedFrame } from "./protocol";
import {
  continueSteps,
  headline,
  limitRows,
  limit_table,
  parseProfile,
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
  step_table,
  verdictText,
  type Profile,
  type RunPlan,
  type RunStatus,
} from "./run";
import { parseTable, tableText } from "./table";

const runs = statusFixture.map((event) => event.run as unknown as RunStatus);
const [starting, running, stopped, failing, partial, broken] = runs;
const profile = profileFixture as unknown as Profile;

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
    expect(running.steps.map((step) => stepText(step, running.unit))).toEqual([
      { text: "−40.0 dBm", tone: "done" },
      { text: "PASS 16.00 dB", tone: "pass" },
      { text: "PASS 31.20 dB", tone: "pass" },
      { text: "sweep 4/10", tone: "run" },
      { text: "waiting", tone: "wait" },
    ]);
    expect(stepText(failing.steps[3], "dBm")).toEqual({ text: "FAIL −7.98 dB", tone: "fail" });
    expect(stepText(partial.steps[3], "dBm")).toEqual({ text: "off", tone: "wait" });
    expect(stepText(partial.steps[4], "dBm")).toEqual({ text: "measured", tone: "done" });
    expect(stepProgress(running.steps[3])).toBe(0.4);
    expect(stepProgress(running.steps[1])).toBe(0);
  });

  it("never writes NaN, undefined or a negative zero", () => {
    const said = JSON.stringify(runs.map((run) => [headline(run), verdictText(run), run.steps.map((step) => stepText({ ...step, margin: -0.001 }, run.unit)), runCsv(run, "sim", "now")]));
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

describe("the result plot", () => {
  it("holds the limit line, the running window and the emissions", () => {
    const art = runArt(running);
    expect(art.segments).toHaveLength(4);
    expect(art.segments![0]).toEqual({ from: 98e6, to: 99.5e6, y: -90, y2: -80 });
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
  it("comes back from the rows of its tables, also through a file", () => {
    expect(bare(rowSteps(stepRows(profile.steps)))).toEqual(bare(profile.steps));
    expect(bare(rowLimits(limitRows(profile.limits)))).toEqual(bare(profile.limits));
    for (const format of ["json", "csv"] as const) {
      const steps = parseTable(step_table, tableText(step_table, stepRows(profile.steps), format));
      const limits = parseTable(limit_table, tableText(limit_table, limitRows(profile.limits), format));
      // The file has no ids: they are given again.
      expect(bare(rowSteps(steps as never).map(({ id: _id, ...step }) => step))).toEqual(bare(profile.steps.map(({ id: _id, ...step }) => step)));
      expect(bare(rowLimits(limits as never))).toEqual(bare(profile.limits));
    }
  });

  it("gives a copied step an id of its own", () => {
    const rows = stepRows(profile.steps.slice(0, 1));
    expect(rowSteps([...rows, ...rows]).map((step) => step.id)).toEqual(["power", "s1"]);
  });

  it("reads its own export and says why a file is none", () => {
    expect(parseProfile(profileText(profile))).toEqual(profile);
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
