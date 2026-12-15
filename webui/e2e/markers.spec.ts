import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, controlWrite, openGroup, OwnServer, showRail } from "./helpers";

// Q5: markers on the plot, as on a front panel (doc/webui.md#layer-2, #vna-views): a click places the active marker, a
// drag moves it fixed and out of window in a narrower window, Marker → Center writes its x to the sim's centre, the
// keyboard moves it one point and `p` places the peak, the noise marker reads the sim's density, and a marker on the
// sim VNA's S11 reads its complex value — with the VNA plot's drag zoom surviving the frames and a marker drag keeping
// the x window. The spec runs its own server; every test fails on a console error, a page error or an error banner.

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

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);
/** One marker's line in the plot's readout corner (doc/webui.md#layer-2). */
const row = (page: Page, id: string) => page.getByTestId("readout-corner").first().locator(`[data-marker="${id}"]`);
const plot = (page: Page): Locator => page.locator(".plot-canvas").first();
const line = (page: Page) => page.getByTestId("trace-provenance").first();

/** The SI scale of a corner's unit column, for the numbers the specs read back. */
const si_units: Record<string, number> = { "": 1, ns: 1e-9, µs: 1e-6, ms: 1e-3, s: 1, kHz: 1e3, MHz: 1e6, GHz: 1e9, THz: 1e12 };

/** Opens the sim and the page on it, with the Measure key of its card pressed. A plot click hides the rail again, so
 * the specs show it once more before they touch a card control. */
async function openMeasure(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  return device;
}

/** Opens the Traces key and sets a trace's mode; the trace mode lives in the Traces tab since Q7m. */
async function setTraceMode(page: Page, trace: number, mode: string): Promise<void> {
  await openGroup(page, "Traces", card(page, address));
  await page.getByLabel(`Mode of trace ${trace}`).selectOption(mode);
  await openGroup(page, "Measure", card(page, address)); // the Traces key closes the Measure key: the marker keys come back
}

/**
 * The number a corner cell stands for. The x cell splits into a mantissa and a unit column (`96,5` + `MHz`); the other
 * cells carry the whole number (`−163,7 dBm/Hz`). The decimal comma and the minus sign of the UI's readouts go first.
 */
const numberIn = async (page: Page, id: string, cell: string): Promise<number> => {
  const target = row(page, id);
  const text = (((await target.locator(cell).textContent()) ?? "").replaceAll(",", ".").replaceAll("−", "-")).trim();
  if (cell !== ".x") {
    return Number.parseFloat(text);
  }
  const unit = ((await target.locator(".u").first().textContent()) ?? "").trim();
  return Number.parseFloat(text) * (si_units[unit] ?? 1);
};

