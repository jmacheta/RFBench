import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { readFile } from "node:fs/promises";
import { applyPreset, card, controlWrite, openGroup, OwnServer, showRail } from "./helpers";
import { composeLayout } from "../src/lib/screenshot";

// The tile exports: the CSV of the frame on screen, the Touchstone of a VNA frame's raw data and the tile's PNG
// screenshot. The spec runs its own server (RFBENCH_PORT + 100, the shared e2e pattern). Every test fails on a
// console error, a page error or an error banner.

const server = new OwnServer();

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

/** Opens a sim device through the protocol and lands on its device screen. */
async function openDevice(page: Page, address: string): Promise<string> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  return id;
}

/** The text of a downloaded file. */
async function downloadText(download: { path(): Promise<string | null> }): Promise<string> {
  return readFile((await download.path()) as string, "utf8");
}

/** The rows of a CSV text as cells: the comments dropped; the first row is the header. */
function csvRows(text: string): string[][] {
  return text
    .split("\n")
    .filter((line) => line !== "" && !line.startsWith("# "))
    .map((line) => line.split(","));
}

/** A readout corner row's marker x in Hz: the SI-prefixed mantissa with its unit. */
async function markerHz(row: Locator): Promise<number> {
  const factors: Record<string, number> = { Hz: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9 };
  const mantissa = Number(((await row.locator(".num.x").textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-"));
  const unit = ((await row.locator(".u").first().textContent()) ?? "").trim();
  return mantissa * (factors[unit] ?? 1);
}

/** A readout corner row's level as a number: the comma decimal and the U+2212 minus of the readout. */
async function markerY(row: Locator): Promise<number> {
  return Number(((await row.locator(".num.y").textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-"));
}

/** The CSV x range against the plot's: both ends share one factor, a power of 1000 — the plot's display prefix. */
async function expectXRange(plot: Locator, rows: string[][]): Promise<void> {
  const xs = rows.map((cells) => Number(cells[0]));
  const xMin = Number(await plot.getAttribute("data-x-min"));
  const xMax = Number(await plot.getAttribute("data-x-max"));
  const factor = xs[0] / xMin;
  expect(xs[xs.length - 1] / xMax).toBeCloseTo(factor, 6);
  expect([1, 1e3, 1e6, 1e9, 1e12].some((power) => Math.abs(factor / power - 1) < 1e-6)).toBe(true);
}

/** A rectangle of the PNG in pixels: its x, its y, its width and its height. */
interface PlotRect {
  x: number;
  y: number;
  w: number;
  h: number;
}

/** The ink in the PNG's plot rectangles: pixels that differ from the background — a blank plot holds none. Decoded in the page, on a canvas. */
async function plotInk(page: Page, bytes: Buffer, rects: PlotRect[]): Promise<number> {
  // The argument is a typed tuple: evaluate hands it to the page function as one.
  const arg: [string, PlotRect[]] = [bytes.toString("base64"), rects];
  return page.evaluate(
    async ([b64, rectangles]) => {
      const image = new Image();
      image.src = `data:image/png;base64,${b64}`;
      await image.decode();
      const canvas = document.createElement("canvas");
      canvas.width = image.naturalWidth;
      canvas.height = image.naturalHeight;
      const context = canvas.getContext("2d");
      if (context === null) {
        return -1;
      }
      context.drawImage(image, 0, 0);
      const data = context.getImageData(0, 0, canvas.width, canvas.height).data;
      const background = [data[0], data[1], data[2]];
      let ink = 0;
      for (const rect of rectangles) {
        for (let y = Math.max(0, rect.y); y < Math.min(canvas.height, rect.y + rect.h); ++y) {
          for (let x = Math.max(0, rect.x); x < Math.min(canvas.width, rect.x + rect.w); ++x) {
            const offset = (y * canvas.width + x) * 4;
            const diff = Math.abs(data[offset] - background[0]) + Math.abs(data[offset + 1] - background[1]) + Math.abs(data[offset + 2] - background[2]);
            if (diff > 12) {
              ++ink;
            }
          }
        }
      }
      return ink;
    },
    arg,
  );
}

/**
 * The downloaded PNG: its signature, its size against the tile's canvases at the page's pixel ratio — the layout the
 * screenshot composes to — and ink in the plot rectangles: a blank plot holds none.
 */
async function expectPng(page: Page, download: { path(): Promise<string | null> }, canvases: Locator): Promise<void> {
  const bytes = await readFile((await download.path()) as string);
  expect([...bytes.subarray(0, 8)].join(",")).toBe("137,80,78,71,13,10,26,10");
  const dpr = await page.evaluate(() => window.devicePixelRatio || 1);
  const sizes = await canvases.evaluateAll((elements) =>
    elements
      .filter((el) => el instanceof HTMLCanvasElement && el.width > 0 && el.height > 0)
      .map((el) => ({ w: Math.round((el as HTMLCanvasElement).clientWidth * (window.devicePixelRatio || 1)), h: Math.round((el as HTMLCanvasElement).clientHeight * (window.devicePixelRatio || 1)) })),
  );
  expect(sizes.length).toBeGreaterThan(0);
  // The width and the canvas rectangles do not depend on the text lines' count; the height does, so it only gets the floor.
  const layout = composeLayout(sizes, dpr, 0);
  expect(bytes.readUInt32BE(16)).toBe(layout.width);
  expect(bytes.readUInt32BE(20)).toBeGreaterThan(sizes.reduce((sum, size) => sum + size.h, 0));
  expect(await plotInk(page, bytes, layout.rects)).toBeGreaterThan(50);
  // The text band under the canvases holds ink of its own: the provenance line, the waterfall's axis and colour bar,
  // the badges and the readout corner's rows are written into the picture.
  const last = layout.rects[layout.rects.length - 1];
  expect(await plotInk(page, bytes, [{ x: 0, y: last.y + last.h, w: layout.width, h: layout.height }])).toBeGreaterThan(0);
}

/** Takes control of the device and stops its sweep, so the readouts and an export read one frozen frame. */
async function stopSweep(page: Page, address: string): Promise<void> {
  await showRail(page);
  const scope = card(page, address);
  const take = scope.getByRole("button", { name: "Take control" });
  if ((await take.count()) > 0) {
    await take.click();
  }
  await scope.getByRole("button", { name: "Stop", exact: true }).click();
  await expect(scope.getByRole("button", { name: "Run", exact: true })).toBeVisible();
}

/** The tile's first readout corner row with a found marker, once its level reads as a number. */
async function markerRow(page: Page, index: number): Promise<Locator> {
  const row = tile(page, index).getByTestId("readout-corner").locator("[data-marker]").first();
  await expect(row.locator(".num.y")).toHaveText(/[-−]?\d/, { timeout: 10_000 });
  return row;
}

test("the analyzer tile exports the frame on screen as CSV: the comment block, one column per drawn trace, the x range against the plot and a value against the marker readout", async ({ page }) => {
  await openDevice(page, "sim:analyzer");
  const plot = tile(page, 1).locator(".plot-canvas");
  await expect(plot).toHaveAttribute("data-series", "1", { timeout: 10_000 });
  // A spectrum tile is no VNA tile: no Touchstone action on it.
  await expect(tile(page, 1).getByRole("button", { name: /Export Touchstone/ })).toHaveCount(0);
  // A marker gives the value check: the chain rule places it on the sim's tone.
  await openGroup(page, "Markers", card(page, "sim:analyzer"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  const row = await markerRow(page, 1);
  // One frozen frame: the sweep stops before the readout is read and the file is written, so both read the same frame.
  await stopSweep(page, "sim:analyzer");
  const markerX = await markerHz(row);
  const markerLevel = await markerY(row);
  const [download] = await Promise.all([page.waitForEvent("download"), tile(page, 1).getByRole("button", { name: /Export CSV/ }).click()]);
  expect(download.suggestedFilename()).toMatch(/^[A-Za-z0-9._-]+_spectrum_\d{8}-\d{6}\.csv$/);
  const text = await downloadText(download);
  const lines = text.split("\n");
  expect(lines[0]).toMatch(/^# device=.+/);
  expect(lines[1]).toBe("# stream=spectrum");
  expect(lines[2]).toMatch(/^# time=\d{4}-\d{2}-\d{2}T/);
  expect(lines.some((line) => line.startsWith("# sweep.center="))).toBe(true);
  expect(lines.some((line) => line.startsWith("# sweep.span="))).toBe(true);
  expect(lines.some((line) => line.startsWith("# rbw="))).toBe(true);
  const rows = csvRows(text);
  expect(rows[0][0]).toBe("frequency_Hz");
  // The processed frame's trace column carries its trace number, T1: the marker's trace.
  expect(rows[0][1]).toBe("T1_dBm");
  expect(rows[0].length).toBe(Number(await plot.getAttribute("data-series")) + 1);
  expect(rows.length).toBeGreaterThan(1);
  await expectXRange(plot, rows.slice(1));
  // One value against the readout: the CSV row at the marker's x holds its level.
  const nearest = rows.slice(1).reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  expect(Math.abs(Number(nearest[0]) - markerX)).toBeLessThan(markerX * 1e-3);
  expect(Math.abs(Number(nearest[1]) - markerLevel)).toBeLessThanOrEqual(0.05);
});

test("a VNA tile exports the frame as CSV in the format shown and the raw data as Touchstone s1p", async ({ page }) => {
  await openDevice(page, "sim:vna?speed=5");
  const plot = tile(page, 1).locator("[data-vna-view]").first();
  await expect(plot).toHaveAttribute("data-channels", "S11", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-min", /\d/, { timeout: 10_000 });
  await expect(tile(page, 1).getByRole("button", { name: /Export Touchstone/ })).toHaveText("S1P");
  // A marker on S11 gives the value checks: the corner reads its magnitude and phase.
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  const row = await markerRow(page, 1);
  // One frozen frame: the sweep stops before the readout is read and the files are written, so all read the same frame.
  await stopSweep(page, "sim:vna?speed=5");
  const markerX = await markerHz(row);
  const { mag, phase } = await row.evaluate((el) => ({
    mag: Number.parseFloat(((el.querySelector(".num.y")?.textContent ?? "")).replaceAll(",", ".").replaceAll("−", "-")),
    phase: Number.parseFloat((((el.querySelectorAll(".u")[1]?.textContent ?? "").split("∠")[1] ?? "").replaceAll(",", ".").replaceAll("−", "-"))),
  }));
  // The CSV: the one dB column the log-mag view shows, the x range against the plot, the value against the readout.
  const [csv] = await Promise.all([page.waitForEvent("download"), tile(page, 1).getByRole("button", { name: /Export CSV/ }).click()]);
  expect(csv.suggestedFilename()).toMatch(/^[A-Za-z0-9._-]+_s_parameters_\d{8}-\d{6}\.csv$/);
  const text = await downloadText(csv);
  const rows = csvRows(text);
  expect(rows[0]).toEqual(["frequency_Hz", "S11_dB"]);
  await expectXRange(plot, rows.slice(1));
  const nearest = rows.slice(1).reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  expect(Math.abs(Number(nearest[0]) - markerX)).toBeLessThan(markerX * 1e-3);
  expect(Math.abs(Number(nearest[1]) - mag)).toBeLessThanOrEqual(0.05);
  // The Touchstone of the smith tile: the raw re and im of the one reflection, the transmission left out.
  const points = await tile(page, 2).locator("canvas[data-vna-view]").getAttribute("data-points");
  const [ts] = await Promise.all([page.waitForEvent("download"), tile(page, 2).getByRole("button", { name: /Export Touchstone/ }).click()]);
  expect(ts.suggestedFilename()).toMatch(/\.s1p$/);
  const lines = (await downloadText(ts)).split("\n").filter((line) => line !== "");
  expect(lines[0]).toMatch(/^! .*device/);
  expect(lines[1]).toBe("# Hz S RI R 50");
  const data = lines.slice(2).map((line) => line.split(" "));
  expect(data.length).toBe(Number(points));
  expect(data.every((cells) => cells.length === 3)).toBe(true);
  // One value against the readout: the re and im at the marker's x, from its magnitude and phase.
  const nearestTs = data.reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  const magnitude = 10 ** (mag / 20);
  expect(Math.abs(Number(nearestTs[1]) - magnitude * Math.cos((phase * Math.PI) / 180))).toBeLessThanOrEqual(0.02);
  expect(Math.abs(Number(nearestTs[2]) - magnitude * Math.sin((phase * Math.PI) / 180))).toBeLessThanOrEqual(0.02);
});

test("the VNA tile exports s2p once all four S-parameters are measured", async ({ page }) => {
  const device = await openDevice(page, "sim:vna?speed=5");
  const button = tile(page, 1).getByRole("button", { name: /Export Touchstone/ });
  await expect(button).toHaveText("S1P", { timeout: 10_000 });
  await controlWrite(server, device, [["s_parameters.select", "full"]]);
  // The frame's channels follow the schema: the plan turns s2p and the button names the file.
  await expect(button).toHaveText("S2P", { timeout: 10_000 });
  const [ts] = await Promise.all([page.waitForEvent("download"), button.click()]);
  expect(ts.suggestedFilename()).toMatch(/\.s2p$/);
  const lines = (await downloadText(ts)).split("\n").filter((line) => line !== "");
  expect(lines[1]).toBe("# Hz S RI R 50");
  const data = lines.slice(2).map((line) => line.split(" "));
  expect(data.length).toBeGreaterThan(1);
  // One frequency and the four parameters' re and im, in the spec's order.
  expect(data.every((cells) => cells.length === 9)).toBe(true);
});

test("every tile saves its screenshot as a PNG: the canvases composed with a header line and the readout text", async ({ page }) => {
  await openDevice(page, "sim:analyzer");
  const plot = tile(page, 1).locator(".plot-canvas");
  await expect(plot).toHaveAttribute("data-series", "1", { timeout: 10_000 });
  const [png] = await Promise.all([page.waitForEvent("download"), tile(page, 1).getByRole("button", { name: /Save PNG/ }).click()]);
  expect(png.suggestedFilename()).toMatch(/^[A-Za-z0-9._-]+_spectrum_\d{8}-\d{6}\.png$/);
  await expectPng(page, png, tile(page, 1).locator("canvas"));
  // The waterfall tile saves its own: the "2 stacked" preset puts the trace over its waterfall.
  await applyPreset(page, "2 stacked");
  const waterfall = tile(page, 2).locator("canvas[data-waterfall]");
  await expect
    .poll(async () => Number((await waterfall.getAttribute("data-rows")) ?? 0), { timeout: 10_000 })
    .toBeGreaterThan(0);
  const [shot] = await Promise.all([page.waitForEvent("download"), tile(page, 2).getByRole("button", { name: /Save PNG/ }).click()]);
  expect(shot.suggestedFilename()).toMatch(/\.png$/);
  await expectPng(page, shot, tile(page, 2).locator("canvas"));
});