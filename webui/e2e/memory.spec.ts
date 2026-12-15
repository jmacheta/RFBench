import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { controlWrite, OwnServer, showRail } from "./helpers";

// Q6: memory traces and trace math in the web UI (doc/webui.md#layer-2, #vna-views): a stored memory drawn beside the
// live trace, data − memory ≈ 0 dB on the sim analyzer, the sim VNA's S21 data / memory ≈ 0 dB / 0°, a memory saved and
// loaded back, the refusal of a file that is not a frame, and the reason of a math that does not fit the frame. The
// spec runs its own server; every test fails on a console error, a page error or an error banner.

const server = new OwnServer(18750);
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

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);
/** One marker's line in the plot's readout corner (doc/webui.md#layer-2). */
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);
const plot = (page: Page): Locator => page.locator(".plot-canvas").first();
const line = (page: Page) => page.getByTestId("trace-provenance").first();

/** The readout corner of one tile. */
const cornerOf = (page: Page, index: number): Locator => tile(page, index).getByTestId("readout-corner");

/** A corner cell's number: the UI's decimal comma and minus sign go first. */
const readNumber = async (target: Locator, cell: string): Promise<number> =>
  Number.parseFloat((((await target.locator(cell).textContent()) ?? "").replaceAll(",", ".")).replaceAll("−", "-"));

/** Opens the sim and the page on it, with the Measure and Traces keys of its card pressed; the memory rows live in the Traces tab since Q7m. */
async function openMeasure(page: Page, where: string): Promise<string> {
  const [device] = await server.open(where);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  const cardEl = page.locator(`.card[data-device="${device}"]`);
  await cardEl.getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  await cardEl.getByRole("button", { name: "Traces", exact: true }).click();
  await expect(page.getByRole("group", { name: "Traces" })).toBeVisible();
  return device;
}

