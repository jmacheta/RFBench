import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { readFile } from "node:fs/promises";
import { applyPreset, card, writeSettings, openGroup, OwnServer, showRail, tileEntry } from "./helpers";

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
  const mantissa = Number(((await row.locator(".num.x").textContent()) ?? "").replaceAll("−", "-"));
  const unit = ((await row.locator(".u").first().textContent()) ?? "").trim();
  return mantissa * (factors[unit] ?? 1);
}

/** A readout corner row's level as a number: the comma decimal and the U+2212 minus of the readout. */
async function markerY(row: Locator): Promise<number> {
  return Number(((await row.locator(".num.y").textContent()) ?? "").replaceAll("−", "-"));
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

/** The dark or coloured pixels of a PNG by rows of a tenth of its height, decoded in the page. */
async function inkRows(page: Page, bytes: Buffer): Promise<{ width: number; corner: number[]; rows: number[] }> {
  return page.evaluate(async (b64) => {
    const image = new Image();
    image.src = `data:image/png;base64,${b64}`;
    await image.decode();
    const canvas = document.createElement("canvas");
    canvas.width = image.naturalWidth;
    canvas.height = image.naturalHeight;
    const context = canvas.getContext("2d") as CanvasRenderingContext2D;
    context.drawImage(image, 0, 0);
    const data = context.getImageData(0, 0, canvas.width, canvas.height).data;
    const rows = Array.from({ length: 10 }, () => 0);
    for (let offset = 0; offset < data.length; offset += 4) {
      if (Math.min(data[offset], data[offset + 1], data[offset + 2]) < 160) {
        ++rows[Math.floor((offset / data.length) * 10)];
      }
    }
    return { width: canvas.width, corner: [...data.slice(0, 3)], rows };
  }, bytes.toString("base64"));
}

/** A picture: a PNG of the page's width on white in any colour scheme, with something drawn from its head to its foot. */
async function expectPng(page: Page, download: { path(): Promise<string | null> }): Promise<void> {
  const ink = await inkRows(page, await readFile((await download.path()) as string));
  expect(ink.width).toBe(2160);
  expect(ink.corner).toEqual([255, 255, 255]);
  for (const row of ink.rows) {
    expect(row).toBeGreaterThan(50);
  }
}

/** Stops the device's sweep, so the readouts and an export read one frozen frame. */
async function stopSweep(page: Page, address: string): Promise<void> {
  await showRail(page);
  const scope = card(page, address);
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
  const [download] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 1, /Export CSV/)).click()]);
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
  await expect(await tileEntry(page, 1, /Export Touchstone/)).toHaveText("Touchstone (.s1p)");
  // A marker on S11 gives the value checks: the corner reads its magnitude and phase.
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  const row = await markerRow(page, 1);
  // One frozen frame: the sweep stops before the readout is read and the files are written, so all read the same frame.
  await stopSweep(page, "sim:vna?speed=5");
  const markerX = await markerHz(row);
  const { mag, phase } = await row.evaluate((el) => ({
    mag: Number.parseFloat(((el.querySelector(".num.y")?.textContent ?? "")).replaceAll("−", "-")),
    phase: Number.parseFloat((((el.querySelectorAll(".u")[1]?.textContent ?? "").split("∠")[1] ?? "").replaceAll("−", "-"))),
  }));
  // The CSV: the one dB column the log-mag view shows, the x range against the plot, the value against the readout.
  const [csv] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 1, /Export CSV/)).click()]);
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
  const [ts] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 2, /Export Touchstone/)).click()]);
  expect(ts.suggestedFilename()).toMatch(/\.s1p$/);
  const lines = (await downloadText(ts)).split("\n").filter((line) => line !== "");
  expect(lines[0]).toMatch(/^! .*device/);
  expect(lines[1]).toBe("! uncalibrated");
  expect(lines[2]).toBe("# Hz S RI R 50");
  const data = lines.slice(3).map((line) => line.split(" "));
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
  const button = await tileEntry(page, 1, /Export Touchstone/);
  await expect(button).toHaveText("Touchstone (.s1p)", { timeout: 10_000 });
  await writeSettings(server, device, [["s_parameters.select", "full"]]);
  // The frame's channels follow the schema: the plan turns s2p and the button names the file.
  await expect(button).toHaveText("Touchstone (.s2p)", { timeout: 10_000 });
  const [ts] = await Promise.all([page.waitForEvent("download"), button.click()]);
  expect(ts.suggestedFilename()).toMatch(/\.s2p$/);
  const lines = (await downloadText(ts)).split("\n").filter((line) => line !== "");
  expect(lines[1]).toBe("! uncalibrated");
  expect(lines[2]).toBe("# Hz S RI R 50");
  const data = lines.slice(3).map((line) => line.split(" "));
  expect(data.length).toBeGreaterThan(1);
  // One frequency and the four parameters' re and im, in the spec's order.
  expect(data.every((cells) => cells.length === 9)).toBe(true);
});

test("a tile and a tab save their picture as a PNG page", async ({ page }) => {
  await openDevice(page, "sim:analyzer");
  const plot = tile(page, 1).locator(".plot-canvas");
  await expect(plot).toHaveAttribute("data-series", "1", { timeout: 10_000 });
  const [png] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 1, /Save PNG/)).click()]);
  expect(png.suggestedFilename()).toMatch(/^[A-Za-z0-9._-]+_spectrum_\d{8}-\d{6}\.png$/);
  await expectPng(page, png);
  // The waterfall tile saves its own: the "2 stacked" preset puts the trace over its waterfall.
  await applyPreset(page, "2 stacked");
  const waterfall = tile(page, 2).locator("canvas[data-waterfall]");
  await expect
    .poll(async () => Number((await waterfall.getAttribute("data-rows")) ?? 0), { timeout: 10_000 })
    .toBeGreaterThan(0);
  const [shot] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 2, /Save PNG/)).click()]);
  expect(shot.suggestedFilename()).toMatch(/\.png$/);
  await expectPng(page, shot);
  // The whole tab goes into one picture as well.
  await page.getByRole("button", { name: /^Layout/ }).click();
  const [both] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name: "Save picture of the tab" }).click()]);
  expect(both.suggestedFilename()).toMatch(/_tab_\d{8}-\d{6}\.png$/);
  await expectPng(page, both);
});
