import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { applyPreset, card, writeSettings, openGroup, OwnServer, showRail } from "./helpers";

const server = new OwnServer(18550);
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
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

interface Received {
  header: { sequence: number; x: { start: number; stop: number; count: number }; measure?: { traces: { count: number }[] } };
  values: number[];
}

/**
 * From a socket of the page's own, until `wanted` frames passed `accept`, a JavaScript expression over the header `h`.
 * `settings` are measure.set params; null: the device's frames.
 */
async function receive(page: Page, device: string, settings: Record<string, unknown> | null, accept: string, wanted: number): Promise<Received[]> {
  return page.evaluate(
    ([device, settings, accept, wanted]) =>
      new Promise<Received[]>((resolve, reject) => {
        const test = new Function("h", `return ${accept};`) as (header: unknown) => boolean;
        const socket = new WebSocket(`ws://${location.host}/ws`);
        socket.binaryType = "arraybuffer";
        const got: Received[] = [];
        socket.onerror = () => reject(new Error("socket"));
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { protocol: 2 } }));
        socket.onmessage = (event) => {
          if (typeof event.data === "string") {
            const message = JSON.parse(event.data);
            if (message.id === 1) {
              socket.send(JSON.stringify({ id: 2, method: "device.watch", params: { device } }));
            } else if (message.id === 2 && settings !== null) {
              socket.send(JSON.stringify({ id: 3, method: "measure.set", params: { device, stream: "spectrum", ...settings } }));
            }
            return;
          }
          const view = new DataView(event.data as ArrayBuffer);
          const length = view.getUint32(0, true);
          const header = JSON.parse(new TextDecoder().decode(new Uint8Array(event.data as ArrayBuffer, 4, length)));
          if (!test(header)) {
            return;
          }
          const offset = 4 + length + ((4 - (length % 4)) % 4);
          const values = Array.from(new Float32Array((event.data as ArrayBuffer).slice(offset, offset + 4 * header.x.count)));
          got.push({ header, values });
          if (got.length === wanted) {
            socket.close();
            resolve(got);
          }
        };
      }),
    [device, settings, accept, wanted] as const,
  );
}

/** Of the levels more than 1 MHz from the tone, in dB. */
function noiseSpread(frame: Received): number {
  const { start, stop, count } = frame.header.x;
  const noise = frame.values.filter((_, index) => Math.abs(start + ((stop - start) * index) / (count - 1) - 100e6) > 1e6);
  const mean = noise.reduce((sum, value) => sum + value, 0) / noise.length;
  return Math.sqrt(noise.reduce((sum, value) => sum + (value - mean) ** 2, 0) / noise.length);
}

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);
const line = (page: Page) => page.getByTestId("trace-provenance").first();
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);
const sect = (page: Page, id: string): Locator => page.getByRole("group", { name: "Markers" }).locator(`.sect[data-marker="${id}"]`);

/** For the numbers the specs read back. */
const si_units: Record<string, number> = { "": 1, ns: 1e-9, µs: 1e-6, ms: 1e-3, s: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9, THz: 1e12 };

/**
 * The x cell splits into a mantissa and a unit column (`96.5` + `MHz`); the others hold the whole number. Both are read in
 * one evaluate, so a frame between the reads cannot mix them.
 */
const numberIn = async (page: Page, id: string, cell: string): Promise<number> => {
  const target = row(page, id);
  const { text, unit } = await target.evaluate(
    (el, selector) => ({
      text: el.querySelector(selector)?.textContent ?? "",
      unit: el.querySelector(".u")?.textContent ?? "",
    }),
    cell,
  );
  const value = text.replaceAll("−", "-").trim();
  if (cell !== ".x") {
    return Number.parseFloat(value);
  }
  return Number.parseFloat(value) * (si_units[unit.trim()] ?? 1);
};

async function openMeasure(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  return device;
}

