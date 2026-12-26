import { expect, test as base, type Page } from "@playwright/test";
import { card, openSim, openGroup, OwnServer } from "./helpers";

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
  await openSim(page);
  // The tone stands at 100 MHz.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("100M");
  await center.press("Enter");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("0");
  await span.press("Enter");
  // The field is read-only while auto is on.
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  await expect(auto).toBeChecked();
  await auto.click();
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("0.1 s");
  await sweepTime.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-min", "0", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "0.1", { timeout: 10_000 });
  await card(page, address).getByRole("button", { name: "Markers", exact: true }).click();
  await expect(page.getByRole("group", { name: "Markers" })).toBeVisible();
  await page.getByRole("button", { name: "Add marker" }).click();
  // The mantissa in its cell, the SI unit in the column beside it.
  const corner = page.getByTestId("readout-corner").first();
  await expect(corner.locator('[data-marker="M1"] .x')).toHaveText(/^(0|[1-9]\d*(,\d+)?)$/);
  await expect(corner.locator('[data-marker="M1"] .u').first()).toHaveText(/^(ms|µs|ns|s)$/);
});