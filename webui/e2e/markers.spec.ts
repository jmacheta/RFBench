import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer, showRail } from "./helpers";

// The Markers chip and the plot's markers: "+ Add marker" with the server's chain rule — three markers landing on three
// different peaks —, a marker's section with its kind, trace, delta reference, track and peak functions, "Clear all",
// the drag (an 8 px hit area, the cursor showing it, a dragged tracking marker turning fixed), the keyboard, the noise
// marker, the Marker → Center write, and the corner's empty state without a marker. The spec runs its own server; every
// test fails on a console error, a page error or an error banner.

const server = new OwnServer(18650);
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

const markers = (page: Page): Locator => page.getByRole("group", { name: "Markers" });
const tile = (page: Page, index = 1): Locator => page.locator("section.tile").nth(index - 1);
const plot = (page: Page): Locator => tile(page).locator(".plot-canvas");
const line = (page: Page) => page.getByTestId("trace-provenance").first();
/** One marker's line in the plot's readout corner. */
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);
/** One marker section of the chip. */
const sect = (page: Page, id: string): Locator => markers(page).locator(`.sect[data-marker="${id}"]`);
/** One trace section of the Traces chip. */
const tracesSection = (page: Page, id: number): Locator => page.getByRole("group", { name: "Traces" }).locator(`.sect[data-trace="${id}"]`);

/** The SI scale of a corner's unit column, for the numbers the specs read back. */
const si_units: Record<string, number> = { "": 1, ns: 1e-9, µs: 1e-6, ms: 1e-3, s: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9, THz: 1e12 };

/**
 * The number a corner cell stands for. The x cell splits into a mantissa and a unit column (`96.5` + `MHz`); the other
 * cells carry the whole number (`−163.7 dBm/Hz`). The minus sign of the UI's readouts goes first;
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
  const value = text.replaceAll("−", "-").trim();
  if (cell !== ".x") {
    return Number.parseFloat(value);
  }
  return Number.parseFloat(value) * (si_units[unit.trim()] ?? 1);
};

/** Opens the sim and the page on it, with the Markers key of its card pressed. A plot click hides the rail again, so
 * the specs show it once more before they touch a card control. */
async function openMarkers(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Markers", exact: true }).click();
  await expect(markers(page)).toBeVisible();
  return device;
}