/** One in max hold and one plain, until the hold has `count` frames: the held frame and the plain ones of the hold's window. */
async function holdBesidePlain(page: Page, device: string, count: number): Promise<{ hold: Received; plain: Received[] }> {
  return page.evaluate(
    ([device, count]) =>
      new Promise<{ hold: Received; plain: Received[] }>((resolve, reject) => {
        const decode = (data: ArrayBuffer): Received => {
          const length = new DataView(data).getUint32(0, true);
          const header = JSON.parse(new TextDecoder().decode(new Uint8Array(data, 4, length)));
          const offset = 4 + length + ((4 - (length % 4)) % 4);
          return { header, values: Array.from(new Float32Array(data.slice(offset, offset + 4 * header.x.count))) };
        };
        const plain: Received[] = [];
        let first = 0;
        const open = (settings: Record<string, unknown> | null, onFrame: (frame: Received) => void): WebSocket => {
          const socket = new WebSocket(`ws://${location.host}/ws`);
          socket.binaryType = "arraybuffer";
          socket.onerror = () => reject(new Error("socket"));
          socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { protocol: 2 } }));
          socket.onmessage = (event) => {
            if (typeof event.data !== "string") {
              onFrame(decode(event.data as ArrayBuffer));
              return;
            }
            const message = JSON.parse(event.data);
            if (message.id === 1) {
              socket.send(JSON.stringify({ id: 2, method: "device.watch", params: { device } }));
            } else if (message.id === 2 && settings !== null) {
              socket.send(JSON.stringify({ id: 3, method: "measure.set", params: { device, stream: "spectrum", ...settings } }));
            }
          };
          return socket;
        };
        const plainSocket = open(null, (frame) => plain.push(frame));
        const holdSocket = open({ traces: [{ id: 1, mode: "max_hold" }] }, (frame) => {
          const measure = frame.header.measure;
          if (measure === undefined) {
            return;
          }
          if (measure.traces[0].count === 1) {
            first = frame.header.sequence;
          }
          if (first > 0 && measure.traces[0].count >= count) {
            plainSocket.close();
            holdSocket.close();
            resolve({ hold: frame, plain: plain.filter((candidate) => candidate.header.sequence >= first && candidate.header.sequence <= frame.header.sequence) });
          }
        });
      }),
    [device, count] as const,
  );
}

const sweepOf = async (page: Page): Promise<number> => Number(/sweep (\d+)/.exec((await line(page).textContent()) ?? "")?.[1] ?? 0);

test("the average narrows the noise spread and max hold stays at or above every frame it held", async ({ page }) => {
  const device = await openMeasure(page);
  const [raw] = await receive(page, device, null, "h.measure === undefined", 1);
  const [averaged] = await receive(page, device, { traces: [{ id: 1, mode: "average", count: 20 }] }, "h.measure !== undefined && h.measure.traces[0].count >= 20", 1);
  expect(noiseSpread(averaged)).toBeLessThan(noiseSpread(raw) / 2);

  const { hold, plain } = await holdBesidePlain(page, device, 10);
  expect(plain.length).toBeGreaterThan(2);
  for (const frame of plain) {
    frame.values.forEach((value, index) => expect(hold.values[index]).toBeGreaterThanOrEqual(value));
  }
  // A noise's highest of ten frames.
  const above = hold.values.filter((value, index) => value > plain[0].values[index]).length;
  expect(above).toBeGreaterThan(hold.values.length / 2);
});

test("the Measure chip computes the channel power and its value is visible", async ({ page }) => {
  await openMeasure(page);
  await expect(page.getByLabel("Measurement", { exact: true })).toHaveValue("");
  await page.getByLabel("Measurement", { exact: true }).selectOption("channel_power");
  await expect(page.getByLabel("Start of the measurement")).toBeVisible();
  await expect(page.getByLabel("Stop of the measurement")).toBeVisible();
  const value = page.locator('[data-testid="measurement-value"]');
  await expect(value).not.toHaveText(/^(—|waiting for a sweep)$/);
  const shown = Number.parseFloat(((((await value.textContent()) ?? ""))).replaceAll("−", "-"));
  expect(Number.isFinite(shown)).toBe(true);
  expect(shown).toBeLessThan(-20); // the tone dominates, but it is nowhere near 0 dBm
  expect(shown).toBeGreaterThan(-120);
  await expect(value).toContainText("dBm");
  // A window away from the tone sums noise only.
  await page.getByLabel("Start of the measurement").fill("90M");
  await page.getByLabel("Start of the measurement").press("Enter");
  await page.getByLabel("Stop of the measurement").fill("95M");
  await page.getByLabel("Stop of the measurement").press("Enter");
  await expect
    .poll(async () => Number.parseFloat(((((await value.textContent()) ?? ""))).replaceAll("−", "-")))
    .toBeLessThan(-80);
});

