import { expect, test as base, type Page } from "@playwright/test";
import { card, openAndTakeControl, openGroup, OwnServer } from "./helpers";

// Q9f: the zero-span measurements of layer 2 on the sim analyzer (doc/measurement.md): the Measure chip's select lists
// the zero-span kinds on a zero-span view, the AM depth of the sim's envelope (depth 0.5 at 100 Hz, doc/plugins/sim.md)
// reads 50 % ± 2 % with its modulation frequency at 100 Hz ± 2 %, and the burst measurement shows a value on the same
// signal. The spec runs its own server; every test fails on a console error, a page error or an error banner.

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

/** Opens the sim in zero span on its tone: center 100 MHz, span 0, sweep time 0.1 s, and waits for a zero-span frame. */
async function openZeroSpan(page: Page): Promise<void> {
  await openAndTakeControl(page);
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
  await sweepTime.fill("0.1");
  await sweepTime.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "0.1", { timeout: 10_000 });
}

/** Opens the Measure chip of the device card. */
async function openMeasure(page: Page): Promise<void> {
  await openGroup(page, "Measure", card(page, address));
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
}

/** The chip's headline value as a number: NaN while the frame carries none (the box shows a dash). */
const headline = async (page: Page): Promise<number> => {
  const text = ((await page.locator('[data-testid="measurement-value"]').textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-");
  return Number.parseFloat(text);
};

/** The value of one result-table row as a number, found by its label. */
const rowNumber = async (page: Page, label: string): Promise<number> => {
  const text = (await page.locator(`div.lab:has-text("${label}") + [data-testid="measurement-row"]`).textContent()) ?? "";
  return Number.parseFloat(text.replaceAll(",", ".").replaceAll("−", "-"));
};

test("the zero-span view lists the zero-span measurements and the AM depth reads the sim's envelope", async ({ page }) => {
  await openZeroSpan(page);
  await openMeasure(page);
  // The select lists the zero-span kinds on a view whose x axis is in s, and not the spectrum ones (doc/webui.md#layer-2).
  const select = page.getByLabel("Measurement", { exact: true });
  await expect(select.locator("option")).toHaveText(["None", "Burst", "Gate", "AM depth"]);
  // The AM depth of the sim's envelope (depth 0.5, doc/plugins/sim.md): 50 % ± 2 %, and the modulation frequency
  // 100 Hz ± 2 % from the envelope's period.
  await select.selectOption("am");
  // One poll on the range: the depth stays within 48–52 % and the modulation frequency within 98–102 Hz.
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
  // The envelope's peaks stand above the 3 dB threshold: a value arrives in the channel's unit, never a dash.
  const value = page.locator('[data-testid="measurement-value"]');
  await expect(value).not.toHaveText("—");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  await expect(value).toContainText("dBm");
});