/** Adds a fixed marker through the menu, at a fraction of the plot's width and its middle height, once the plot is built. */
async function placeOnPlot(page: Page, where: Locator, fraction: number): Promise<void> {
  // The plot's x extent is set when its first frame is drawn; before that a press has no plot to map onto.
  await expect(where).toHaveAttribute("data-x-min", /\d/);
  const box = (await where.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.click(box.x + box.width * fraction, box.y + box.height / 2, { button: "right" });
  await page.getByRole("menuitem", { name: "Add marker here" }).click();
}

/**
 * The canvas pixel of a marker's drawn point: the plot writes it into `data-marker-pos` (canvas pixels from the plot
 * area's top left), and the canvas sits at the container's own origin. A VNA marker is a vertical line and carries no
 * y; the pointer then goes to the plot's middle height.
 */
async function markerPixel(page: Page, where: Locator, id: string): Promise<{ x: number; y: number }> {
  await expect(where).toHaveAttribute("data-marker-pos", new RegExp(`${id}:-?\\d`));
  const box = (await where.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  const entry = ((await where.getAttribute("data-marker-pos")) ?? "").split(";").find((part) => part.startsWith(`${id}:`)) ?? "";
  const [x, y] = entry.slice(id.length + 1).split(",").map(Number);
  return { x: box.x + x, y: box.y + (Number.isFinite(y) ? y : box.height / 2) };
}

test("the Markers key opens the chip: three added markers chain onto three different peaks, and Clear all empties them", async ({ page }) => {
  const device = await openMarkers(page);
  // The sample detector's noise (σ 5.6 dB) gives the chain its peaks: with the default rms detector nothing stands out
  // by the 6 dB excursion.
  await writeSettings(server, device, [["detector", "sample"]]);
  await expect(line(page)).toContainText("sweep");
  // Three added markers: the first a tracking peak, each further one the next peak below — the server's chain rule.
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await expect(markers(page).locator(".sect")).toHaveCount(3);
  await expect(sect(page, "M1").locator(".st")).toHaveText("Peak");
  await expect(sect(page, "M2").locator(".st")).toHaveText("Next peak");
  await expect(sect(page, "M3").locator(".st")).toHaveText("Next peak");
  // The corner lists the three, each on its own peak: the tone at 100 MHz, then two noise peaks of the sample trace.
  const corner = page.getByTestId("readout-corner").first();
  await expect(corner.locator("[data-marker]")).toHaveCount(3);
  await expect(row(page, "M1").locator(".nf")).toHaveCount(0);
  expect(Math.abs((await numberIn(page, "M1", ".x")) - 100e6)).toBeLessThan(0.05e6);
  await expect(row(page, "M2").locator(".nf")).toHaveCount(0);
  await expect(row(page, "M3").locator(".nf")).toHaveCount(0);
  const xs = [await numberIn(page, "M1", ".x"), await numberIn(page, "M2", ".x"), await numberIn(page, "M3", ".x")];
  expect(new Set(xs.map((x) => Math.round(x / 1e3))).size).toBe(3); // three different peaks, in kHz
  // "Clear all" at the chip's top removes every marker: the sections go and the corner shows nothing.
  await markers(page).getByRole("button", { name: "Clear all markers" }).click();
  await expect(markers(page).locator(".sect")).toHaveCount(0);
  await expect(corner).toHaveCount(0);
});

test("a marker section carries its kind, trace, delta reference, track and peak functions", async ({ page }) => {
  await openMarkers(page);
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  // The second marker's section: its kind select shows the chain's kind, and the delta reference lists the earlier one.
  await sect(page, "M2").locator(".shexpand").click();
  await expect(page.getByLabel("Kind of M2")).toHaveValue("next_peak");
  await expect(page.getByLabel("Trace of M2").locator("option:checked")).toHaveText("T1");
  await expect(page.getByLabel("Delta reference of M2")).toHaveValue("");
  await page.getByLabel("Delta reference of M2").selectOption("M1");
  await expect(sect(page, "M2").locator(".st")).toContainText("Δ M1");
  // The track switch and the peak functions: "Set to minimum" makes it a min marker, the kind select follows.
  await expect(page.getByLabel("Track M2")).toBeChecked();
  await page.getByRole("button", { name: "Set M2 to minimum" }).click();
  await expect(page.getByLabel("Kind of M2")).toHaveValue("min");
  await expect(sect(page, "M2").locator(".st")).toHaveText("Min · Δ M1");
  // In a narrow tile the corner's lines wrap: the readout stays inside its plot.
  const size = page.viewportSize()!;
  await page.setViewportSize({ width: 300, height: size.height });
  await expect
    .poll(() => page.getByTestId("readout-corner").first().evaluate((corner) => corner.scrollWidth - corner.clientWidth))
    .toBeLessThanOrEqual(0);
  await page.setViewportSize(size);
  // The on/off switch turns the marker off: it leaves the chain and carries no readout.
  await page.getByLabel("Marker M2 on").uncheck();
  await expect(sect(page, "M2").locator(".st")).toContainText("off");
  await expect(row(page, "M2")).toHaveCount(0);
  // The trash deletes the marker.
  await page.getByLabel("Marker M2 on").check();
  await sect(page, "M2").getByRole("button", { name: "Delete M2" }).click();
  await expect(sect(page, "M2")).toHaveCount(0);
});

test("the menu places a marker, a click only picks it and a drag moves it, fixed and out of window in a narrower window", async ({ page }) => {
  const device = await openMarkers(page);
  await placeOnPlot(page, plot(page), 0.35);
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  const placed = await numberIn(page, "M1", ".x");
  expect(placed).toBeGreaterThan(90e6);
  expect(placed).toBeLessThan(100e6);
  await showRail(page); // the plot press hid the rail; the marker sections live in the Markers chip
  await expect(sect(page, "M1").locator(".st")).toHaveText("Fixed"); // the placed marker is fixed, not a peak

  // A click beside the marker neither moves it nor adds one, and a click on it leaves it where it is.
  await showRail(page);
  const box = (await plot(page).boundingBox())!;
  await page.mouse.click(box.x + box.width * 0.7, box.y + box.height / 2);
  const grab = await markerPixel(page, plot(page), "M1");
  await page.mouse.click(grab.x + 3, grab.y);
  await page.waitForTimeout(300);
  await expect(page.getByTestId("readout-corner").first().locator("[data-marker]")).toHaveCount(1);
  expect(await numberIn(page, "M1", ".x")).toBe(placed);

  // A drag from the marker's own drawn point moves it right, still fixed, and leaves the x window: the zoom belongs to
  // a drag that starts away from a marker.
  const beforeMin = (await plot(page).getAttribute("data-x-min")) ?? "";
  const beforeMax = (await plot(page).getAttribute("data-x-max")) ?? "";
  // M1 sits on noise, so its point jumps with every sweep; its x stays, and the grab needs only that.
  const point = await markerPixel(page, plot(page), "M1");
  await page.mouse.move(point.x, point.y);
  await page.mouse.down();
  await expect(plot(page)).toHaveCSS("cursor", "grabbing");
  await page.mouse.move(point.x + 80, point.y, { steps: 5 });
  await page.mouse.up();
  await expect.poll(() => numberIn(page, "M1", ".x")).toBeGreaterThan(placed + 0.5e6);
  await showRail(page); // the drag hid the rail again
  await expect(plot(page)).toHaveAttribute("data-x-min", beforeMin);
  await expect(plot(page)).toHaveAttribute("data-x-max", beforeMax);

  // A window that ends below the marker leaves it out of window, and the corner's line says so.
  await writeSettings(server, device, [["sweep.stop", placed - 1e6]]);
  await expect(row(page, "M1").locator(".nf")).toContainText("not found — out of window");
});

test("a drag grabs a tracking marker at any height and turns its tracking off", async ({ page }) => {
  await openMarkers(page);
  await markers(page).getByRole("button", { name: "Add marker" }).click(); // M1: the tracking peak on the tone
  await expect(row(page, "M1").locator(".x")).toBeVisible(); // found, with its readout rendered
  // The pointer far below the marker's drawn point is still on the marker, and the cursor shows it.
  const point = await markerPixel(page, plot(page), "M1");
  const markerX = await numberIn(page, "M1", ".x");
  await page.mouse.move(point.x, point.y + 60);
  await expect(plot(page)).toHaveCSS("cursor", "grab");
  await page.mouse.down();
  await page.mouse.move(point.x + 60, point.y + 60, { steps: 5 });
  await page.mouse.up();
  await showRail(page);
  await expect(sect(page, "M1").locator(".st")).toHaveText("Fixed"); // the dragged tracking marker turned fixed
  await expect.poll(() => numberIn(page, "M1", ".x")).toBeGreaterThan(markerX + 0.5e6);
});

test("the corner lists every marker, one aligned line each, and shows nothing without one", async ({ page }) => {
  await openMarkers(page);
  // The corner shows nothing while no marker is on — no "no marker" box.
  await expect(page.getByTestId("readout-corner")).toHaveCount(0);
  await placeOnPlot(page, plot(page), 0.35);
  await plot(page).focus();
  await page.keyboard.press("p"); // M2 at the peak
  await page.keyboard.press("n"); // M3 at the active marker
  const corner = page.getByTestId("readout-corner").first();
  await expect(corner.locator("[data-marker]")).toHaveCount(3);
  // Each line carries the name, the x with its unit and the level with its unit.
  await expect(corner.locator('[data-marker="M1"]')).toContainText("MHz");
  await expect(corner.locator('[data-marker="M1"]')).toContainText("dBm");
  // The active marker's line stands out.
  await expect(corner.locator(".r.act")).toHaveCount(1);
});

test("the Marker → Center write moves the sim's centre to the marker", async ({ page }) => {
  const device = await openMarkers(page);
  await placeOnPlot(page, plot(page), 0.25);
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  const placed = await numberIn(page, "M1", ".x");
  await showRail(page); // the plot press hid the rail; the marker actions live in the Markers chip
  const center = page.getByRole("button", { name: "Write the marker to the centre" });
  await expect(center).toBeEnabled(); // the active marker's readout has arrived
  await center.click();
  await expect
    .poll(async () => (await server.rpc("device.read", { device, ids: ["sweep.center"], refresh: true })).values["sweep.center"])
    .toBeCloseTo(placed, -3); // within a kHz of the corner's x
});

test("the keyboard moves the marker one point, a tenth of the window with Shift, and p places the peak", async ({ page }) => {
  await openMarkers(page);
  await placeOnPlot(page, plot(page), 0.4);
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  await plot(page).focus();
  const before = await numberIn(page, "M1", ".x");
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => numberIn(page, "M1", ".x")).toBeGreaterThan(before);
  expect((await numberIn(page, "M1", ".x")) - before).toBeCloseTo(0.02e6, -4); // one point of the 20 MHz window
  await page.keyboard.press("Shift+ArrowRight");
  await expect.poll(() => numberIn(page, "M1", ".x")).toBeGreaterThan(before + 1e6);
  expect((await numberIn(page, "M1", ".x")) - before).toBeCloseTo(2.02e6, -4); // a tenth of the window on top
  await page.keyboard.press("p");
  await expect(row(page, "M2").locator(".u").first()).toContainText("MHz");
  expect(Math.abs((await numberIn(page, "M2", ".x")) - 100e6)).toBeLessThan(0.05e6); // the peak sits on the tone
});

test("a reload keeps the markers and the server's traces", async ({ page }) => {
  await openMarkers(page);
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await openGroup(page, "Traces", card(page, address));
  await page.getByRole("group", { name: "Traces" }).getByRole("button", { name: "Add trace" }).click();
  await page.getByLabel("Mode of trace 3").selectOption("max_hold");
  await expect(line(page)).toContainText("T3 max hold");
  await page.reload();
  await expect(row(page, "M1")).toBeVisible();
  await expect(line(page)).toContainText("T3 max hold");
});

test("the noise marker reads the sim's noise density", async ({ page }) => {
  const device = await openMarkers(page);
  await writeSettings(server, device, [["detector", "sample"]]);
  // A server trace averaging the device's channel: the layer-2 average narrows the noise, and averaging in power needs
  // no averaging domain in the provenance, which the device's own average lacks.
  await openGroup(page, "Traces", card(page, address));
  await page.getByRole("group", { name: "Traces" }).getByRole("button", { name: "Add trace" }).click();
  await page.getByLabel("Mode of trace 3").selectOption("average");
  await openGroup(page, "Markers", card(page, address));
  // A click places a fixed marker off the tone; it reads T3's averaged channel and becomes a noise marker.
  await placeOnPlot(page, plot(page), 0.5);
  await showRail(page); // the plot press hid the rail
  await sect(page, "M1").locator(".shexpand").click();
  await page.getByLabel("Trace of M1").selectOption("T3");
  await page.getByLabel("Kind of M1").selectOption("noise");
  await expect(row(page, "M1").locator(".extra")).toContainText("dBm/Hz");
  await expect(page.getByTestId("readout-corner").first().locator(".warn", { hasText: "ENBW" })).toHaveCount(0); // the frame says its ratio
  // The marker sits 2 MHz off the tone, on the noise: the density cancels the RBW and the sample correction, and the
  // sim's floor is −174 dBm/Hz + a 10 dB noise figure, so it reads about −164 dBm/Hz.
  // The extra cell carries the readouts' comma and minus sign.
  // Each frame reads the noise anew, now and then a few dB off: one within 6 dB of the sim's is awaited. The tone at
  // −40 dBm is far from it.
  const distance = async (): Promise<number> => {
    const text = (await row(page, "M1").locator(".extra").textContent()) ?? "";
    return Math.abs(Number.parseFloat(text.replaceAll("−", "-")) + 164);
  };
  await expect.poll(distance).toBeLessThan(6);
});

test("a marker on the sim VNA's S11 reads its complex value, the drag zoom survives the frames and a marker drag keeps the x window", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  const plot = tile(page, 1).locator(".plot-canvas");
  await placeOnPlot(page, plot, 0.5);
  const corner = tile(page, 1).getByTestId("readout-corner");
  await expect(corner.locator('[data-marker="M1"] .u').first()).toContainText("GHz");
  await expect(corner.locator('[data-marker="M1"] .u').nth(1)).toContainText("∠"); // the complex value as magnitude and phase

  // A drag from the marker's own drawn point moves it and keeps the x window, and a drag zoom of the VNA plot survives
  // the frames that follow, as on the trace view.
  const before = (await plot.getAttribute("data-x-min")) ?? "";
  const beforeMax = (await plot.getAttribute("data-x-max")) ?? "";
  const box = (await plot.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  const placed = (await corner.locator('[data-marker="M1"] .x').textContent()) ?? "";
  const point = await markerPixel(page, plot, "M1");
  await page.mouse.move(point.x, point.y);
  await page.mouse.down();
  await page.mouse.move(point.x + 80, point.y, { steps: 5 });
  await page.mouse.up();
  await expect.poll(async () => (await corner.locator('[data-marker="M1"] .x').textContent()) ?? "").not.toBe(placed);
  await expect(plot).toHaveAttribute("data-x-min", before);
  await expect(plot).toHaveAttribute("data-x-max", beforeMax);

  // A drag that starts away from the marker zooms the x scale, and the zoomed window survives the frames that follow.
  await page.mouse.move(box.x + box.width * 0.4, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.6, box.y + box.height / 2);
  await page.mouse.up();
  await expect.poll(async () => (await plot.getAttribute("data-x-min")) ?? "").not.toBe(before);
  const zoomed = (await plot.getAttribute("data-x-min")) ?? "";
  const zoomedMax = (await plot.getAttribute("data-x-max")) ?? "";
  await page.waitForTimeout(600); // the streaming sim keeps sending frames over the zoomed window
  await expect(plot).toHaveAttribute("data-x-min", zoomed);
  await expect(plot).toHaveAttribute("data-x-max", zoomedMax);
});
test("the Markers chip carries the peak excursion, sent with the settings", async ({ page }) => {
  await openMarkers(page);
  const excursion = markers(page).getByLabel("Peak excursion");
  await expect(excursion).toHaveValue("6");
  await excursion.fill("2,5");
  await excursion.press("Enter");
  await markers(page).getByRole("button", { name: "Add marker" }).click(); // a later send carries the new value
  await expect(excursion).toHaveValue("2.5");
});

test("a zoomed plot keeps the zoom on a double click, shows Reset zoom and sweeps the zoomed range", async ({ page }) => {
  const device = await openMarkers(page);
  await expect(plot(page)).toHaveAttribute("data-x-min", /\d/);
  const window_ = async (): Promise<number[]> => [Number(await plot(page).getAttribute("data-x-min")), Number(await plot(page).getAttribute("data-x-max"))];
  const [from, to] = await window_();
  const reset = page.getByRole("button", { name: "Reset zoom" });
  await expect(reset).toHaveCount(0);
  const drag = async (): Promise<void> => {
    const box = (await plot(page).boundingBox())!;
    await page.mouse.move(box.x + box.width * 0.4, box.y + box.height / 2);
    await page.mouse.down();
    await page.mouse.move(box.x + box.width * 0.6, box.y + box.height / 2, { steps: 3 });
    await page.mouse.up();
  };
  await drag();
  await expect(reset).toBeVisible();
  const zoomed = await window_();
  const box = (await plot(page).boundingBox())!;
  await page.mouse.dblclick(box.x + box.width * 0.5, box.y + box.height / 2);
  await page.waitForTimeout(300);
  expect(await window_()).toEqual(zoomed);
  await reset.click();
  await expect(reset).toHaveCount(0);
  expect(await window_()).toEqual([from, to]);
  await drag();
  const picked = await window_();
  await page.getByRole("button", { name: "Sweep this range" }).click();
  await expect
    .poll(async () => (await server.rpc("device.read", { device, ids: ["sweep.start", "sweep.stop"], refresh: true })).values["sweep.start"])
    .toBeGreaterThan(from * 1e6 + 1e6);
  const values = (await server.rpc("device.read", { device, ids: ["sweep.start", "sweep.stop"], refresh: true })).values;
  expect(values["sweep.stop"] - values["sweep.start"]).toBeCloseTo((picked[1] - picked[0]) * 1e6, -5);
  await expect(reset).toHaveCount(0);
});

test("a row's delta button adds a delta marker to it", async ({ page }) => {
  await openMarkers(page);
  await markers(page).getByRole("button", { name: "Add marker" }).click();
  await markers(page).getByRole("button", { name: "Add a delta marker to M1" }).click();
  await expect(row(page, "M2").locator(".d")).toContainText("Δ");
});

test("a tile of S21 reads an S11 marker on S21, and the panel says which S-parameter a value is from", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  const first = tile(page, 1).locator(".plot-canvas");
  await placeOnPlot(page, first, 0.5);
  const value = (index: number): Locator => tile(page, index).getByTestId("readout-corner").locator('[data-marker="M1"] .y');
  await expect(value(1)).toHaveText(/\d/);
  await tile(page, 3).getByRole("combobox", { name: "Channel" }).selectOption("s21");
  await tile(page, 1).getByRole("combobox", { name: "Channel" }).selectOption("s11");
  await expect(value(3)).toHaveText(/\d/);
  // the sim's match reflects far less in band than it passes
  const level = async (index: number): Promise<number> => Number((await value(index).textContent())!.replace("−", "-"));
  await expect.poll(async () => (await level(3)) - (await level(1))).toBeGreaterThan(10);
  await openGroup(page, "Markers", card(page, "sim:vna?speed=5"));
  await expect(sect(page, "M1").locator(".shexpand")).toContainText("S11");
});

