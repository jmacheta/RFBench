import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, controlWrite, openGroup, OwnServer, showRail } from "./helpers";

// W4b: the Traces chip (doc/webui.md#layer-2): the device's own trace sections from the schema's trace parameters,
// "+ Add trace" for the server-computed traces up to T6 in total, a server trace's math `Ta − MEM1` over a stored
// memory, the memory sections under the traces with their show switch and trash, and the split layout with a drag zoom.
// The spec runs its own server; every test fails on a console error, a page error or an error banner.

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

/** One trace section of the chip, by its number. */
const sect = (page: Page, id: number): Locator => traces(page).locator(`.sect[data-trace="${id}"]`);
/** One memory section of the chip, by its slot. */
const mem = (page: Page, slot: string): Locator => traces(page).locator(`.sect[data-memory="${slot}"]`);

/** Opens the sim and the page on it, with the Traces key of its card pressed. */
async function openTraces(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, address));
  await expect(traces(page)).toBeVisible();
  return device;
}

/** Opens a trace section (leaving an open one open) and stores the trace into the first free memory slot. */
async function storeFrom(page: Page, trace: number): Promise<void> {
  const head = sect(page, trace).locator(".shexpand");
  if ((await head.getAttribute("aria-expanded")) !== "true") {
    await head.click();
  }
  await sect(page, trace).getByRole("button", { name: `Store trace ${trace} into a memory` }).click();
}

test("the Traces key opens the chip: the device's trace section, the add button, and the server traces with their trash", async ({ page }) => {
  await openTraces(page);
  // The sim's schema gives trace[1] a trace mode and a detector: one device trace section, badge dev, a readable summary.
  await expect(sect(page, 1)).toHaveAttribute("data-kind", "dev");
  await expect(sect(page, 1).locator(".badge")).toHaveText("dev");
  await expect(sect(page, 1).locator(".st")).toContainText("Clear/write");
  await expect(traces(page).getByRole("button", { name: "Add trace" })).toBeVisible();
  // Two server traces: T2 and T3, badge srv, a trash on them and none on the device's trace.
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await expect(traces(page).locator(".sect[data-kind='srv']")).toHaveCount(2);
  await expect(sect(page, 2).locator(".badge")).toHaveText("srv");
  await expect(sect(page, 1).locator(".trash")).toHaveCount(0);
  await expect(sect(page, 3).locator(".trash")).toHaveCount(1);
  // The server trace's section carries its settings: mode, source and math.
  await sect(page, 2).locator(".shexpand").click();
  await expect(page.getByLabel("Mode of trace 2")).toBeVisible();
  await expect(page.getByLabel("Source of trace 2")).toBeVisible();
  await expect(page.getByLabel("Math of trace 2")).toBeVisible();
  // The device's trace section carries the device's own parameters, not the layer-2 ones.
  await sect(page, 1).locator(".shexpand").click();
  await expect(page.getByLabel("Detector of trace 1")).toBeVisible();
  await expect(page.getByLabel("Trace mode")).toBeVisible();
  // A server trace that processes joins the plot beside the device's: three series (T1, the averaging T2 and the
  // still-clear T3), and the provenance line numbers it.
  await page.getByLabel("Mode of trace 2").selectOption("average");
  await expect(plot(page)).toHaveAttribute("data-series", "3");
  await expect(line(page)).toContainText("T2 average");
  // The trash removes the server trace: its section and its series go.
  await sect(page, 3).getByRole("button", { name: "Delete trace 3" }).click();
  await expect(sect(page, 3)).toHaveCount(0);
  await expect(plot(page)).toHaveAttribute("data-series", "2");
});

test("a server trace with Ta − MEM1 over a stored memory, and the reason when the memory is cleared", async ({ page }) => {
  await openTraces(page);
  // A server trace on the device's channel, averaging so the processor runs: the memory stored from the device's trace
  // then holds the same channels as the processed frame, and the math's channel rule fits (doc/measurement.md#trace-math).
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await sect(page, 2).locator(".shexpand").click();
  await page.getByLabel("Mode of trace 2").selectOption("average");
  // The store takes the last processed frame: wait until the plot drew one (two series), so the memory holds the same
  // channels as the frames the math runs on.
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await storeFrom(page, 1);
  await expect(mem(page, "MEM1")).toHaveCount(1);
  await expect(mem(page, "MEM1").locator(".st")).toContainText("from T1");
  // The math: Ta − MEM1. The section's summary shows the readable label and the server computes it — no reason shows.
  await page.getByLabel("Math of trace 2").selectOption("mem");
  await expect(page.getByLabel("Memory slot of trace 2")).toHaveValue("MEM1");
  await expect(sect(page, 2).locator(".st")).toContainText("Ta − MEM1");
  await expect(sect(page, 2).locator(".message")).toHaveCount(0);
  // Clearing the memory leaves the math without its target: the server answers with the reason, shown in the section.
  await mem(page, "MEM1").getByRole("button", { name: "Clear MEM1" }).click();
  await expect(mem(page, "MEM1").locator(".st")).toHaveText("MEM1 · empty");
  await expect(sect(page, 2)).toContainText("memory MEM1 holds no trace");
});

