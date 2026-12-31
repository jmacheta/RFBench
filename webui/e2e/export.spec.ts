import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { readFile } from "node:fs/promises";
import { applyPreset, card, writeSettings, openGroup, OwnServer, showRail, tileEntry } from "./helpers";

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
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);

async function openDevice(page: Page, address: string): Promise<string> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  return id;
}

async function downloadText(download: { path(): Promise<string | null> }): Promise<string> {
  return readFile((await download.path()) as string, "utf8");
}

/** The comments dropped; the first row is the header. */
function csvRows(text: string): string[][] {
  return text
    .split("\n")
    .filter((line) => line !== "" && !line.startsWith("# "))
    .map((line) => line.split(","));
}

/** The SI-prefixed mantissa with its unit. */
async function markerHz(row: Locator): Promise<number> {
  const factors: Record<string, number> = { Hz: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9 };
  const mantissa = Number(((await row.locator(".num.x").textContent()) ?? "").replaceAll("−", "-"));
  const unit = ((await row.locator(".u").first().textContent()) ?? "").trim();
  return mantissa * (factors[unit] ?? 1);
}

async function markerY(row: Locator): Promise<number> {
  return Number(((await row.locator(".num.y").textContent()) ?? "").replaceAll("−", "-"));
}

/** Both ends share one factor, a power of 1000: the plot's display prefix. */
async function expectXRange(plot: Locator, rows: string[][]): Promise<void> {
  const xs = rows.map((cells) => Number(cells[0]));
  const xMin = Number(await plot.getAttribute("data-x-min"));
  const xMax = Number(await plot.getAttribute("data-x-max"));
  const factor = xs[0] / xMin;
  expect(xs[xs.length - 1] / xMax).toBeCloseTo(factor, 6);
  expect([1, 1e3, 1e6, 1e9, 1e12].some((power) => Math.abs(factor / power - 1) < 1e-6)).toBe(true);
}

/** Dark or coloured pixels by rows of a tenth of the height. */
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

/** The page's width on white in any colour scheme, with something drawn from its head to its foot. */
async function expectPng(page: Page, download: { path(): Promise<string | null> }): Promise<void> {
  const ink = await inkRows(page, await readFile((await download.path()) as string));
  expect(ink.width).toBe(2126);
  expect(ink.corner).toEqual([255, 255, 255]);
  for (const row of ink.rows) {
    expect(row).toBeGreaterThan(50);
  }
}

/** So that the readouts and an export read one frozen frame. */
async function stopSweep(page: Page, address: string): Promise<void> {
  await showRail(page);
  const scope = card(page, address);
  await scope.getByRole("button", { name: "Stop", exact: true }).click();
  await expect(scope.getByRole("button", { name: "Run", exact: true })).toBeVisible();
}

/** Once its level reads as a number. */
async function markerRow(page: Page, index: number): Promise<Locator> {
  const row = tile(page, index).getByTestId("readout-corner").locator("[data-marker]").first();
  await expect(row.locator(".num.y")).toHaveText(/[-−]?\d/);
  return row;
}

