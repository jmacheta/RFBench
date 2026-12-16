import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { applyPreset, card, controlWrite, openGroup, OwnServer, showRail } from "./helpers";

// Layer 2 on the sim analyzer (doc/measurement.md, doc/webui.md#layer-2): the power average narrows the noise, max hold
// stays at or above every frame it held, the Measure chip computes the channel power with its value visible, a marker
// finds the sim's tone (100 MHz, −40 dBm, doc/plugins/sim.md), a marker that does not track stays put, a window change
// restarts a hold, and two tiles show the markers. The spec runs its own server; every test fails on a console error,
// a page error or an error banner.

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
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

/** One frame as a client of its own receives it: the header and the first channel's values. */
interface Received {
  header: { sequence: number; x: { start: number; stop: number; count: number }; measure?: { count: number } };
  values: number[];
}

/**
 * Watches the device from a socket of the page's own, with layer-2 settings or none, and returns the frames that pass
 * `accept` (a JavaScript expression over `h`, the header) until `wanted` of them came.
 *
 * @param page the page
 * @param device the device id
 * @param settings the measure.set params, or null for the device's frames
 * @param accept the test of a header
 * @param wanted how many frames
 *
 * @return the frames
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
        socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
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

/**
 * The standard deviation of a frame's levels away from the tone (more than 1 MHz from 100 MHz).
 *
 * @param frame the frame
 *
 * @return the spread in dB
 */
function noiseSpread(frame: Received): number {
  const { start, stop, count } = frame.header.x;
  const noise = frame.values.filter((_, index) => Math.abs(start + ((stop - start) * index) / (count - 1) - 100e6) > 1e6);
  const mean = noise.reduce((sum, value) => sum + value, 0) / noise.length;
  return Math.sqrt(noise.reduce((sum, value) => sum + (value - mean) ** 2, 0) / noise.length);
}

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);
const line = (page: Page) => page.getByTestId("trace-provenance").first();
/** One marker's line in the plot's readout corner (doc/webui.md#layer-2). */
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);
/** One marker section of the Markers chip. */
const sect = (page: Page, id: string): Locator => page.getByRole("group", { name: "Markers" }).locator(`.sect[data-marker="${id}"]`);

/** The SI scale of a corner's unit column, for the numbers the specs read back. */
const si_units: Record<string, number> = { "": 1, ns: 1e-9, µs: 1e-6, ms: 1e-3, s: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9, THz: 1e12 };

/**
 * The number a corner cell stands for. The x cell splits into a mantissa and a unit column (`96,5` + `MHz`, base
 * units); the other cells carry the whole number (`−112,0`). The decimal comma and the minus sign of the readouts go;
 * both cells are read in one evaluate, so a frame between the reads cannot mix them.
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
  const value = text.replaceAll(",", ".").replaceAll("−", "-").trim();
  if (cell !== ".x") {
    return Number.parseFloat(value);
  }
  return Number.parseFloat(value) * (si_units[unit.trim()] ?? 1);
};

/** Opens the sim and the page on it, with the Measure key of its card pressed. */
async function openMeasure(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  return device;
}

/**
 * Watches the device from two sockets of the page at once, one in max hold and one plain, until the hold has `count`
 * frames; returns the held frame and the plain frames of the hold's window (from its first frame to its last).
 *
 * @param page the page
 * @param device the device id
 * @param count the hold's frame count to wait for
 *
 * @return the held frame and the plain frames
 */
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
          socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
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
        const holdSocket = open({ trace_mode: "max_hold" }, (frame) => {
          const measure = frame.header.measure;
          if (measure === undefined) {
            return;
          }
          if (measure.count === 1) {
            first = frame.header.sequence;
          }
          if (first > 0 && measure.count >= count) {
            plainSocket.close();
            holdSocket.close();
            resolve({ hold: frame, plain: plain.filter((candidate) => candidate.header.sequence >= first && candidate.header.sequence <= frame.header.sequence) });
          }
        });
      }),
    [device, count] as const,
  );
}

/** The sweep number of the provenance line. */
const sweepOf = async (page: Page): Promise<number> => Number(/sweep (\d+)/.exec((await line(page).textContent()) ?? "")?.[1] ?? 0);

