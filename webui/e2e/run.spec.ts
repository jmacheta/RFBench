import { expect, test, type Page } from "@playwright/test";
import { readFileSync } from "node:fs";
import { card, limitColorsAt, openGroup, openSim, OwnServer, writeSettings } from "./helpers";

// A run over several steps on the sim: the tone at 100 MHz, −40 dBm, its harmonics 20 dB below. The step strip, Live and
// Result, the limit line and the marks, the panel's table, stop, continue, repeat and reload.

const server = new OwnServer(19280);
const address = "sim:analyzer";

const profile = (sweeps: number) => ({
  inputs: [{ id: "carrier", label: "Carrier", kind: "number", unit: "hz", optional: true }],
  limits: [
    { start: 150e6, stop: 250e6, from: "zero", level: -65, unit: "dBm" },
    { start: 250e6, stop: 350e6, from: "zero", level: -50, unit: "dBm" },
  ],
  steps: [
    { id: "low", action: "sweep", start: 150e6, stop: 250e6, from: "zero", conditions: { rbw: 100e3, detector: "peak", trace_mode: "max_hold", sweeps } },
    { id: "high", action: "sweep", start: 250e6, stop: 350e6, from: "zero", conditions: { rbw: 100e3, detector: "peak", trace_mode: "max_hold", sweeps } },
    { id: "final", action: "remeasure", within: 6, conditions: { detector: "rms", trace_mode: "clear_write" } },
  ],
});

interface Status {
  state: string;
  unit: string;
  steps: { id: string; name: string; state: string; passed: boolean | null; margin: number | null }[];
  limits: { from: number; to: number; state: string | null }[];
  emissions: { x: number; level: number; margin: number; stage: string }[];
}

test.describe.configure({ mode: "serial" });
test.use({ baseURL: server.base, viewport: { width: 1920, height: 1000 } });

let page: Page;
let status: Status | null = null;
const problems: string[] = [];

const strip = () => page.getByRole("region", { name: "Run", exact: true });
const field = (step: string) => strip().locator(`[data-step="${step}"]`);
const headline = () => page.getByTestId("run-headline");
const action = () => strip().locator(".head button");
const plot = () => page.locator('section[aria-label="Tile 1"] .plot-canvas');
const data = (name: string) => plot().getAttribute(`data-${name}`);
const points = async (name: string): Promise<number[][]> => ((await data(name)) || "").split(";").filter((part) => part !== "").map((part) => part.split(",").map(Number));
const idle = async (state: string) => expect.poll(() => status?.state, { timeout: 60_000 }).toBe(state);