test("a marker that does not track stays at its frequency and is out of window in a window without it", async ({ page }) => {
  const device = await openMeasure(page);
  await openGroup(page, "Markers", card(page, address));
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  await sect(page, "M1").locator(".shexpand").click();
  await page.getByLabel("Track M1").uncheck();
  await expect(page.getByLabel("Track M1")).not.toBeChecked();
  const sweep = await sweepOf(page);
  await expect.poll(() => sweepOf(page)).toBeGreaterThan(sweep + 2); // the search ran on a frame after the change

  await writeSettings(server, device, [["tone.frequency", 102e6]]);
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98e6);
  await expect.poll(() => numberIn(page, "M1", ".y")).toBeLessThan(-80); // the noise where the tone was
  expect(Math.abs((await numberIn(page, "M1", ".x")) - 100e6)).toBeLessThan(0.02e6);

  await writeSettings(server, device, [["sweep.start", 101e6]]);
  await expect(row(page, "M1").locator(".nf")).toContainText("not found — out of window");
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98e6);
});

/** NaN while the frame carries none (the box shows a dash). */
const headline = async (page: Page): Promise<number> => {
  const text = ((await page.locator('[data-testid="measurement-value"]').textContent()) ?? "").replaceAll("−", "-");
  return Number.parseFloat(text);
};

async function setField(page: Page, label: string, text: string): Promise<void> {
  const field = page.getByLabel(`${label} of the measurement`);
  await field.fill(text);
  await field.press("Enter");
}

test("each measurement selected shows a value", async ({ page }) => {
  const device = await openMeasure(page);
  const select = page.getByLabel("Measurement", { exact: true });
  // They read the whole window as it comes; the tone is in it.
  for (const id of ["channel_power", "obw", "harmonics", "peak_table"]) {
    await select.selectOption(id);
    await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  }
  // The CNR needs a detector with a noise correction and a noise band in the span next to the carrier.
  await writeSettings(server, device, [["detector", "rms"]]);
  await select.selectOption("aclr");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  await select.selectOption("cnr");
  await setField(page, "Start", "99.9M");
  await setField(page, "Stop", "100.1M");
  // The bandwidth first: the default one reaches the carrier at this offset, and the server refuses that.
  await setField(page, "Noise bandwidth", "1M");
  await setField(page, "Noise offset", "2M");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  await select.selectOption("toi");
  await expect(page.getByTestId("measurement-value")).toContainText("no two tones above the noise");
});

test("an averaging measurement turns the trace to average and gives the mode back, over a reload too", async ({ page }) => {
  await openMeasure(page);
  const select = page.getByLabel("Measurement", { exact: true });
  await select.selectOption("peak_table");
  await expect(line(page)).toContainText("T1 average");
  await page.reload();
  await openGroup(page, "Measure", card(page, address));
  await expect(select).toHaveValue("peak_table");
  await expect(line(page)).toContainText("T1 average");
  await select.selectOption("harmonics");
  await expect(line(page)).toContainText("T1 average");
  await expect(page.getByLabel("Threshold of the measurement")).toHaveCount(0);
  await select.selectOption("channel_power");
  await expect(line(page)).not.toContainText("average");
});

test("the peak table shows the threshold in use in its empty field", async ({ page }) => {
  await openMeasure(page);
  await page.getByLabel("Measurement", { exact: true }).selectOption("peak_table");
  const field = page.getByLabel("Threshold of the measurement");
  await expect(field).toHaveValue("");
  await expect(field).toHaveAttribute("placeholder", /^−\d+\.\d$/);
});

