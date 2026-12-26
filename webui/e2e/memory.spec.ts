import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer } from "./helpers";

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
const sect = (page: Page, id: number): Locator => traces(page).locator(`.sect[data-trace="${id}"]`);
const mem = (page: Page, id: number, slot = 1): Locator => traces(page).locator(`.sect[data-memory="T${id}M${slot}"]`);

async function openTraces(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Traces", card(page, address));
  await expect(traces(page)).toBeVisible();
  return device;
}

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
  await expect(mem(page, 1).locator(".nm")).toHaveValue("T1 mem 1");
  await expect(mem(page, 1).locator(".st")).toHaveText(/^\d\d:\d\d:\d\d$/);
  await expect(plot(page)).toHaveAttribute("data-memory", "T1 mem 1");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(line(page)).toContainText("T1 mem 1 ·");
  await page.getByLabel("Show T1 mem 1").uncheck();
  await expect(plot(page)).toHaveAttribute("data-memory", "");
  await page.getByLabel("Show T1 mem 1").check();
  await expect(plot(page)).toHaveAttribute("data-memory", "T1 mem 1");
  await mem(page, 1).getByRole("button", { name: "Clear T1 mem 1" }).click();
  await expect(mem(page, 1)).toHaveCount(0);
  await expect(plot(page)).toHaveAttribute("data-memory", "");
});

test("a trace keeps four named memories, and takes the difference to any of them with an offset", async ({ page }) => {
  await openTraces(page);
  for (const slot of [1, 2, 3, 4]) {
    await (await openTrace(page, 1)).getByRole("button", { name: /^Store/ }).click();
    await expect(mem(page, 1, slot)).toBeVisible();
  }
  await expect(sect(page, 1).getByRole("button", { name: /^Store/ })).toBeDisabled();
  await page.getByLabel("Name of T1 mem 2").fill("Before");
  await page.getByLabel("Name of T1 mem 2").press("Enter");
  await expect(plot(page)).toHaveAttribute("data-memory", "T1 mem 1,Before,T1 mem 3,T1 mem 4");
  await page.getByLabel("Clear T1 mem 4").click();
  await expect(sect(page, 1).getByRole("button", { name: /^Store/ })).toBeEnabled();

  await page.getByRole("button", { name: "Add trace" }).click();
  const derived = traces(page).locator('.sect[data-kind="derived"]');
  await derived.getByLabel(/^Math of/).selectOption("-");
  await derived.getByLabel(/^Operand of/).selectOption({ label: "Before" });
  await derived.getByLabel(/^Offset of/).fill("10");
  await derived.getByLabel(/^Offset of/).press("Enter");
  await expect(derived.locator(".st")).toContainText("− Before, +10 dB");
  await expect(derived.locator(".message")).toHaveCount(0);

  await openGroup(page, "Markers", card(page, address));
  const markers = page.getByRole("group", { name: "Markers" });
  await markers.getByRole("button", { name: "Add marker" }).click();
  await page.locator(".sect .shexpand", { hasText: "M1" }).click();
  await page.getByLabel("Trace of M1").selectOption({ label: "Before" });
  await expect(page.getByTestId("readout-corner").locator('[data-marker="M1"] .y')).toContainText(/\d/);
  await openGroup(page, "Traces", card(page, address));
  await page.getByLabel("Clear Before").click();
  await expect(derived.locator(".st")).not.toContainText("Before");
});

test("a load of a file that is not a frame shows the refusal", async ({ page }) => {
  await openTraces(page);
  await openTrace(page, 1);
  await page.getByLabel("Load a memory of Trace 1").setInputFiles({ name: "bad.rfb", mimeType: "application/octet-stream", buffer: Buffer.from("not a frame") });
  await expect(page.locator('[role="alert"]').first()).toContainText("frame message");
  // The refusal clears on the next layer-2 request, so the spec ends without an error banner.
  await store(page, 1);
  await expect(page.locator('[role="alert"]')).toHaveCount(0);
});

test("a trace whose memory is on another axis shows why its math does not apply", async ({ page }) => {
  const device = await openTraces(page);
  await store(page, 1);
  await page.getByLabel("Math of Trace 1").selectOption("-");
  await expect(sect(page, 1).locator(".st")).toContainText("− T1 mem 1");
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

/** Of M1 in the third tile's corner, read in one evaluate. */
async function vnaMarkerComplex(page: Page): Promise<[number, number]> {
  const row = tileOf(page, 3).getByTestId("readout-corner").locator('[data-marker="M1"]');
  await expect(row.locator(".u").nth(1)).toContainText("∠");
  const { y, unit } = await row.evaluate((el) => ({ y: el.querySelector(".y")?.textContent ?? "", unit: el.querySelectorAll(".u")[1]?.textContent ?? "" }));
  const number = (text: string): number => Number.parseFloat(text.replaceAll("−", "-"));
  return [number(y), number(unit.split("∠")[1] ?? "")];
}

async function storeAndDivide(page: Page): Promise<void> {
  await expect(tileOf(page, 3).locator(".plot-canvas")).toHaveAttribute("data-x-min", /\d/);
  await store(page, 2);
  await expect(mem(page, 2).locator(".nm")).toHaveValue("S21 mem 1");
  await page.getByLabel("Math of S21").selectOption("/");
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
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save S21 mem 1" }).click()]);
  expect(download.suggestedFilename()).toBe("S21 mem 1.rfb");
  await page.getByRole("button", { name: "Clear S21 mem 1" }).click();
  await openTrace(page, 2);
  await expect(page.getByLabel("Math of S21")).toHaveValue("");
  await page.getByLabel("Load a memory of S21").setInputFiles((await download.path())!);
  await expect(mem(page, 2)).toBeVisible();
  await page.getByLabel("Math of S21").selectOption("/");
  await expectUnity(page);
});
