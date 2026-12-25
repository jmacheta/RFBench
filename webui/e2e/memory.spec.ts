import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer } from "./helpers";

// A trace's memory: storing, drawing, saving and loading it, a file that is no frame, and the trace shown relative to it.
// Every test fails on a console error, a page error or an error banner.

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

const traces = (page: Page): Locator => page.getByRole("group", { name: "Traces" });
const tile = (page: Page): Locator => page.locator("section.tile").first();
const plot = (page: Page): Locator => tile(page).locator(".plot-canvas");
const line = (page: Page) => page.getByTestId("trace-provenance").first();
/** One trace section of the chip, by its number. */
const sect = (page: Page, id: number): Locator => traces(page).locator(`.sect[data-trace="${id}"]`);
/** The memory row of a trace, by the trace's number. */
const mem = (page: Page, id: number): Locator => traces(page).locator(`.sect[data-memory="${id}"]`);

/** Opens the sim and the page on it, with the Traces key of its card pressed. */
async function openTraces(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, address));
  await expect(traces(page)).toBeVisible();
  return device;
}

/** Opens a trace's row and returns it. */
async function openTrace(page: Page, id: number): Promise<Locator> {
  const head = sect(page, id).locator(".shexpand");
  if ((await head.getAttribute("aria-expanded")) !== "true") {
    await head.click();
  }
  return sect(page, id);
}

async function store(page: Page, id: number): Promise<void> {
  await (await openTrace(page, id)).getByRole("button", { name: /^Store/ }).click();
  await expect(mem(page, id)).toBeVisible();
}

test("a stored memory is drawn beside its trace until its switch or its trash takes it away", async ({ page }) => {
  await openTraces(page);
  await store(page, 1);
  await expect(mem(page, 1).locator(".nm")).toHaveText("Trace 1 mem");
  await expect(mem(page, 1).locator(".st")).toHaveText(/^\d\d:\d\d:\d\d$/);
  await expect(plot(page)).toHaveAttribute("data-memory", "T1 mem");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(line(page)).toContainText("T1 mem ·");
  await page.getByLabel("Show the memory of Trace 1").uncheck();
  await expect(plot(page)).toHaveAttribute("data-memory", "");
  await page.getByLabel("Show the memory of Trace 1").check();
  await expect(plot(page)).toHaveAttribute("data-memory", "T1 mem");
  await mem(page, 1).getByRole("button", { name: "Clear the memory of Trace 1" }).click();
  await expect(mem(page, 1)).toHaveCount(0);
  await expect(plot(page)).toHaveAttribute("data-memory", "");
});

test("a load of a file that is not a frame shows the refusal", async ({ page }) => {
  await openTraces(page);
  await openTrace(page, 1);
  await page.getByLabel("Load the memory of Trace 1").setInputFiles({ name: "bad.rfb", mimeType: "application/octet-stream", buffer: Buffer.from("not a frame") });
  await expect(page.locator('[role="alert"]').first()).toContainText("frame message");
  // The refusal clears on the next layer-2 request, so the spec ends without an error banner.
  await store(page, 1);
  await expect(page.locator('[role="alert"]')).toHaveCount(0);
});

test("a trace whose memory is on another axis shows why its math does not apply", async ({ page }) => {
  const device = await openTraces(page);
  await store(page, 1);
  await page.getByLabel("Math of Trace 1").selectOption("MEM");
  await expect(sect(page, 1).locator(".st")).toContainText("− memory");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "dB");
  await expect(sect(page, 1).locator(".message")).toHaveCount(0);
  await writeSettings(server, device, [["sweep.stop", 105e6]]);
  await expect(sect(page, 1).locator(".message")).toContainText("the memory's x axis does not match the frame's");
});

const tileOf = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);

async function openVnaTraces(page: Page): Promise<void> {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  await openGroup(page, "Traces", card(page, "sim:vna?speed=5"));
}

/** The magnitude (dB) and phase (°) of marker M1 in the third tile's corner, both cells read in one evaluate. */
async function vnaMarkerComplex(page: Page): Promise<[number, number]> {
  const row = tileOf(page, 3).getByTestId("readout-corner").locator('[data-marker="M1"]');
  await expect(row.locator(".u").nth(1)).toContainText("∠");
  const { y, unit } = await row.evaluate((el) => ({ y: el.querySelector(".y")?.textContent ?? "", unit: el.querySelectorAll(".u")[1]?.textContent ?? "" }));
  const number = (text: string): number => Number.parseFloat(text.replaceAll("−", "-"));
  return [number(y), number(unit.split("∠")[1] ?? "")];
}

/** Shows S21 divided by itself, with a marker on it. */
async function storeAndDivide(page: Page): Promise<void> {
  await expect(tileOf(page, 3).locator(".plot-canvas")).toHaveAttribute("data-x-min", /\d/);
  await store(page, 2);
  await expect(mem(page, 2).locator(".nm")).toHaveText("S21 mem");
  await page.getByLabel("Math of S21").selectOption("MEM");
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  // In the filter's passband: outside it S21 is noise.
  await page.locator(".sect .shexpand", { hasText: "M1" }).click();
  await page.getByLabel("Kind of M1").selectOption("x");
  await page.getByLabel("Position of M1").fill("2.45G");
  await page.getByLabel("Position of M1").press("Enter");
}

async function expectUnity(page: Page): Promise<void> {
  await expect
    .poll(async () => {
      const [magnitude, phase] = await vnaMarkerComplex(page);
      return Math.abs(magnitude) < 0.1 && Math.abs(phase) < 1;
    })
    .toBe(true);
}

test("S21 divided by its memory reads about 0 dB / 0°, and S11 stays as it is", async ({ page }) => {
  await openVnaTraces(page);
  await storeAndDivide(page);
  await expectUnity(page);
  const s11 = tileOf(page, 1).locator("[data-vna-view]");
  expect(Number(await s11.getAttribute("data-y-max")) - Number(await s11.getAttribute("data-y-min"))).toBeGreaterThanOrEqual(40);
});

test("a memory saved and loaded back gives the same division", async ({ page }) => {
  await openVnaTraces(page);
  await storeAndDivide(page);
  await openGroup(page, "Traces", card(page, "sim:vna?speed=5"));
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save the memory of S21" }).click()]);
  expect(download.suggestedFilename()).toBe("S21 mem.rfb");
  // Without its memory the trace is undivided again.
  await page.getByRole("button", { name: "Clear the memory of S21" }).click();
  await openTrace(page, 2);
  await expect(page.getByLabel("Math of S21")).toHaveValue("");
  await page.getByLabel("Load the memory of S21").setInputFiles((await download.path())!);
  await expect(mem(page, 2)).toBeVisible();
  await page.getByLabel("Math of S21").selectOption("MEM");
  await expectUnity(page);
});