test("storing and hiding a memory: the section, the show switch and the drawn line", async ({ page }) => {
  await openTraces(page);
  await storeFrom(page, 1);
  // The memory section: its slot, the stored time and the trace it came from.
  await expect(mem(page, "MEM1").locator(".st")).toContainText(/MEM1 · \d\d:\d\d:\d\d · from T1/);
  // The show switch draws the memory beside the live trace; switching it off takes the line away.
  await page.getByLabel("Show MEM1").check();
  await expect(plot(page)).toHaveAttribute("data-memory", "MEM1");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(line(page)).toContainText("MEM1 ·");
  await page.getByLabel("Show MEM1").uncheck();
  await expect(plot(page)).toHaveAttribute("data-memory", "");
});

test("the device's second trace joins as a device section, its enable switch writes, and the split layout stacks the traces", async ({ page }) => {
  const device = await openTraces(page);
  // The sim's trace[2] carries an enable switch: enabling it adds the channel to the stream and a device section with it.
  await controlWrite(server, device, [["trace[2].enabled", true]]);
  await expect(sect(page, 2)).toHaveAttribute("data-kind", "dev");
  await expect(sect(page, 2).locator(".badge")).toHaveText("dev");
  await sect(page, 2).locator(".shexpand").click();
  // The device's enable switch, needing control: taken, it writes the channel off and the section with it.
  await card(page, address).getByRole("button", { name: "Take control" }).click();
  const enable = page.getByLabel("Trace 2", { exact: true });
  await expect(enable).toBeEnabled();
  await expect(enable).toBeChecked();
  await enable.click();
  await expect(sect(page, 2)).toHaveCount(0);
  await card(page, address).getByRole("button", { name: "Release control" }).click();
  // A server trace on trace[2] with Max hold: the overlay draws the held line beside the plain ones, and the split
  // layout stacks the shown traces with the same x window. The device holds T1 and T2, so the server trace is T3.
  await controlWrite(server, device, [["trace[2].enabled", true]]);
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await sect(page, 3).locator(".shexpand").click();
  await page.getByLabel("Source of trace 3").selectOption("trace[2]");
  await page.getByLabel("Mode of trace 3").selectOption("max_hold");
  await expect(plot(page)).toHaveAttribute("data-series", "3");
  await page.getByLabel("Trace layout").selectOption("split");
  await expect(plot(page)).toHaveCount(3);
  await expect(plot(page).first()).toHaveAttribute("data-series", "1");
  // A drag selection on the first plot zooms it, and the others follow: the same x window.
  const first = plot(page).first();
  const before = await first.getAttribute("data-x-min");
  const box = (await first.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.move(box.x + box.width * 0.4, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.6, box.y + box.height / 2);
  await page.mouse.up();
  const last = plot(page).nth(2);
  await expect.poll(async () => last.getAttribute("data-x-min")).toBe(await first.getAttribute("data-x-min"));
  expect(await first.getAttribute("data-x-min")).not.toBe(before);
  // Hiding the server trace leaves its plot. The drag above hid the rail; the Traces chip lives in it.
  await showRail(page);
  await page.getByLabel("Show trace 3").uncheck();
  await expect(plot(page)).toHaveCount(2);
});

test("a server trace's Source select shows the stream's first channel and Reset restarts the traces without an error", async ({ page }) => {
  await openTraces(page);
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await sect(page, 2).locator(".shexpand").click();
  await expect(page.getByLabel("Source of trace 2")).toHaveValue("trace[1]");
  await expect(sect(page, 1).locator(".st")).toContainText("Peak");
  await traces(page).getByRole("button", { name: "Reset" }).click();
  await expect(page.getByLabel("Source of trace 2")).toHaveValue("trace[1]");
});