/** Clicks the plot at a fraction of its width, at its middle height, once the plot is built. */
async function clickPlot(page: Page, where: Locator, fraction: number): Promise<void> {
  // The plot's x extent is set when its first frame is drawn; before that a click has no plot to map onto.
  await expect(where).toHaveAttribute("data-x-min", /\d/);
  const box = (await where.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.click(box.x + box.width * fraction, box.y + box.height / 2);
}

test("a click places the active marker and a drag moves it, fixed and out of window in a narrower window", async ({ page }) => {
  const device = await openMeasure(page);
  await clickPlot(page, plot(page), 0.35);
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  const placed = await numberIn(page, "M1", ".x");
  expect(placed).toBeGreaterThan(90e6);
  expect(placed).toBeLessThan(100e6);
  await showRail(page); // the plot click hid the rail; the marker keys live in the Measure chip
  await expect(page.getByLabel("Activate M1")).toHaveAttribute("aria-pressed", "true"); // the newest is the active one

  // A drag from the marker's own position moves it right, still fixed, and leaves the x window: the zoom belongs to a
  // drag that starts away from a marker.
  const beforeMin = (await plot(page).getAttribute("data-x-min")) ?? "";
  const beforeMax = (await plot(page).getAttribute("data-x-max")) ?? "";
  const box = (await plot(page).boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  await page.mouse.move(box.x + box.width * 0.35, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.35 + 80, box.y + box.height / 2, { steps: 5 });
  await page.mouse.up();
  await expect.poll(() => numberIn(page, "M1", ".x")).toBeGreaterThan(placed + 0.5e6);
  await showRail(page); // the drag hid the rail again
  await expect(page.getByRole("list", { name: "Markers" })).toContainText("at ");
  await expect(plot(page)).toHaveAttribute("data-x-min", beforeMin);
  await expect(plot(page)).toHaveAttribute("data-x-max", beforeMax);

  // A window that ends below the marker leaves it out of window, and the corner's line says so.
  await controlWrite(server, device, [["sweep.stop", placed - 1e6]]);
  await expect(row(page, "M1").locator(".nf")).toContainText("not found — out of window");
});

test("the corner lists every marker, one aligned line each", async ({ page }) => {
  await openMeasure(page);
  const corner = page.getByTestId("readout-corner").first();
  await expect(corner).toContainText("no marker");
  await clickPlot(page, plot(page), 0.35);
  await plot(page).focus();
  await page.keyboard.press("p"); // M2 at the peak
  await page.keyboard.press("n"); // M3 at the active marker
  await expect(corner.locator("[data-marker]")).toHaveCount(3);
  // Each line carries the name, the x with its unit and the level with its unit (doc/webui.md#layer-2).
  await expect(corner.locator('[data-marker="M1"]')).toContainText("MHz");
  await expect(corner.locator('[data-marker="M1"]')).toContainText("dBm");
  // The active marker's line stands out.
  await expect(corner.locator(".r.act")).toHaveCount(1);
});

test("the Marker → Center write moves the sim's centre to the marker", async ({ page }) => {
  const device = await openMeasure(page);
  await card(page, address).getByRole("button", { name: "Take control" }).click();
  await expect(card(page, address).getByRole("button", { name: "Release control" })).toBeVisible();
  await clickPlot(page, plot(page), 0.25);
  await expect(row(page, "M1").locator(".u").first()).toContainText("MHz");
  const placed = await numberIn(page, "M1", ".x");
  await showRail(page); // the plot click hid the rail; the marker actions live in the Measure chip
  const center = page.getByRole("button", { name: "Center", exact: true });
  await expect(center).toBeEnabled(); // the active marker's readout has arrived
  await center.click();
  await expect
    .poll(async () => (await server.rpc("device.read", { device, ids: ["sweep.center"], refresh: true })).values["sweep.center"])
    .toBeCloseTo(placed, -3); // within a kHz of the corner's x
});

test("the keyboard moves the marker one point, a tenth of the window with Shift, and p places the peak", async ({ page }) => {
  await openMeasure(page);
  await clickPlot(page, plot(page), 0.4);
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

test("the noise marker reads the sim's noise density", async ({ page }) => {
  const device = await openMeasure(page);
  await controlWrite(server, device, [["detector", "sample"]]);
  await setTraceMode(page, 1, "average");
  await page.getByRole("button", { name: "Noise", exact: true }).click();
  await expect(row(page, "M1").locator(".extra")).toContainText("dBm/Hz");
  await expect(row(page, "M1").locator(".warn")).toContainText("ENBW"); // the frame's provenance lacks the ratio
  // The window's centre is 2 MHz off the tone, so the marker sits on the noise: the density cancels the RBW and the
  // sample correction, and the sim's floor is −174 dBm/Hz + a 10 dB noise figure, so it reads about −163.7 dBm/Hz.
  await expect(line(page)).toContainText("T1 average 10/10");
  // The extra cell carries the readouts' comma and minus sign.
  const density = Number.parseFloat((((await row(page, "M1").locator(".extra").textContent()) ?? "").replaceAll(",", ".")).replaceAll("−", "-"));
  expect(density).toBeLessThan(-150); // noise, not the tone at −40 dBm
  expect(Math.abs(density + 163.7)).toBeLessThan(6);
});

test("a marker on the sim VNA's S11 reads its complex value, the drag zoom survives the frames and a marker drag keeps the x window", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=5");
  await page.goto(`/#/device/${device}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  const plot = tile(page, 1).locator(".plot-canvas");
  await clickPlot(page, plot, 0.5);
  const corner = tile(page, 1).getByTestId("readout-corner");
  await expect(corner.locator('[data-marker="M1"] .u').first()).toContainText("GHz");
  await expect(corner.locator('[data-marker="M1"] .u').nth(1)).toContainText("∠"); // the complex value as magnitude and phase

  // A drag from the marker's own position moves it and keeps the x window, and a drag zoom of the VNA plot survives
  // the frames that follow, as on the trace view (doc/webui.md#vna-views).
  const before = (await plot.getAttribute("data-x-min")) ?? "";
  const beforeMax = (await plot.getAttribute("data-x-max")) ?? "";
  const box = (await plot.boundingBox()) ?? { x: 0, y: 0, width: 0, height: 0 };
  const placed = (await corner.locator('[data-marker="M1"] .x').textContent()) ?? "";
  await page.mouse.move(box.x + box.width * 0.5, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.5 + 80, box.y + box.height / 2, { steps: 5 });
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