test("a network analyzer's marker line ends at the plot area", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  const first = tile(page, 1).locator(".plot-canvas");
  await placeOnPlot(page, first, 0.3);
  await expect(first).toHaveAttribute("data-marker-pos", /M1:/);
  // the opaque pixels of the marker's column in the rows above the plot area, and inside it
  const painted = (): Promise<{ above: number; inside: number }> =>
    first.evaluate((el) => {
      const canvas = el.querySelector("canvas")!;
      const scale = canvas.width / canvas.getBoundingClientRect().width;
      const top = Math.round(el.querySelector<HTMLElement>(".u-over")!.offsetTop * scale);
      const x = Number((el.dataset.markerPos ?? "").split(":")[1].split(",")[0]);
      const column = canvas.getContext("2d")!.getImageData(x - 1, 0, 3, canvas.height).data;
      const count = (from: number, to: number): number => Array.from({ length: (to - from) * 3 }, (_, at) => column[(from * 3 + at) * 4 + 3]).filter((alpha) => alpha > 0).length;
      return { above: count(0, top - 1), inside: count(top, top + 40) };
    });
  await page.waitForTimeout(500); // the marker's line comes with the next redraw
  await expect.poll(async () => (await painted()).inside).toBeGreaterThan(39);
  expect((await painted()).above).toBe(0);
});