test("the average narrows the noise spread and max hold stays at or above every frame it held", async ({ page }) => {
  const device = await openMeasure(page);
  const [raw] = await receive(page, device, null, "h.measure === undefined", 1);
  const [averaged] = await receive(page, device, { trace_mode: "average", average_count: 20 }, "h.measure !== undefined && h.measure.count >= 20", 1);
  expect(noiseSpread(averaged)).toBeLessThan(noiseSpread(raw) / 2);

  const { hold, plain } = await holdBesidePlain(page, device, 10);
  expect(plain.length).toBeGreaterThan(2);
  for (const frame of plain) {
    frame.values.forEach((value, index) => expect(hold.values[index]).toBeGreaterThanOrEqual(value));
  }
  // The hold lies above a single frame almost everywhere: its noise is the highest of ten frames.
  const above = hold.values.filter((value, index) => value > plain[0].values[index]).length;
  expect(above).toBeGreaterThan(hold.values.length / 2);
});

test("the Measure chip computes the channel power and its value is visible", async ({ page }) => {
  await openMeasure(page);
  // The chip lists the measurement the server computes, with its settings fields.
  await expect(page.getByLabel("Measurement", { exact: true })).toHaveValue("");
  await page.getByLabel("Measurement", { exact: true }).selectOption("channel_power");
  await expect(page.getByLabel("Start of the measurement")).toBeVisible();
  await expect(page.getByLabel("Stop of the measurement")).toBeVisible();
  // The result: a number in the channel's unit, not a dash, once a frame has arrived.
  const value = page.locator('[data-testid="measurement-value"]');
  await expect(value).not.toHaveText("—");
  const shown = Number.parseFloat(((((await value.textContent()) ?? "").replaceAll(",", "."))).replaceAll("−", "-"));
  expect(Number.isFinite(shown)).toBe(true);
  expect(shown).toBeLessThan(-20); // the window's power: the tone dominates, but it is nowhere near 0 dBm
  expect(shown).toBeGreaterThan(-120);
  await expect(value).toContainText("dBm"); // the value carries the channel's unit
  // A window away from the tone sums noise only: the value drops to the floor's order, and follows the fields.
  await page.getByLabel("Start of the measurement").fill("90M");
  await page.getByLabel("Start of the measurement").press("Enter");
  await page.getByLabel("Stop of the measurement").fill("95M");
  await page.getByLabel("Stop of the measurement").press("Enter");
  await expect
    .poll(async () => Number.parseFloat(((((await value.textContent()) ?? "").replaceAll(",", "."))).replaceAll("−", "-")))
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

  await controlWrite(server, device, [["tone.frequency", 102e6]]);
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98e6);
  await expect.poll(() => numberIn(page, "M1", ".y")).toBeLessThan(-80); // the noise where the tone was
  expect(Math.abs((await numberIn(page, "M1", ".x")) - 100e6)).toBeLessThan(0.02e6);

  await controlWrite(server, device, [["sweep.start", 101e6]]);
  await expect(row(page, "M1").locator(".nf")).toContainText("not found — out of window");
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98e6);
});

