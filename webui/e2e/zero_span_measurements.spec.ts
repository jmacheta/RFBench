import { expect, test as base, type Page } from "@playwright/test";
import { card, openSim, openGroup, OwnServer } from "./helpers";

// The sim's envelope: AM depth 0.5 at 100 Hz.

const server = new OwnServer(19110);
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

async function openZeroSpan(page: Page): Promise<void> {
  await openSim(page);
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("100M");
  await center.press("Enter");
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("0");
  await span.press("Enter");
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  await expect(auto).toBeChecked();
  await auto.click();
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("0.1 s");
  await sweepTime.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "0.1", { timeout: 10_000 });
}

async function openMeasure(page: Page): Promise<void> {
  await openGroup(page, "Measure", card(page, address));
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
}

/** NaN while the frame carries none (the box shows a dash). */
const headline = async (page: Page): Promise<number> => {
  const text = ((await page.locator('[data-testid="measurement-value"]').textContent()) ?? "").replaceAll("−", "-");
  return Number.parseFloat(text);
};

const rowNumber = async (page: Page, label: string): Promise<number> => {
  const text = (await page.locator(`div.lab:has-text("${label}") + [data-testid="measurement-row"]`).textContent()) ?? "";
  return Number.parseFloat(text.replaceAll("−", "-"));
};

test("the zero-span view lists the zero-span measurements and the AM depth reads the sim's envelope", async ({ page }) => {
  await openZeroSpan(page);
  await openMeasure(page);
  const select = page.getByLabel("Measurement", { exact: true });
  await expect(select.locator("option")).toHaveText(["None", "Burst", "Gate", "AM depth"]);
  await select.selectOption("am");
  await expect
    .poll(async () => {
      const depth = await headline(page);
      const frequency = await rowNumber(page, "Modulation frequency");
      return depth > 48 && depth < 52 && frequency > 98 && frequency < 102;
    })
    .toBe(true);
});

test("the burst measurement shows a value on the sim's AM signal", async ({ page }) => {
  await openZeroSpan(page);
  await openMeasure(page);
  const select = page.getByLabel("Measurement", { exact: true });
  await select.selectOption("burst");
  // The envelope's peaks stand above the burst's 3 dB threshold.
  const value = page.locator('[data-testid="measurement-value"]');
  await expect(value).not.toHaveText(/^(—|waiting for a sweep)$/);
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  await expect(value).toContainText("dBm");
});