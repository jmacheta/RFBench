import { expect, test as base, type Page } from "@playwright/test";
import { card, OwnServer } from "./helpers";

// Layer 2 on the sim analyzer (doc/measurement.md, doc/webui.md#layer-2): the power average narrows the noise, max hold
// stays at or above every frame it held, the markers find the sim's tone (100 MHz, −40 dBm, doc/plugins/sim.md), next
// peak with its excursion, delta and N dB down, a marker that does not track stays put, the active marker drives next
// peak, a window change restarts a hold, and two tiles show the markers. The spec runs its own server; every test fails
// on a console error, a page error or an error banner.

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

/**
 * Writes settings as a controller of its own: take control, write, and leave (which releases the control).
 *
 * @param changes the changes
 */
async function controlWrite(device: string, changes: [string, unknown][]): Promise<void> {
  await new Promise<void>((resolve, reject) => {
    const socket = new WebSocket(`ws://127.0.0.1:${server.port}/ws`);
    socket.onerror = () => reject(new Error("socket"));
    socket.onopen = () => socket.send(JSON.stringify({ id: 1, method: "hello", params: { client: "spec", protocol: 1 } }));
    socket.onmessage = (event) => {
      const message = JSON.parse(String(event.data));
      if (message.id === 1) {
        socket.send(JSON.stringify({ id: 2, method: "device.take_control", params: { device } }));
      } else if (message.id === 2) {
        socket.send(JSON.stringify({ id: 3, method: "device.write", params: { device, changes } }));
      } else if (message.id === 3) {
        socket.close();
        resolve();
      }
    };
  });
}

/** Opens the sim and the page on it, with the Measure key of its card pressed. */
async function openMeasure(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  return device;
}

const line = (page: Page) => page.getByTestId("trace-provenance").first();
const row = (page: Page, id: string) => page.getByRole("table", { name: "Marker readouts" }).first().locator(`tr[data-marker="${id}"]`);

const markerList = (page: Page) => page.getByRole("list", { name: "Markers" });

/** The sweep number of the provenance line. */
const sweepOf = async (page: Page): Promise<number> => Number(/sweep (\d+)/.exec((await line(page).textContent()) ?? "")?.[1] ?? 0);

/**
 * Sets the peak excursion field of the Measure key.
 *
 * @param page the page
 * @param db the excursion in dB
 */
async function setExcursion(page: Page, db: string): Promise<void> {
  await page.getByLabel("Peak excursion").fill(db);
  await page.getByLabel("Peak excursion").press("Tab");
}

/** The number of a table cell: `100.002 MHz` → 100.002. */
const numberIn = async (page: Page, id: string, cell: string): Promise<number> => Number.parseFloat((await row(page, id).locator(cell).textContent()) ?? "");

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

test("the card sets the trace mode and the markers find the tone, the next peak, a delta and the 3 dB bandwidth", async ({ page }) => {
  await openMeasure(page);
  await page.getByLabel("Layer-2 trace mode").selectOption("average");
  await expect(line(page)).toContainText("average 10/10");
  await expect(line(page)).toContainText("Sim");
  await expect(line(page)).toContainText(/sweep \d+/);

  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await expect(row(page, "M1").locator(".x")).toContainText("MHz");
  expect(Math.abs((await numberIn(page, "M1", ".x")) - 100)).toBeLessThan(0.02);
  expect(Math.abs((await numberIn(page, "M1", ".y")) + 40)).toBeLessThan(1);

  // The averaged noise rises nowhere 6 dB above its dips: next peak finds nothing at the default excursion, a noise peak at 0.
  await page.getByRole("button", { name: "Next peak", exact: true }).click();
  await expect(row(page, "M2").locator(".x")).toHaveText("not found");
  await setExcursion(page, "0");
  await expect(row(page, "M2").locator(".x")).toContainText("MHz");
  expect(await numberIn(page, "M2", ".y")).toBeLessThan(-80); // a noise peak; the floor sits at −119 dBm

  await page.getByLabel("Delta of M2").selectOption("M1");
  await expect(row(page, "M2").locator(".delta")).toContainText("Δ");
  await expect(row(page, "M2").locator(".delta")).toContainText(/-\d+\.\d\d dB/);

  await page.getByLabel("Delta of M2").selectOption("");
  await page.getByRole("button", { name: "Delete M2" }).click();
  await page.getByRole("button", { name: "N dB down", exact: true }).click();
  await expect(row(page, "M2").locator(".extra")).toContainText("BW");
  const bandwidth = Number.parseFloat(((await row(page, "M2").locator(".extra").textContent()) ?? "").split("BW ")[1]);
  expect(bandwidth).toBeGreaterThan(10); // kHz: the sim's tone is the RBW filter's shape, 30 kHz at −3 dB
  expect(bandwidth).toBeLessThan(60);

  await page.getByRole("button", { name: "Delete M1" }).click();
  await expect(page.getByRole("table", { name: "Marker readouts" })).toHaveCount(0);
});

