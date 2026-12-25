import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer, showRail, tileEntry } from "./helpers";

// The Traces section: a row for every line on the plot, derived traces, the device's own second trace, the split layout,
// and the S-parameters of a network analyzer. Every test fails on a console error, a page error or an error banner.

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
/** Opens the sim and the page on it, with the Traces key of its card pressed. */
async function openTraces(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, address));
  await expect(traces(page)).toBeVisible();
  return device;
}

test("a trace added to the plot is an average of the first, beside it, until its trash removes it", async ({ page }) => {
  await openTraces(page);
  await expect(sect(page, 1).locator(".nm")).toHaveText("Trace 1");
  await expect(sect(page, 1).locator(".st")).toHaveText("Clear/write, Peak");
  await expect(sect(page, 1).locator(".trash")).toHaveCount(0);
  // Trace 2 is the device's own, off: the added one is Trace 3 and opens.
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await expect(sect(page, 3)).toHaveAttribute("data-kind", "derived");
  await expect(page.getByLabel("Mode of Trace 3")).toHaveValue("average");
  await expect(page.getByLabel("Source of Trace 3")).toHaveValue("trace[1]");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(line(page)).toContainText("T3 average");
  // The device's trace keeps the device's own mode and detector.
  await sect(page, 1).locator(".shexpand").click();
  await expect(page.getByLabel("Detector of Trace 1")).toBeVisible();
  await expect(page.getByLabel("Mode of Trace 1")).toBeVisible();
  await traces(page).getByRole("button", { name: "Restart traces" }).click();
  await sect(page, 3).getByRole("button", { name: "Delete Trace 3" }).click();
  await expect(sect(page, 3)).toHaveCount(0);
  await expect(plot(page)).toHaveAttribute("data-series", "1");
});

test("an S-parameter can have a clear/write trace and an average, and one that is off is measured by its switch", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, "sim:vna?speed=5"));
  const names = traces(page).locator(".sect .nm");
  await expect(names).toHaveText(["S11", "S21", "S12", "S22", "Time domain"]);
  await expect(traces(page).locator("[data-unmeasured='s12'] .st")).toHaveText("not measured");
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  const log = page.locator("section.tile").first().locator("[data-vna-view]");
  await expect(log).toHaveAttribute("data-channels", "S11,S11 avg 10");
  await page.getByLabel("Average count of S11 avg 10").fill("16");
  await page.getByLabel("Average count of S11 avg 10").press("Enter");
  await expect(log).toHaveAttribute("data-channels", "S11,S11 avg 16");
  await page.getByLabel("Show S11", { exact: true }).uncheck();
  await expect(log).toHaveAttribute("data-channels", "S11 avg 16");
  // The other traces stay as they are when the device measures more.
  await page.getByLabel("Measure S12").check();
  await expect(names).toHaveText(["S11", "S21", "S12", "S22", "S11 avg 16", "Time domain"]);
  await expect(traces(page).locator("[data-unmeasured]")).toHaveCount(0);
  await expect(log).toHaveAttribute("data-channels", "S11 avg 16");
});

test("the device's second trace has a row, its switch turns it off, and the split layout stacks the traces", async ({ page }) => {
  const device = await openTraces(page);
  await writeSettings(server, device, [["trace[2].enabled", true]]);
  await expect(sect(page, 2)).toHaveAttribute("data-kind", "own");
  await sect(page, 2).locator(".shexpand").click();
  const enable = page.getByLabel("Measure Trace 2");
  await expect(enable).toBeEnabled();
  await expect(enable).toBeChecked();
  await enable.click();
  await expect(sect(page, 2)).toHaveCount(0);
  await writeSettings(server, device, [["trace[2].enabled", true]]);
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await page.getByLabel("Source of trace 3").selectOption("trace[2]");
  await page.getByLabel("Mode of trace 3").selectOption("max_hold");
  await expect(plot(page)).toHaveAttribute("data-series", "3");
  await (await tileEntry(page, 1, "One plot per trace")).click();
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
  // The drag above hid the rail; the Traces chip lives in it.
  await showRail(page);
  await page.getByLabel("Show trace 3").uncheck();
  await expect(plot(page)).toHaveCount(2);
});