/** Clicks the plot at a fraction of its width, at its middle height, once the plot is built. */
async function clickPlot(page: Page, where: Locator, fraction: number): Promise<void> {
  // The plot's x extent is set when its first frame is drawn; before that a click has no plot to map onto.
  await expect(where).toHaveAttribute("data-x-min", /\d/);
  const box = (await where.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.click(box.x + box.width * fraction, box.y + box.height / 2);
}

/** Stores a memory and waits until its answer landed (the Clear button enables), so a math set after it applies. */
async function storeMemory(page: Page, slot: string, drawn: Locator): Promise<void> {
  // The store needs the device's last frame on the stream: wait until a plot of it drew one.
  await expect(drawn).toHaveAttribute("data-x-min", /\d/);
  await page.getByRole("button", { name: `Store ${slot}` }).click();
  await expect(page.getByRole("button", { name: `Clear ${slot}` })).toBeEnabled();
}

/** The magnitude and the phase of a marker's complex readout: the level cell and the `dB ∠ 0,0°` unit cell. */
async function complexOf(page: Page, id: string, tileIndex?: number): Promise<[number, number]> {
  const target = tileIndex === undefined ? row(page, id) : cornerOf(page, tileIndex).locator(`[data-marker="${id}"]`);
  const magnitude = await readNumber(target, ".y");
  const phase = ((await target.locator(".u").nth(1).textContent()) ?? "").split("∠")[1] ?? "";
  return [magnitude, Number.parseFloat(phase.replaceAll(",", "."))];
}

test("a stored memory is drawn beside the live trace", async ({ page }) => {
  await openMeasure(page, address);
  await storeMemory(page, "MEM1", plot(page));
  await page.getByLabel("Show MEM1").check();
  await expect(plot(page)).toHaveAttribute("data-memory", "MEM1");
  // The line is drawn at once: the live trace and the memory, with no marker action (doc/webui.md#layer-2).
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(line(page)).toContainText("MEM1 ·");
});

test("a stored memory is drawn at once after a single sweep, with no measure header yet", async ({ page }) => {
  await openMeasure(page, address);
  await page.getByRole("button", { name: "Take control" }).click();
  await page.getByRole("button", { name: "Stop", exact: true }).click();
  await expect(page.getByRole("button", { name: "Run", exact: true })).toBeVisible();
  await page.getByRole("button", { name: "Single", exact: true }).click();
  await expect(page.getByRole("button", { name: "Single", exact: true })).toBeEnabled();
  await storeMemory(page, "MEM1", plot(page));
  await page.getByLabel("Show MEM1").check();
  await expect(plot(page)).toHaveAttribute("data-memory", "MEM1");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
});

test("data − memory reads ≈ 0 dB on an unchanged signal", async ({ page }) => {
  await openMeasure(page, address);
  await storeMemory(page, "MEM1", plot(page));
  await page.getByLabel("Trace math").selectOption("MEM1");
  await page.getByRole("button", { name: "Measure", exact: true }).click(); // the Traces key is open: Measure has the marker keys
  await page.getByLabel("Marker frequency").fill("100M");
  await page.getByRole("button", { name: "Add at" }).click();
  await expect(row(page, "M1").locator(".x")).toHaveText("100");
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  // The tone at 100 MHz dominates the noise floor, so the difference of the two traces reads about 0 dB there.
  expect(Math.abs(await readNumber(row(page, "M1"), ".y"))).toBeLessThan(0.5);
});

test("the VNA S21 data / memory reads ≈ 0 dB / 0°", async ({ page }) => {
  await openMeasure(page, "sim:vna?speed=5");
  await storeMemory(page, "MEM1", tile(page, 3).locator(".plot-canvas"));
  await page.getByLabel("Trace math").selectOption("MEM1");
  await clickPlot(page, tile(page, 3).locator(".plot-canvas"), 0.5); // the S21 mag + phase tile
  await expect(cornerOf(page, 3).locator('[data-marker="M1"] .u').nth(1)).toContainText("∠");
  const [magnitude, phase] = await complexOf(page, "M1", 3);
  expect(Math.abs(magnitude)).toBeLessThan(0.1);
  expect(Math.abs(phase)).toBeLessThan(1);
});

test("a memory saved and loaded back still reads ≈ 0 dB / 0°", async ({ page }) => {
  await openMeasure(page, "sim:vna?speed=5");
  await storeMemory(page, "MEM1", tile(page, 3).locator(".plot-canvas"));
  await page.getByLabel("Trace math").selectOption("MEM1");
  await clickPlot(page, tile(page, 3).locator(".plot-canvas"), 0.5);
  await expect(cornerOf(page, 3).locator('[data-marker="M1"] .u').nth(1)).toContainText("∠");
  await showRail(page); // the plot click hid the rail; the memory rows live in the Traces chip
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save MEM1" }).click()]);
  const path = await download.path();
  expect(path).not.toBeNull();
  // The slot empties: the math refuses until the saved file is loaded back, so the load is what the test measures.
  await page.getByRole("button", { name: "Clear MEM1" }).click();
  await expect(page.getByRole("group", { name: "Traces" })).toContainText("memory MEM1 holds no trace");
  await page.getByLabel("Load MEM1").setInputFiles(path as string);
  await expect(page.getByRole("group", { name: "Traces" })).not.toContainText("memory MEM1 holds no trace");
  const [magnitude, phase] = await complexOf(page, "M1", 3);
  expect(Math.abs(magnitude)).toBeLessThan(0.1);
  expect(Math.abs(phase)).toBeLessThan(1);
});

test("a load of a file that is not a frame shows the refusal", async ({ page }) => {
  await openMeasure(page, address);
  await page.getByLabel("Load MEM1").setInputFiles({ name: "bad.rfb", mimeType: "application/octet-stream", buffer: Buffer.from("not a frame") });
  await expect(page.locator('[role="alert"]').first()).toContainText("frame message");
  // The refusal clears on the next layer-2 request, so the spec ends without an error banner.
  await page.getByRole("button", { name: "Store MEM1" }).click();
  await expect(page.locator('[role="alert"]')).toHaveCount(0);
});

test("a math whose memory does not match the frame shows its reason under the Math select", async ({ page }) => {
  const device = await openMeasure(page, address);
  await storeMemory(page, "MEM1", plot(page));
  await page.getByLabel("Trace math").selectOption("MEM1");
  await controlWrite(server, device, [["sweep.stop", 105e6]]); // the sim's window is 88–108 MHz; the memory holds 88–108
  await expect(page.getByRole("group", { name: "Traces" })).toContainText("the memory's x axis does not match the frame's");
});