test("a marker that does not track stays at its frequency and is out of window in a window without it", async ({ page }) => {
  const device = await openMeasure(page);
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await expect(row(page, "M1").locator(".x")).toContainText("MHz");
  await page.getByLabel("Track M1").uncheck();
  await expect(markerList(page)).toContainText("peak, fixed");
  const sweep = await sweepOf(page);
  await expect.poll(() => sweepOf(page)).toBeGreaterThan(sweep + 2); // the search ran on a frame after the change

  await controlWrite(device, [["tone.frequency", 102e6]]);
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98);
  await expect.poll(() => numberIn(page, "M1", ".y")).toBeLessThan(-80); // the noise where the tone was
  expect(Math.abs((await numberIn(page, "M1", ".x")) - 100)).toBeLessThan(0.02);

  await controlWrite(device, [["sweep.start", 101e6]]);
  await expect(row(page, "M1").locator(".x")).toHaveText("not found");
  await expect(row(page, "M1").locator(".warnings")).toHaveText("out of window");
  await expect.poll(() => numberIn(page, "M2", ".x")).toBeGreaterThan(101.98);
});

test("the active marker drives next peak, N dB down and delta", async ({ page }) => {
  await openMeasure(page);
  await page.getByLabel("Layer-2 trace mode").selectOption("average");
  await setExcursion(page, "0");
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await page.getByLabel("Marker frequency").fill("95 MHz");
  await page.getByRole("button", { name: "Add at" }).click();
  await expect(page.getByLabel("Activate M2")).toHaveAttribute("aria-pressed", "true"); // the newest

  await page.getByLabel("Activate M1").click();
  await expect(page.getByLabel("Activate M1")).toHaveAttribute("aria-pressed", "true");
  await page.getByRole("button", { name: "Next peak", exact: true }).click();
  await expect(markerList(page)).toContainText("next peak of M1");
  await expect(row(page, "M3").locator(".x")).toContainText("MHz");
  expect(await numberIn(page, "M3", ".y")).toBeLessThan(-80);
  await expect(page.getByLabel("Activate M3")).toHaveAttribute("aria-pressed", "true");

  await page.getByLabel("Activate M1").click();
  await page.getByRole("button", { name: "N dB down", exact: true }).click();
  await expect(markerList(page)).toContainText("3 dB down of M1");
  await expect(row(page, "M4").locator(".extra")).toContainText("BW");

  await page.getByLabel("Activate M1").click();
  await page.getByRole("button", { name: "Delta", exact: true }).click();
  await expect(page.getByLabel("Delta of M5")).toHaveValue("M1");
  await expect(row(page, "M5").locator(".delta")).toContainText(/Δ .* -\d+\.\d\d dB/);
});

test("a window change restarts a max hold and two tiles show the markers", async ({ page }) => {
  const device = await openMeasure(page);
  await controlWrite(device, [["sweep_time", 0.25]]); // four sweeps a second, so the restarted count is seen low
  await page.getByLabel("Layer-2 trace mode").selectOption("max_hold");
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await expect(line(page)).toContainText(/max hold ([6-9]|\d\d+) /);
  await controlWrite(device, [["sweep.span", 10e6]]);
  await expect(line(page)).toContainText(/max hold [1-5] /);

  await page.getByRole("button", { name: "Preset 2×2" }).click();
  await expect(page.locator("section.tile")).toHaveCount(4);
  const tables = page.getByRole("table", { name: "Marker readouts" });
  await expect(tables).toHaveCount(2);
  for (const index of [0, 1]) {
    await expect(tables.nth(index).locator('tr[data-marker="M1"] .x')).toContainText("MHz");
  }
});

test("screenshots of averaging, max hold and three markers", async ({ page }) => {
  const device = await openMeasure(page);
  await page.getByRole("button", { name: "Preset 2 stacked" }).click();
  await page.getByLabel("Layer-2 trace mode").selectOption("average");
  // M2 is 3 dB down of M1; M1 made active again, M3 is its next peak at excursion 0, fixed where it was found.
  await setExcursion(page, "0");
  await page.getByRole("button", { name: "Peak", exact: true }).click();
  await page.getByRole("button", { name: "N dB down", exact: true }).click();
  await page.getByLabel("Activate M1").click();
  await page.getByRole("button", { name: "Next peak", exact: true }).click();
  await page.getByLabel("Track M3").uncheck();
  await page.getByLabel("Delta of M3").selectOption("M1");
  await expect(row(page, "M2").locator(".extra")).toContainText("BW");
  await expect(row(page, "M3").locator(".delta")).toContainText("Δ");
  await expect(line(page)).toContainText("average 10/10");
  await page.screenshot({ path: "test-results/measure-average.png" });
  await page.getByLabel("Layer-2 trace mode").selectOption("max_hold");
  await expect(line(page)).toContainText(/max hold \d\d+ /);
  await page.screenshot({ path: "test-results/measure-max-hold.png" });
  expect(device).not.toBe("");
});