async function load(sweeps: number): Promise<void> {
  await page.getByLabel("Profile file").setInputFiles({ name: "profile.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(profile(sweeps))) });
  await expect(strip().locator("li")).toHaveCount(3);
}

/** The boxes of the strip and the plot at every animation frame until `done` is called; each different set once. */
async function watchGeometry(): Promise<() => Promise<string[]>> {
  await page.evaluate(() => {
    const seen = new Set<string>();
    const held = window as unknown as { geometry: Set<string>; watching: boolean };
    held.geometry = seen;
    held.watching = true;
    const sample = (): void => {
      const boxes = [...document.querySelectorAll(".run-strip, .run-strip .head, .run-strip .head button, .run-strip li, .run-strip .step, .tile .plot-canvas")].map((element) => {
        const box = element.getBoundingClientRect();
        return [box.x, box.y, box.width, box.height].map((value) => Math.round(value)).join(" ");
      });
      seen.add(boxes.join("|"));
      if (held.watching) {
        requestAnimationFrame(sample);
      }
    };
    sample();
  });
  return () =>
    page.evaluate(() => {
      const held = window as unknown as { geometry: Set<string>; watching: boolean };
      held.watching = false;
      return [...held.geometry];
    });
}

test.beforeAll(async ({ browser }) => {
  await server.start();
  page = await browser.newPage({ viewport: { width: 1920, height: 1000 }, baseURL: server.base });
  page.on("pageerror", (error) => problems.push(error.message));
  page.on("websocket", (socket) =>
    socket.on("framereceived", ({ payload }) => {
      if (typeof payload === "string" && payload.includes('"run.status"')) {
        status = (JSON.parse(payload) as { params: { run: Status | null } }).params.run;
      }
    }),
  );
  await openSim(page);
  const [device] = await server.open(address);
  await writeSettings(server, device, [["tone.harmonics", -20]]);
  await openGroup(page, "Standards", card(page, address));
  await page.getByLabel("Standard", { exact: true }).selectOption("run");
  await load(10);
});
test.afterAll(async () => {
  await page.close();
  await server.stop();
  expect(problems).toEqual([]);
});

test("before the start a click switches a step off and on, also by keyboard", async () => {
  await expect(headline()).toHaveText("Custom · 3 steps");
  await expect(action()).toHaveText("Start");
  await field("high").click();
  await expect(field("high")).toContainText("off");
  await expect(field("high")).toHaveAttribute("aria-pressed", "false");
  await expect(headline()).toHaveText("Custom · 2 steps");
  await field("high").focus();
  await page.keyboard.press("Enter");
  await expect(field("high")).toContainText("waiting");
});

/** The canvas pixel of the middle of each drawn piece of the limit line. */
const middles = async (): Promise<{ x: number; y: number }[]> => (await points("segments")).map(([x1, y1, x2, y2]) => ({ x: (x1 + x2) / 2, y: (y1 + y2) / 2 }));

test("the planned limit line is grey before the start", async () => {
  await page.getByRole("button", { name: "Result", exact: true }).click();
  await expect(plot()).toHaveAttribute("data-limit-states", "none,none");
  for (const at of await middles()) {
    await expect.poll(() => limitColorsAt(plot(), at)).toEqual(["none"]);
  }
  await page.getByRole("button", { name: "Live", exact: true }).click();
});

test("the strip keeps its geometry through a whole run and the tile shows the result", async () => {
  await load(20);
  await action().click();
  await expect(plot()).toHaveAttribute("data-stream", "spectrum.run");
  await expect(action()).toHaveText("Stop");
  const geometry = await watchGeometry();
  await idle("done");
  await expect(headline()).toContainText("done · FAIL");
  // The button's place stays when there is nothing to stop or continue.
  expect(await geometry()).toHaveLength(1);
});

test("the values on screen are those of run.status", async () => {
  const run = status!;
  const margin = (value: number): string => value.toFixed(2).replace("-", "−");
  for (const step of run.steps) {
    if (step.passed !== null) {
      await expect(field(step.id)).toContainText(`${step.passed ? "PASS" : "FAIL"} ${margin(step.margin!)} dB`);
    }
  }
  expect(run.steps.find((step) => step.id === "low")!.passed).toBe(false);
  expect(run.steps.find((step) => step.id === "high")!.passed).toBe(true);
  const rows = page.getByTestId("run-emission");
  await expect(rows).toHaveCount(run.emissions.length);
  for (const emission of run.emissions) {
    await expect(rows.filter({ hasText: margin(emission.margin) })).toContainText(emission.level.toFixed(1).replace("-", "−"));
  }
  // The sim's second harmonic: 20 dB below the tone.
  const second = run.emissions.find((emission) => Math.abs(emission.x - 200e6) < 1e6)!;
  expect(Math.abs(second.level + 60)).toBeLessThan(1);
  await expect(page.getByTestId("run-verdict")).toHaveText("FAIL");
});

test("the limit line spans the result and each mark stands on its side of it", async () => {
  await expect(plot()).toHaveAttribute("data-log-x", "window");
  const lines = await points("segments");
  expect(lines).toHaveLength(2);
  const marks = await points("point-pos");
  expect(marks).toHaveLength(status!.emissions.length);
  for (const [index, [x, y]] of marks.entries()) {
    const line = lines.find(([from, , to]) => x >= from && x <= to)!;
    expect(y < line[1]).toBe(status!.emissions[index].margin < 0);
  }
});

test("each piece of the limit line has the colour of its state", async () => {
  const states = status!.limits.map((limit) => limit.state ?? "none");
  expect(states).toContain("fail");
  expect(states).toContain("pass");
  await expect(plot()).toHaveAttribute("data-limit-states", states.join());
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    for (const [index, at] of (await middles()).entries()) {
      await expect.poll(() => limitColorsAt(plot(), at), `${scheme}, piece ${index}`).toContain(states[index]);
    }
    await page.screenshot({ path: `test-results/run-done-${scheme}.png` });
  }
  await page.emulateMedia({ colorScheme: "light" });
});

test("a field zooms to its step, Live and Result switch, and the CSV holds the run", async () => {
  const whole = Number(await data("x-max")) - Number(await data("x-min"));
  await field("low").click();
  await expect.poll(async () => Number(await data("x-max")) - Number(await data("x-min"))).toBeLessThan(whole / 1.5);
  await page.getByRole("button", { name: "Reset zoom" }).click();
  await page.getByRole("button", { name: "Live", exact: true }).click();
  await expect(plot()).toHaveAttribute("data-stream", "spectrum");
  await expect(strip()).toBeVisible();
  await field("low").click();
  await expect(plot()).toHaveAttribute("data-stream", "spectrum.run");
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Export CSV", exact: true }).click();
  const csv = readFileSync(await (await download).path(), "utf8");
  expect(csv).toContain("# verdict=FAIL");
  expect(csv).toContain("step,state,verdict,margin_dB,frequency_Hz,level,limit,emission_margin_dB,stage,harmonic");
});

test("the menu measures a step again and switches one off for the next start", async () => {
  await field("high").focus();
  await page.keyboard.press("Shift+F10");
  await page.getByRole("menuitem", { name: "Measure again" }).click();
  await expect.poll(() => status?.state).toBe("running");
  await idle("done");
  await expect(field("low")).toContainText("FAIL");
  await field("low").click({ button: "right" });
  await page.getByRole("menuitem", { name: "Switch off" }).click();
  await action().or(page.getByRole("button", { name: "Start", exact: true }).last()).first().waitFor();
  await page.getByRole("button", { name: "Start", exact: true }).last().click();
  await expect.poll(() => status?.steps.find((step) => step.id === "low")?.state).toBe("off");
  await idle("done");
  await expect(field("low")).toContainText("off");
  await expect(headline()).toContainText("PASS");
  await field("low").click({ button: "right" });
  await page.getByRole("menuitem", { name: "Switch on" }).click();
});

test("a run goes on over a reload, stops and continues", async () => {
  await load(400);
  await page.getByRole("button", { name: "Start", exact: true }).last().click();
  await expect(field("low")).toContainText("sweep");
  await page.reload();
  await expect(strip().locator("li")).toHaveCount(3);
  await expect(action()).toHaveText("Stop");
  await expect(plot()).toHaveAttribute("data-stream", "spectrum.run");
  await expect(plot()).toHaveAttribute("data-x-unit", "MHz");
  await page.screenshot({ path: "test-results/run-under-way.png" });
  await action().click();
  await idle("stopped");
  await expect(headline()).toContainText("stopped");
  await expect(action()).toHaveText("Continue");
  await action().click();
  await expect.poll(() => status?.state).toBe("running");
  await action().click();
  await idle("stopped");
});

test("a finished run goes into the PNG with its table", async () => {
  await openGroup(page, "Standards", card(page, address));
  await load(10);
  await page.getByRole("button", { name: "Start", exact: true }).last().click();
  await expect.poll(() => status?.state).toBe("running");
  await idle("done");
  await page.getByRole("button", { name: "Export tile 1" }).click();
  await page.getByRole("button", { name: "Export PNG of tile 1" }).click();
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Save PNG" }).click();
  await (await download).saveAs("test-results/run-export.png");
});

for (const width of [1920, 1280, 800]) {
  for (const scheme of ["light", "dark"] as const) {
    test(`the strip and the panel fit at ${width} px, ${scheme}`, async () => {
      await page.setViewportSize({ width, height: width > 1000 ? 1000 : 900 });
      await page.emulateMedia({ colorScheme: scheme });
      await openGroup(page, "Standards", card(page, address));
      await expect(strip()).toBeVisible();
      const overflow = await page.evaluate(() => {
        const run = document.querySelector(".run-strip")!.getBoundingClientRect();
        const tile = document.querySelector(".tile")!.getBoundingClientRect();
        const cut = [...document.querySelectorAll<HTMLElement>(".run-strip .step, .result td, .result th")].filter((element) => element.scrollHeight > element.clientHeight + 1).map((element) => element.textContent);
        return { page: document.documentElement.scrollWidth - window.innerWidth, strip: run.right - tile.right, cut };
      });
      expect(overflow.page).toBeLessThanOrEqual(0);
      expect(overflow.strip).toBeLessThanOrEqual(0);
      expect(overflow.cut).toEqual([]);
      await page.screenshot({ path: `test-results/run-${width}-${scheme}.png` });
    });
  }
}

// Widths, an input in a condition, exclude, or_dbc and obw: the tables show them, keep them, and the server takes them.
const standard = {
  inputs: [
    { id: "carrier", label: "Carrier", kind: "number", unit: "Hz", default: 100e6 },
    { id: "width", label: "Channel width", kind: "number", unit: "Hz", default: 200e3 },
    { id: "trace", label: "Trace", kind: "choice", default: "max_hold", options: [{ value: "max_hold", label: "Max hold" }, { value: "average", label: "Average" }] },
  ],
  limits: [{ start: 150e6, stop: 250e6, from: "zero", level: -13, unit: "dBm", or_dbc: -70, bandwidth: { widths: 0.5 } }],
  steps: [
    { id: "power", action: "power", start: 0, stop: { widths: 0.5 }, from: "carrier", conditions: { rbw: 3000, detector: "rms", trace_mode: "average", sweeps: 2 } },
    { id: "occupied", name: "OBW", action: "obw", start: 0, stop: { widths: 1 }, from: "carrier", inside: "width", conditions: { rbw: { widths: 0.01, at_least: 1000 }, detector: "rms", trace_mode: { input: "trace" }, sweeps: 2 } },
    { id: "away", action: "sweep", start: 150e6, stop: 250e6, from: "zero", exclude: { from: "carrier", widths: 2.5 }, conditions: { rbw: 100e3, detector: "peak", trace_mode: { input: "trace" }, sweeps: 2 } },
  ],
};

test("a profile with widths, inputs and an occupied bandwidth runs", async () => {
  await openGroup(page, "Standards", card(page, address));
  await page.getByLabel("Profile file").setInputFiles({ name: "profile.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(standard)) });
  await page.getByLabel("Trace of the run").selectOption("average");
  await page.getByRole("button", { name: "Steps…" }).click();
  const steps = page.getByRole("dialog");
  await expect(steps.getByLabel("Step 2 rbw in widths")).toHaveValue("0.01");
  await expect(steps.getByLabel("Step 2 rbw", { exact: true })).toHaveValue("1 kHz");
  // A rare column shows where a row uses it, the others on demand; one of another action is greyed.
  await expect(steps.getByLabel("Step 3 leave out widths")).toHaveValue("2.5");
  await expect(steps.getByLabel("Step 2 on above")).toHaveCount(0);
  await steps.getByLabel("More columns").check();
  await expect(steps.getByLabel("Step 2 on above")).toBeDisabled();
  await expect(steps.getByLabel("Step 2 power share")).toBeEnabled();
  await expect(steps.getByLabel("Step 1 power share")).toBeDisabled();
  await steps.getByLabel("More columns").uncheck();
  await page.keyboard.press("Escape");
  await page.getByRole("button", { name: "Start", exact: true }).last().click();
  await expect.poll(() => status?.steps.map((step) => step.id)).toEqual(["power", "occupied", "away"]);
  await idle("done");
  await expect(field("occupied")).toContainText(/PASS [\d.]+ kHz/);
  await expect(field("away")).toContainText("PASS");
});

// The profiles the server ships: nothing here names one the UI would have to know.
const pick = async (name: "Standard" | "Version" | "Test", value: string) => page.getByLabel(name, { exact: true }).selectOption(name === "Standard" ? `standard:${value}` : value);
const chosen = (name: "Version" | "Test") => page.getByLabel(name, { exact: true }).inputValue();
const type = async (label: string, text: string) => {
  const box = page.getByLabel(`${label} of the run`);
  await box.fill(text);
  await box.press("Enter");
};
const title = "EN 300 220-2 V3.3.1 (2025-03)";
const start = () => page.getByRole("button", { name: "Start", exact: true }).last().click();

test("a standard shows its tests, its steps and limits read-only, and copies to Custom", async () => {
  await page.setViewportSize({ width: 1920, height: 1000 });
  await openGroup(page, "Standards", card(page, address));
  // A former run stays on the strip and the plot until the next start.
  await page.getByRole("button", { name: "Clear", exact: true }).click();
  await pick("Standard", "EN 300 220-2");
  expect(await chosen("Version")).toBe("V3.3.1 (2025-03)");
  await pick("Test", "Spurious, receive");
  await expect(headline()).toHaveText(`${title} Spurious, receive · 5 steps`);
  await page.getByRole("button", { name: "Limits…" }).click();
  const dialog = page.getByRole("dialog");
  await expect(dialog.getByLabel("Limit 1 source")).toHaveValue("Table 5");
  await expect(dialog.getByLabel("Limit 1 level", { exact: true })).not.toBeEditable();
  await expect(dialog.getByRole("button", { name: /Add|Duplicate|Remove/ })).toHaveCount(0);
  await page.keyboard.press("Escape");

  await page.reload();
  await openGroup(page, "Standards", card(page, address));
  await expect(page.getByLabel("Standard", { exact: true })).toHaveValue("standard:EN 300 220-2");
  expect(await chosen("Test")).toBe("Spurious, receive");

  await page.getByRole("button", { name: "Copy to Custom" }).click();
  await expect(page.getByLabel("Version", { exact: true })).toHaveCount(0);
  await expect(headline()).toHaveText("Custom · 5 steps");
  await page.getByRole("button", { name: "Limits…" }).click();
  await expect(page.getByRole("dialog").getByLabel("Limit 1 level", { exact: true })).toBeEditable();
  await page.keyboard.press("Escape");
});

test("a profile of a standard runs over a short range, and the exports name it", async () => {
  await pick("Standard", "EN 300 220-2");
  await pick("Test", "Spurious, receive");
  await type("From", "150M");
  await type("To", "350M");
  await start();
  await idle("done");
  await expect(headline()).toContainText(`${title} Spurious, receive · done`);
  expect(status!.steps.filter((step) => step.state === "measured").length).toBeGreaterThan(0);
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Export CSV", exact: true }).click();
  expect(readFileSync(await (await download).path(), "utf8")).toContain(`# title=${title} Spurious, receive`);
  await type("From", "");
  await type("To", "");
});

test("the longest profile stays readable over its whole range", async () => {
  test.setTimeout(600_000);
  await page.getByRole("button", { name: "Clear", exact: true }).click();
  await pick("Test", "Spurious, transmit");
  await type("Carrier", "100M");
  await type("Channel width", "200k");
  const steps = (await strip().locator("li").count());
  expect(steps).toBe(7);
  await start();
  await expect.poll(() => status?.state).toBe("running");
  await expect.poll(() => status?.state, { timeout: 500_000 }).toBe("done");
  await expect(plot()).toHaveAttribute("data-log-x", "window");
  await expect.poll(async () => Number(await data("x-max")) / Number(await data("x-min"))).toBeGreaterThan(1e5);
  for (const width of [1920, 1280, 800]) {
    for (const scheme of ["light", "dark"] as const) {
      await page.setViewportSize({ width, height: width > 1000 ? 1000 : 900 });
      await page.emulateMedia({ colorScheme: scheme });
      await openGroup(page, "Standards", card(page, address));
      await expect(page.getByLabel("Test", { exact: true })).toBeVisible();
      const overflow = await page.evaluate(() => {
        const tile = document.querySelector(".tile")!.getBoundingClientRect();
        const where = document.querySelector(".run-strip .where")!.getBoundingClientRect();
        return { page: document.documentElement.scrollWidth - window.innerWidth, strip: document.querySelector(".run-strip")!.getBoundingClientRect().right - tile.right, where: where.right - tile.right };
      });
      expect(overflow.page).toBeLessThanOrEqual(0);
      expect(overflow.strip).toBeLessThanOrEqual(0);
      expect(overflow.where).toBeLessThanOrEqual(0);
      await page.screenshot({ path: `test-results/profile-${width}-${scheme}.png` });
    }
  }
});
