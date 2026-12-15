import { expect, test as base, type Locator, type Page } from "@playwright/test";
import * as fs from "node:fs";
import { card, controlWrite, openGroup, OwnServer, showRail } from "./helpers";

// Q7m: several layer-2 traces per stream in the web UI (doc/webui.md#layer-2, #tests): the Traces tab's rows, the
// device row's write of `trace[2].enabled`, trace 2 on `trace[2]` with Max hold — the overlay's held line beside the
// plain one, the split layout one plot per shown trace stacked with the same x window —, a marker on the held trace,
// and a memory stored from it that keeps its mode. The spec runs its own server; every test fails on a console error,
// a page error or an error banner.

const server = new OwnServer(18850);
const address = "sim:analyzer";

const test = base.extend<{ problems: string[] }>({
  problems: [
    async ({ page }, use) => {
      const seen: string[] = [];
      page.on("console", (message) => {
        if (message.type() === "error") {
          seen.push(`console: ${message.text()}`);
        }
      });
      page.on("pageerror", (error) => seen.push(`page: ${error.message}`));
      await use(seen);
      expect(seen).toEqual([]);
      await expect(page.locator('[role="alert"]')).toHaveCount(0);
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const traces = (page: Page): Locator => page.getByRole("group", { name: "Traces" });
const tile = (page: Page): Locator => page.locator("section.tile").first();
const plot = (page: Page): Locator => tile(page).locator(".plot-canvas");
const line = (page: Page) => page.getByTestId("trace-provenance").first();
/** One marker's line in the plot's readout corner (doc/webui.md#layer-2). */
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);

/** The SI scale of a corner's unit column, for the numbers the spec reads back. */
const si_units: Record<string, number> = { "": 1, ns: 1e-9, µs: 1e-6, ms: 1e-3, s: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9, THz: 1e12 };

/** The number a corner cell stands for: the x cell splits into mantissa and unit (base units), the others carry the whole number. */
const numberIn = async (page: Page, id: string, cell: string): Promise<number> => {
  const target = row(page, id);
  const text = (((await target.locator(cell).textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-")).trim();
  if (cell !== ".x") {
    return Number.parseFloat(text);
  }
  const unit = ((await target.locator(".u").first().textContent()) ?? "").trim();
  return Number.parseFloat(text) * (si_units[unit] ?? 1);
};
const sourceOfTrace2 = (page: Page): Locator => page.getByLabel("Source of trace 2");
const enableSwitch = (page: Page): Locator => page.getByLabel("Trace 2", { exact: true });

/** Opens the sim and the page on it, with the Traces key of its card pressed. */
async function openTraces(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, address));
  await expect(traces(page)).toBeVisible();
  return device;
}

/** Sets a trace's mode in the Traces tab. */
async function setTraceMode(page: Page, trace: number, mode: string): Promise<void> {
  await page.getByLabel(`Mode of trace ${trace}`).selectOption(mode);
}

/** Puts trace 2 on the device's second channel with Max hold; the sim's row can only write the switch off, so the channel starts enabled over the protocol. */
async function trace2HeldOnSecond(page: Page, device: string): Promise<void> {
  await controlWrite(server, device, [["trace[2].enabled", true]]);
  await expect(sourceOfTrace2(page).locator('option[value="trace[2]"]')).toBeAttached();
  await sourceOfTrace2(page).selectOption("trace[2]");
  await setTraceMode(page, 2, "max_hold");
}

test("the Traces key opens the tab with the six trace rows, the device's rows and the memory rows", async ({ page }) => {
  const device = await openTraces(page);
  await controlWrite(server, device, [["trace[2].enabled", true]]); // the device's second channel joins the stream, so its device row appears
  // One row per trace 1–6, the number in its colour, and the device's own trace parameters as device controls.
  await expect(traces(page).locator(".trace-no")).toHaveCount(6);
  await expect(traces(page).locator(".trace-no").first()).toHaveText("T1");
  await expect(sourceOfTrace2(page)).toBeVisible();
  await expect(page.getByLabel("Detector of trace 1")).toBeVisible(); // the sim's `detector` parameter, trace 1's
  await expect(enableSwitch(page)).toBeDisabled(); // the device's enable switch, needing control
  await expect(page.getByLabel("Trace mode")).toBeVisible(); // the device's own trace mode
  await expect(page.getByLabel("Store from")).toHaveValue("1");
  await expect(page.getByLabel("Trace math")).toBeVisible();
  // A trace that processes shows in the provenance line, numbered.
  await setTraceMode(page, 2, "max_hold");
  await expect(line(page)).toContainText("T2 max hold");
  // Trace 2 shares trace 1's source: the overlay still draws one plot.
  await expect(plot(page)).toHaveCount(1);
});

test("the device row writes the enable switch, the overlay shows the held line beside the plain one and the split layout stacks the traces", async ({ page }) => {
  const device = await openTraces(page);
  await controlWrite(server, device, [["trace[2].enabled", true]]);
  await card(page, address).getByRole("button", { name: "Take control" }).click();
  await expect(enableSwitch(page)).toBeEnabled();
  await expect(enableSwitch(page)).toBeChecked();
  // The row's switch writes `trace[2].enabled` off: the channel leaves the stream and its row with it. A click, not
  // `uncheck`: `uncheck` re-reads the checkbox's state after clicking, and that read waits on a row the write removes.
  await enableSwitch(page).click();
  await expect(enableSwitch(page)).toHaveCount(0);
  await card(page, address).getByRole("button", { name: "Release control" }).click();
  await trace2HeldOnSecond(page, device);
  // The overlay: one plot of the plain trace[1] line and the held trace[2] line beside it.
  await expect(plot(page)).toHaveAttribute("data-x-min", /\d/);
  await expect(plot(page)).toHaveCount(1);
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await page.getByLabel("Trace layout").selectOption("split");
  await expect(plot(page)).toHaveCount(2);
  await expect(plot(page).first()).toHaveAttribute("data-series", "1");
  // A drag selection on the first plot zooms it, and the second plot follows: the same x window.
  const first = plot(page).first();
  const before = await first.getAttribute("data-x-min");
  const box = (await first.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.move(box.x + box.width * 0.4, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.6, box.y + box.height / 2);
  await page.mouse.up();
  const second = plot(page).nth(1);
  await expect.poll(async () => second.getAttribute("data-x-min")).toBe(await first.getAttribute("data-x-min"));
  expect(await first.getAttribute("data-x-min")).not.toBe(before);
  await page.screenshot({ path: "test-results/traces-split.png" });
  // Hiding trace 2 leaves its plot. The drag above hid the rail; the Traces chip lives in it.
  await showRail(page);
  await page.getByLabel("Show trace 2").uncheck();
  await expect(plot(page)).toHaveCount(1);
});

test("a marker set to T2 reads the held trace and keeps its trace when a marker joins it", async ({ page }) => {
  const device = await openTraces(page);
  await trace2HeldOnSecond(page, device);
  await openGroup(page, "Measure", card(page, address));
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  // The marker's trace select moves it to trace 2's delivered channel; the corner lists it wherever it sits.
  await page.getByLabel("Trace of M1").selectOption("T2");
  await expect(page.getByLabel("Trace of M1")).toHaveValue("T2");
  // The held trace[2] line: the peak sits on the sim's tone, well above the floor. The poll covers the frames between
  // the trace move and the readout of the held trace.
  await expect.poll(async () => Math.abs((await numberIn(page, "M1", ".x")) - 100e6)).toBeLessThan(0.05e6);
  await expect.poll(async () => await numberIn(page, "M1", ".y")).toBeLessThan(-35);
  // A relative addition inherits the trace, so its `of` resolves on the same channel; at excursion 0 the next noise
  // peak is found (doc/webui.md#layer-2).
  await page.getByLabel("Peak excursion").fill("0");
  await page.getByLabel("Peak excursion").press("Tab");
  await page.getByRole("button", { name: "Next peak", exact: true }).click();
  await expect(page.getByLabel("Trace of M2")).toHaveValue("T2");
  // The noise peak sits between the bins, so its x carries whatever SI unit is shortest for it; the line says it was
  // found.
  await expect(row(page, "M2").locator(".nf")).toHaveCount(0);
  await expect.poll(async () => numberIn(page, "M2", ".x")).toBeGreaterThan(1e6);
});

test("a memory stored from T2 keeps its mode and a blank trace is refused", async ({ page }) => {
  await openTraces(page);
  await setTraceMode(page, 2, "max_hold");
  // The processed frame draws two series — the plain trace[1] line and trace 2's held one — so the store below takes a
  // frame layer 2 processed and records its mode (doc/measurement.md#memories).
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await page.getByLabel("Store from").selectOption("2");
  await page.getByRole("button", { name: "Store MEM1" }).click();
  await expect(page.getByRole("button", { name: "Clear MEM1" })).toBeEnabled();
  // The slot's file carries trace 2 and its mode (doc/measurement.md#memories).
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save MEM1" }).click()]);
  const path = await download.path();
  expect(path).not.toBeNull();
  const bytes = fs.readFileSync(path as string);
  const header = JSON.parse(bytes.subarray(4, 4 + bytes.readUInt32LE(0)).toString()) as { measure: { trace_mode: string; trace: number } };
  expect(header.measure.trace_mode).toBe("max_hold");
  expect(header.measure.trace).toBe(2);
  // Trace 3 is blank: the store is refused with the trace's number, and the tab shows the refusal.
  await page.getByLabel("Store from").selectOption("3");
  await page.getByRole("button", { name: "Store MEM2" }).click();
  await expect(traces(page)).toContainText("trace 3 is blank");
  // The next layer-2 request clears the refusal, so the spec ends without an error banner. (MEM2 stayed empty, so its
  // Clear button is disabled; a trace mode change is the next request.)
  await setTraceMode(page, 2, "clear_write");
  await expect(page.locator('[role="alert"]')).toHaveCount(0);
});