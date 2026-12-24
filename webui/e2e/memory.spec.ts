import { expect, test as base, type Locator, type Page } from "@playwright/test";
import * as fs from "node:fs";
import { card, writeSettings, openGroup, OwnServer, showRail, openMemories } from "./helpers";

// The memory sections of the Traces chip: storing a trace into a memory with "→ MEM", the section with its slot, time
// and source trace, the show switch drawing the memory beside the live trace, saving and loading a slot back, the
// refusal of a file that is not a frame, and the reason of a trace math whose memory does not match the frame. The spec
// runs its own server; every test fails on a console error, a page error or an error banner.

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

test("a stored memory is drawn beside the live trace, and its show switch takes the line away", async ({ page }) => {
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

test("a memory saved and loaded back keeps its place in the chip", async ({ page }) => {
  await openTraces(page);
  await storeFrom(page, 1);
  await mem(page, "MEM1").locator(".shexpand").click();
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save MEM1" }).click()]);
  const path = await download.path();
  expect(path).not.toBeNull();
  // The trash clears the slot: it reads "empty"; the load brings the file back.
  await mem(page, "MEM1").getByRole("button", { name: "Clear MEM1" }).click();
  await openMemories(page);
  await expect(mem(page, "MEM1").locator(".st")).toHaveText("MEM1 · empty", { useInnerText: false });
  await page.getByLabel("Load MEM1").setInputFiles(path as string);
  await expect(mem(page, "MEM1").locator(".st")).toContainText("from T1");
});

test("a load of a file that is not a frame shows the refusal", async ({ page }) => {
  await openTraces(page);
  await storeFrom(page, 1); // MEM1 taken; the next store goes to MEM2, so the refusal clears on a store that works
  await mem(page, "MEM1").locator(".shexpand").click();
  await page.getByLabel("Load MEM1").setInputFiles({ name: "bad.rfb", mimeType: "application/octet-stream", buffer: Buffer.from("not a frame") });
  await expect(page.locator('[role="alert"]').first()).toContainText("frame message");
  // The refusal clears on the next layer-2 request, so the spec ends without an error banner.
  await storeFrom(page, 1);
  await expect(page.locator('[role="alert"]')).toHaveCount(0);
});

test("a trace math whose memory does not match the frame shows its reason under the Math select", async ({ page }) => {
  const device = await openTraces(page);
  // A server trace averaging on the device's channel, then the memory stored from it: both frames carry the same
  // channels, so the math's channel rule fits and only the x axis can break it.
  await traces(page).getByRole("button", { name: "Add trace" }).click();
  await sect(page, 2).locator(".shexpand").click();
  await page.getByLabel("Mode of trace 2").selectOption("average");
  // The store takes the last processed frame: wait until the plot drew one (two series), so the memory holds the same
  // channels as the frames the math runs on.
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await storeFrom(page, 1);
  await page.getByLabel("Math of trace 2").selectOption("mem");
  await expect(sect(page, 2).locator(".message")).toHaveCount(0);
  await writeSettings(server, device, [["sweep.stop", 105e6]]); // the sim's window is 88–108 MHz; the memory holds 88–108
  await expect(sect(page, 2)).toContainText("the memory's x axis does not match the frame's");
});

const tileOf = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);
/** The VNA's Data section of the Traces chip, opened. */
const dataSect = (page: Page): Locator => traces(page).locator(".sect[data-trace-data]");

/** Opens the sim VNA and its Traces chip, with the Data section open. */
async function openVnaTraces(page: Page): Promise<void> {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  await openGroup(page, "Traces", card(page, "sim:vna?speed=5"));
  await dataSect(page).locator(".shexpand").click();
}

/** The magnitude (dB) and phase (°) of marker M1 in the third tile's corner, both cells read in one evaluate. */
async function vnaMarkerComplex(page: Page): Promise<[number, number]> {
  const row = tileOf(page, 3).getByTestId("readout-corner").locator('[data-marker="M1"]');
  await expect(row.locator(".u").nth(1)).toContainText("∠");
  const { y, unit } = await row.evaluate((el) => ({ y: el.querySelector(".y")?.textContent ?? "", unit: el.querySelectorAll(".u")[1]?.textContent ?? "" }));
  const number = (text: string): number => Number.parseFloat(text.replaceAll(",", ".").replaceAll("−", "-"));
  return [number(y), number(unit.split("∠")[1] ?? "")];
}

/** Stores the VNA data into a memory once the tiles drew a frame, and sets the stream's math to data / MEM1. */
async function storeAndDivide(page: Page): Promise<void> {
  await expect(tileOf(page, 3).locator(".plot-canvas")).toHaveAttribute("data-x-min", /\d/);
  await dataSect(page).getByRole("button", { name: "Store the data into a memory" }).click();
  await expect(mem(page, "MEM1").locator(".st")).toContainText("MEM1 ·");
  await page.getByLabel("Trace math").selectOption("MEM1");
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
}

test("the VNA data / memory reads about 0 dB / 0°", async ({ page }) => {
  await openVnaTraces(page);
  await storeAndDivide(page);
  const [magnitude, phase] = await vnaMarkerComplex(page);
  expect(Math.abs(magnitude)).toBeLessThan(0.1);
  expect(Math.abs(phase)).toBeLessThan(1);
});

test("a VNA memory saved and loaded back still reads about 0 dB / 0°", async ({ page }) => {
  await openVnaTraces(page);
  await storeAndDivide(page);
  await openGroup(page, "Traces", card(page, "sim:vna?speed=5"));
  if ((await dataSect(page).locator(".shexpand").getAttribute("aria-expanded")) !== "true") {
    await dataSect(page).locator(".shexpand").click();
  }
  await mem(page, "MEM1").locator(".shexpand").click();
  const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save MEM1" }).click()]);
  const path = await download.path();
  expect(path).not.toBeNull();
  // The slot empties: the math reports it until the saved file is loaded back.
  await mem(page, "MEM1").getByRole("button", { name: "Clear MEM1" }).click();
  await openMemories(page);
  await expect(dataSect(page)).toContainText("memory MEM1 holds no trace");
  await page.getByLabel("Load MEM1").setInputFiles(path as string);
  await expect(dataSect(page)).not.toContainText("memory MEM1 holds no trace");
  const [magnitude, phase] = await vnaMarkerComplex(page);
  expect(Math.abs(magnitude)).toBeLessThan(0.1);
  expect(Math.abs(phase)).toBeLessThan(1);
});