test("the analyzer tile exports the frame on screen as CSV: the comment block, one column per drawn trace, the x range against the plot and a value against the marker readout", async ({ page }) => {
  await openDevice(page, "sim:analyzer");
  const plot = tile(page, 1).locator(".plot-canvas");
  await expect(plot).toHaveAttribute("data-series", "1");
  // A spectrum tile is no VNA tile.
  await expect(tile(page, 1).getByRole("button", { name: /Export Touchstone/ })).toHaveCount(0);
  // The chain rule places the marker on the sim's tone.
  await openGroup(page, "Markers", card(page, "sim:analyzer"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  const row = await markerRow(page, 1);
  // Before the readout is read and the file is written, so that both read the same frame.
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
  // T1: the marker's trace.
  expect(rows[0][1]).toBe("T1_dBm");
  expect(rows[0].length).toBe(Number(await plot.getAttribute("data-series")) + 1);
  expect(rows.length).toBeGreaterThan(1);
  await expectXRange(plot, rows.slice(1));
  const nearest = rows.slice(1).reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  expect(Math.abs(Number(nearest[0]) - markerX)).toBeLessThan(markerX * 1e-3);
  expect(Math.abs(Number(nearest[1]) - markerLevel)).toBeLessThanOrEqual(0.05);
});

test("a VNA tile exports the frame as CSV in the format shown and the raw data as Touchstone s1p", async ({ page }) => {
  await openDevice(page, "sim:vna?speed=5");
  const plot = tile(page, 1).locator("[data-vna-view]").first();
  await expect(plot).toHaveAttribute("data-channels", "S11");
  await expect(plot).toHaveAttribute("data-x-min", /\d/);
  await expect(await tileEntry(page, 1, /Export Touchstone/)).toHaveText("Touchstone (.s1p)");
  // The corner reads the marker's magnitude and phase.
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await page.getByRole("group", { name: "Markers" }).getByRole("button", { name: "Add marker" }).click();
  const row = await markerRow(page, 1);
  // Before the readout is read and the files are written, so that all read the same frame.
  await stopSweep(page, "sim:vna?speed=5");
  const markerX = await markerHz(row);
  const { mag, phase } = await row.evaluate((el) => ({
    mag: Number.parseFloat(((el.querySelector(".num.y")?.textContent ?? "")).replaceAll("−", "-")),
    phase: Number.parseFloat((((el.querySelectorAll(".u")[1]?.textContent ?? "").split("∠")[1] ?? "").replaceAll("−", "-"))),
  }));
  // The log-mag view shows one dB column.
  const [csv] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 1, /Export CSV/)).click()]);
  expect(csv.suggestedFilename()).toMatch(/^[A-Za-z0-9._-]+_s_parameters_\d{8}-\d{6}\.csv$/);
  const text = await downloadText(csv);
  const rows = csvRows(text);
  expect(rows[0]).toEqual(["frequency_Hz", "S11_dB"]);
  await expectXRange(plot, rows.slice(1));
  const nearest = rows.slice(1).reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  expect(Math.abs(Number(nearest[0]) - markerX)).toBeLessThan(markerX * 1e-3);
  expect(Math.abs(Number(nearest[1]) - mag)).toBeLessThanOrEqual(0.05);
  // The one reflection's raw re and im; the transmission is left out.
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
  const nearestTs = data.reduce((best, cells) => (Math.abs(Number(cells[0]) - markerX) < Math.abs(Number(best[0]) - markerX) ? cells : best));
  const magnitude = 10 ** (mag / 20);
  expect(Math.abs(Number(nearestTs[1]) - magnitude * Math.cos((phase * Math.PI) / 180))).toBeLessThanOrEqual(0.02);
  expect(Math.abs(Number(nearestTs[2]) - magnitude * Math.sin((phase * Math.PI) / 180))).toBeLessThanOrEqual(0.02);
});

test("the VNA tile exports s2p once all four S-parameters are measured", async ({ page }) => {
  const device = await openDevice(page, "sim:vna?speed=5");
  const button = await tileEntry(page, 1, /Export Touchstone/);
  await expect(button).toHaveText("Touchstone (.s1p)");
  await writeSettings(server, device, [["s_parameters.select", "full"]]);
  // The frame's channels follow the schema: the plan turns s2p and the button names the file.
  await expect(button).toHaveText("Touchstone (.s2p)");
  const [ts] = await Promise.all([page.waitForEvent("download"), button.click()]);
  expect(ts.suggestedFilename()).toMatch(/\.s2p$/);
  const lines = (await downloadText(ts)).split("\n").filter((line) => line !== "");
  expect(lines[1]).toBe("! uncalibrated");
  expect(lines[2]).toBe("# Hz S RI R 50");
  const data = lines.slice(3).map((line) => line.split(" "));
  expect(data.length).toBeGreaterThan(1);
  // The frequency and four re, im pairs.
  expect(data.every((cells) => cells.length === 9)).toBe(true);
});

/** Its size, and its resolution from the pHYs chunk. */
function pngFacts(bytes: Buffer): { width: number; height: number; perMetre: number } {
  const at = bytes.indexOf("pHYs");
  return { width: bytes.readUInt32BE(16), height: bytes.readUInt32BE(20), perMetre: at < 0 ? 0 : bytes.readUInt32BE(at + 4) };
}