/** The chip's headline value as a number: NaN while the frame carries none (the box shows a dash). */
const headline = async (page: Page): Promise<number> => {
  const text = ((await page.locator('[data-testid="measurement-value"]').textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-");
  return Number.parseFloat(text);
};

/** Sets one of the measurement's settings fields and commits it with Enter. */
async function setField(page: Page, label: string, text: string): Promise<void> {
  const field = page.getByLabel(`${label} of the measurement`);
  await field.fill(text);
  await field.press("Enter");
}

test("each measurement selected shows a value", async ({ page }) => {
  const device = await openMeasure(page);
  const select = page.getByLabel("Measurement", { exact: true });
  // Channel power, OBW, harmonics and the peak table read the whole window as it comes; the tone is in it.
  for (const id of ["channel_power", "obw", "harmonics", "peak_table"]) {
    await select.selectOption(id);
    await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  }
  // The ACLR reads the main channel's power; the CNR needs a detector with a noise correction and a noise band in
  // the span next to the carrier.
  await controlWrite(server, device, [["detector", "rms"]]);
  await select.selectOption("aclr");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  await select.selectOption("cnr");
  await setField(page, "Start", "99.9M");
  await setField(page, "Stop", "100.1M");
  await setField(page, "Noise offset", "2M");
  await setField(page, "Noise bandwidth", "1M");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
  // The TOI finds its two tones in a span around the tone, where the product on the tone's side is inside it.
  await controlWrite(server, device, [["sweep.start", 95e6], ["sweep.stop", 105e6]]);
  await select.selectOption("toi");
  await expect.poll(async () => Number.isFinite(await headline(page))).toBe(true);
});

test("the channel power in a narrow window reads the sim's tone level", async ({ page }) => {
  await openMeasure(page);
  await page.getByLabel("Measurement", { exact: true }).selectOption("channel_power");
  // The window holds the tone's centre point alone, so the summed power is the tone level, −40 dBm
  // (doc/plugins/sim.md), within 0.5 dB.
  await setField(page, "Start", "99.99M");
  await setField(page, "Stop", "100.01M");
  await expect.poll(async () => await headline(page)).toBeGreaterThan(-40.5);
  await expect.poll(async () => await headline(page)).toBeLessThan(-39.5);
});

test("the measurements draw on the plot and the screenshots show them", async ({ page }) => {
  const device = await openMeasure(page);
  // ACLR: the main channel and both adjacent bands around the tone.
  await page.getByLabel("Measurement", { exact: true }).selectOption("aclr");
  await setField(page, "Start", "99.9M");
  await setField(page, "Stop", "100.1M");
  await setField(page, "A1 offset", "1M");
  await setField(page, "A1 width", "1M");
  await expect(page.locator('[data-testid="measurement-corner"]')).toBeVisible();
  await expect(page.locator('[data-testid="measurement-row"]').nth(1)).toContainText("dBc");
  await page.screenshot({ path: "test-results/q9c-aclr-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/q9c-aclr-1366x768.png" });
  await page.setViewportSize({ width: 1920, height: 1080 });
  // OBW: the edges as vertical lines across the plot.
  await page.getByLabel("Measurement", { exact: true }).selectOption("obw");
  await expect(page.locator('[data-testid="measurement-corner"]')).toContainText("OBW");
  await page.screenshot({ path: "test-results/q9c-obw-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/q9c-obw-1366x768.png" });
  await page.setViewportSize({ width: 1920, height: 1080 });
  // Harmonics: the span keeps the fundamental away from the Measure chip and the second harmonic inside it, the third
  // and beyond outside — the table's rows, the marks on the plot.
  await controlWrite(server, device, [["sweep.start", 10e6], ["sweep.stop", 220e6]]);
  await page.getByLabel("Measurement", { exact: true }).selectOption("harmonics");
  await expect(page.locator('[data-testid="measurement-row"]')).toHaveCount(8); // f0, H2 and its level, H3–H5, the two THD rows
  await expect(page.locator('[data-testid="measurement-row"]').nth(3)).toContainText("outside span");
  await page.screenshot({ path: "test-results/q9c-harmonics-1920x1080.png" });
  await page.setViewportSize({ width: 1366, height: 768 });
  await page.screenshot({ path: "test-results/q9c-harmonics-1366x768.png" });
});

test("a window change restarts a max hold and two tiles show the markers", async ({ page }) => {
  const device = await openMeasure(page);
  await controlWrite(server, device, [["sweep_time", 0.25]]); // four sweeps a second, so the restarted count is seen low
  // The layer-2 hold: a server trace on the device's channel in max hold (doc/measurement.md#traces).
  await openGroup(page, "Traces", card(page, address));
  await page.getByRole("group", { name: "Traces" }).getByRole("button", { name: "Add trace" }).click();
  await page.getByRole("group", { name: "Traces" }).locator(".sect[data-trace='2'] .shexpand").click();
  await page.getByLabel("Mode of trace 2").selectOption("max_hold");
  await openGroup(page, "Markers", card(page, address));
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect(line(page)).toContainText(/T2 max hold ([6-9]|\d\d+) /);
  await controlWrite(server, device, [["sweep.span", 10e6]]);
  await expect(line(page)).toContainText(/T2 max hold [1-5] /);

  await applyPreset(page, "2×2");
  await expect(page.locator("section.tile")).toHaveCount(4);
  const corners = page.getByTestId("readout-corner");
  await expect(corners).toHaveCount(2);
  for (const index of [0, 1]) {
    await expect(corners.nth(index).locator('[data-marker="M1"] .u').first()).toContainText("MHz");
  }
});
