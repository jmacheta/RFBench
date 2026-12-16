import { expect, test as base, type Page } from "@playwright/test";
import { card, openAndTakeControl, openGroup, OwnServer } from "./helpers";

// Q3: the sim analyzer in zero span shows a time axis and a marker reads seconds (device model §6, doc/webui.md): the
// zero-span frame's x is in s from 0 to the sweep time, the plot's axis follows it through the frame's unit only (no
// per-device code), and the marker readouts format with the frame's x unit. The spec runs its own server; every test
// fails on a console error, a page error or an error banner.

const server = new OwnServer(18450);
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

test("the sim analyzer in zero span shows a time axis and a marker reads seconds", async ({ page }) => {
  await openAndTakeControl(page);
  // The center goes to the tone (100 MHz) and the span to 0: the zero-span frame is the level at the tone against time.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("100M");
  await center.press("Enter");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("0");
  await span.press("Enter");
  // The sweep time sets the window: its auto switch off, then 0.1 s (the field is read-only while auto is on).
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  await expect(auto).toBeChecked();
  await auto.click();
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("0.1");
  await sweepTime.press("Enter");
  // The plot's x axis is time from 0 to the sweep time, through the frame's unit only (doc/webui.md#screens).
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-min", "0", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "0.1", { timeout: 10_000 });
  // A marker reads seconds: the Markers chip's added marker's x cell carries the frame's x unit, in its SI form.
  await card(page, address).getByRole("button", { name: "Markers", exact: true }).click();
  await expect(page.getByRole("group", { name: "Markers" })).toBeVisible();
  await page.getByRole("button", { name: "Add marker" }).click();
  // The corner's line splits the value: the mantissa in its cell, the SI unit in the column beside it.
  const corner = page.getByTestId("readout-corner").first();
  await expect(corner.locator('[data-marker="M1"] .x')).toHaveText(/^(0|[1-9]\d*(,\d+)?)$/);
  await expect(corner.locator('[data-marker="M1"] .u').first()).toHaveText(/^(ms|µs|ns|s)$/);
});