test("the export dialog saves the chosen plots of every tab and device at the chosen size", async ({ page }) => {
  await openDevice(page, "sim:analyzer");
  await expect(tile(page, 1).locator(".plot-canvas")).toHaveAttribute("data-series", "1");
  await applyPreset(page, "2 stacked");
  // the second tab, of another device
  await openDevice(page, "sim:vna?speed=5");
  await expect(tile(page, 1).locator("[data-vna-view]").first()).toHaveAttribute("data-channels", "S11");
  const dialog = page.getByRole("dialog", { name: "Export" });
  const size = dialog.getByTestId("export-size");
  // The text is empty while the picture is drawn.
  const heightOf = async (): Promise<number> => {
    let height = 0;
    await expect.poll(async () => (height = Number(/× (\d+)/.exec((await size.textContent()) ?? "")?.[1] ?? 0))).toBeGreaterThan(0);
    return height;
  };
  const save = async (): Promise<{ name: string; file: { path(): Promise<string | null> } }> => {
    const [file] = await Promise.all([page.waitForEvent("download"), dialog.getByRole("button", { name: "Save PNG" }).click()]);
    await expect(dialog).toBeHidden();
    return { name: file.suggestedFilename(), file };
  };
  const mounted = await page.locator("section.tile").count();

  await page.getByRole("button", { name: "Export", exact: true }).click();
  await expect(dialog.getByRole("group", { name: "Plots" }).getByRole("checkbox", { disabled: true })).toHaveCount(0);
  await expect(dialog.getByRole("group", { name: /^Simulated .* · / })).toHaveCount(2); // the traces by device
  const all = await save();
  expect(all.name).toMatch(/^rfbench_export_\d{8}-\d{6}\.png$/);
  await expectPng(page, all.file);
  const full = pngFacts(await readFile((await all.file.path()) as string));
  expect(full).toMatchObject({ width: 2126, perMetre: 11811 });
  await expect(page.locator("section.tile")).toHaveCount(mounted);

  // one tile: its plot alone, and the settings are kept
  await (await tileEntry(page, 1, /Export PNG/)).click();
  await expect.poll(heightOf).toBeLessThan(full.height / 2);
  const withMore = await heightOf();
  await dialog.getByRole("checkbox", { name: "Settings" }).uncheck();
  await dialog.getByRole("checkbox", { name: "Trace table" }).uncheck();
  await expect.poll(heightOf).toBeLessThan(withMore);
  await dialog.getByLabel("Resolution").selectOption("150");
  await dialog.getByRole("spinbutton", { name: "Width" }).fill("90");
  await dialog.getByRole("spinbutton", { name: "Width" }).press("Enter");
  await expect(size).toHaveText(/^531 × /);
  // a trace left out takes its line with it
  const blue = (): Promise<number> =>
    dialog.locator("canvas").evaluate((canvas: HTMLCanvasElement) => {
      const data = canvas.getContext("2d")!.getImageData(0, 0, canvas.width, canvas.height).data;
      let count = 0;
      for (let at = 0; at < data.length; at += 4) {
        count += data[at + 2] > data[at] + 100 ? 1 : 0;
      }
      return count;
    });
  expect(await blue()).toBeGreaterThan(100);
  await dialog.getByRole("checkbox", { name: "S11", exact: true }).uncheck();
  await expect.poll(async () => (await size.textContent()) === "" ? -1 : await blue()).toBe(0);
  const one = await save();
  expect(one.name).toMatch(/_s_parameters_\d{8}-\d{6}\.png$/);
  expect(pngFacts(await readFile((await one.file.path()) as string))).toMatchObject({ width: 531, perMetre: 5906 });
});

test("an exported picture is named by the sweep it shows", async ({ page }) => {
  let later = false;
  let renamed = 0;
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    server.onMessage((message) => {
      if (typeof message === "string" || !later) {
        socket.send(message);
        return;
      }
      const length = message.readUInt32LE(0);
      const header = JSON.parse(message.subarray(4, 4 + length).toString());
      const head = Buffer.from(JSON.stringify({ ...header, time: "2099-01-01T00:00:00Z" }));
      const prefix = Buffer.alloc(4);
      prefix.writeUInt32LE(head.length);
      socket.send(Buffer.concat([prefix, head, Buffer.alloc((4 - (head.length % 4)) % 4), message.subarray(4 + length + ((4 - (length % 4)) % 4))]));
      ++renamed;
    });
  });
  await openDevice(page, "sim:analyzer");
  await expect(tile(page, 1).locator(".plot-canvas")).toHaveAttribute("data-series", "1");
  await page.getByRole("button", { name: "Export", exact: true }).click();
  const dialog = page.getByRole("dialog", { name: "Export" });
  await expect(dialog.getByTestId("export-size")).toHaveText(/× \d/);
  later = true;
  await expect.poll(() => renamed).toBeGreaterThan(1); // a later sweep has arrived
  const [file] = await Promise.all([page.waitForEvent("download"), dialog.getByRole("button", { name: "Save PNG" }).click()]);
  expect(file.suggestedFilename()).not.toContain("2099");
});