test("the level offset moves the levels, the level axis and the settings line, and the reference level write takes it off", async ({ page }) => {
  const device = await openMeasure(page);
  await openGroup(page, "Markers", card(page, address));
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect.poll(() => numberIn(page, "M1", ".y")).toBeLessThan(-39);
  const plot = page.locator('[data-stream="spectrum"]');
  const top = Number(await plot.getAttribute("data-y-max"));
  await openGroup(page, "Amplitude", card(page, address));
  const offset = page.getByLabel("Level offset", { exact: true });
  await offset.fill("20");
  await offset.press("Enter");
  await expect.poll(() => numberIn(page, "M1", ".y")).toBeGreaterThan(-20.5);
  await expect.poll(async () => Number(await plot.getAttribute("data-y-max"))).toBe(top + 20);
  await expect(line(page)).toContainText("level offset 20 dB");
  await page.getByRole("button", { name: "Write the marker to the reference level" }).click();
  // the device's reference level is the marker's level without the offset
  await expect.poll(async () => (await server.rpc("device.read", { device, ids: ["ref_level"] })).values.ref_level).toBeLessThan(-39);
});

test("the channel power around the tone reads the sim's tone level", async ({ page }) => {
  await openMeasure(page);
  await page.getByLabel("Measurement", { exact: true }).selectOption("channel_power");
  // The window holds the whole tone (RBW 30 kHz), so the power is its level, −40 dBm.
  await setField(page, "Start", "99.9M");
  await setField(page, "Stop", "100.1M");
  await expect.poll(async () => await headline(page)).toBeGreaterThan(-40.5);
  await expect.poll(async () => await headline(page)).toBeLessThan(-39.5);
});

test("the measurements draw on the plot and the screenshots show them", async ({ page }) => {
  const device = await openMeasure(page);
  await page.getByLabel("Measurement", { exact: true }).selectOption("aclr");
  await setField(page, "Start", "99.9M");
  await setField(page, "Stop", "100.1M");
  await page.getByRole("button", { name: "Edit adjacent channels…" }).click();
  for (const column of ["offset", "bandwidth"]) {
    const cell = page.getByLabel(`Adjacent channel 1 ${column}`, { exact: true });
    await cell.fill("1M");
    await cell.press("Enter");
  }
  await page.getByRole("dialog").getByRole("button", { name: "Close" }).click();
  await expect(page.locator('[data-testid="measurement-corner"]')).toBeVisible();
  await expect(page.locator('[data-testid="measurement-row"]').nth(2)).toContainText("dBc");
  await page.screenshot({ path: "test-results/aclr-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/aclr-1366x768.png" });
  await page.setViewportSize({ width: 1920, height: 1080 });
  await page.getByLabel("Measurement", { exact: true }).selectOption("obw");
  await expect(page.locator('[data-testid="measurement-corner"]')).toContainText("OBW");
  await page.screenshot({ path: "test-results/obw-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/obw-1366x768.png" });
  await page.setViewportSize({ width: 1920, height: 1080 });
  // The span holds the fundamental and the second harmonic only.
  await writeSettings(server, device, [["sweep.start", 10e6], ["sweep.stop", 220e6]]);
  await page.getByLabel("Measurement", { exact: true }).selectOption("harmonics");
  await expect(page.locator('[data-testid="measurement-row"]')).toHaveCount(7); // f0, H2–H5 and THD twice
  await expect(page.locator('[data-testid="measurement-row"]').nth(3)).toContainText("outside span");
  await page.screenshot({ path: "test-results/harmonics-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/harmonics-1366x768.png" });
});

test("a window change restarts a max hold and two tiles show the markers", async ({ page }) => {
  const device = await openMeasure(page);
  await writeSettings(server, device, [["sweep_time", 0.25]]); // four sweeps a second, so the restarted count is seen low
  await openGroup(page, "Traces", card(page, address));
  await page.getByRole("group", { name: "Traces" }).getByRole("button", { name: "Add trace" }).click();
  await page.getByLabel("Mode of trace 3").selectOption("max_hold");
  await openGroup(page, "Markers", card(page, address));
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect(line(page)).toContainText(/T3 max hold ([6-9]|\d\d+) /);
  await writeSettings(server, device, [["sweep.span", 10e6]]);
  await expect(line(page)).toContainText(/T3 max hold [1-5] /);

  await applyPreset(page, "2×2");
  await expect(page.locator("section.tile")).toHaveCount(4);
  const corners = page.getByTestId("readout-corner");
  await expect(corners).toHaveCount(2);
  for (const index of [0, 1]) {
    await expect(corners.nth(index).locator('[data-marker="M1"] .u').first()).toContainText("MHz");
  }
});
