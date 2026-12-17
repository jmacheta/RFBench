import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, openGroup, OwnServer, showRail } from "./helpers";

// The VNA time domain of the UI (doc/webui.md#vna-views, #layer-2, doc/measurement.md#time-domain): a harmonic grid's
// band-pass transform peaking at the DUT's delay, a gate around that peak leaving the pass band in the Log mag view,
// and the cable loss on S11. The spec runs its own server on 19120. Every test fails on a console error, a page error
// or an error banner.

const server = new OwnServer(19120);
const address = "sim:vna?speed=5";
// The screenshots of the time domain: test-results by default, the Q9I_SHOTS directory when the environment sets one.
const shots = process.env.Q9I_SHOTS ?? "test-results";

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

/** Opens a sim VNA through the protocol and the page on it, and takes control of it — the window and the layer-2 settings are writes. */
async function openVna(page: Page): Promise<void> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
  await page.keyboard.press("Escape");
}

/**
 * Puts the VNA on a harmonic grid the low-pass mode accepts: start 10 MHz, stop 5.01 GHz at the default 501 points,
 * so the step is 10 MHz and the start equals it. The alias-free range is then 1/Δf = 100 ns.
 */
async function harmonicGrid(page: Page): Promise<void> {
  await showRail(page);
  await openGroup(page, "Frequency");
  for (const [label, value] of [["Start", "10M"], ["Stop", "5.01G"]] as const) {
    const field = page.getByLabel(label, { exact: true });
    await field.fill(value);
    await field.press("Enter");
    await expect(field).toHaveValue(/./, { timeout: 10_000 });
  }
}

/**
 * Opens the Traces chip's Data section and returns the card: a chip key toggles, so each is pressed only while its
 * `aria-expanded` is not true, and the section's own header the same way.
 *
 * @param page the page to drive
 *
 * @return the VNA card
 */
async function openData(page: Page): Promise<Locator> {
  await showRail(page);
  const vna = card(page, address);
  const key = vna.getByRole("button", { name: "Traces", exact: true });
  if ((await key.getAttribute("aria-expanded")) !== "true") {
    await key.click();
  }
  const expand = vna.locator("[data-trace-data] .shexpand");
  await expand.waitFor({ state: "visible", timeout: 10_000 });
  if ((await expand.getAttribute("aria-expanded")) !== "true") {
    await expand.click();
  }
  return vna;
}

/**
 * Puts tile 1 on a view and sets its channel: switching a view clears the tile's settings, so the channel goes after
 * it, not before (doc/webui.md#vna-views).
 *
 * @param page the page to drive
 * @param view the view's id
 * @param channel the channel id
 *
 * @return the tile's plot element
 */
async function tileView(page: Page, view: string, channel: string): Promise<Locator> {
  await page.getByLabel("View of tile 1").selectOption(`s_parameters|${view}`);
  const select = tile(page, 1).getByLabel("Channel");
  await select.selectOption(channel);
  await expect(select).toHaveValue(channel);
  return tile(page, 1).locator("[data-vna-view]");
}

/** The level the cursor readout shows at the plot's horizontal centre, in dB; NaN when the readout holds none. */
async function centreDb(page: Page): Promise<number> {
  const plot = tile(page, 1).locator("[data-vna-view]");
  const box = await plot.boundingBox();
  expect(box).not.toBeNull();
  await page.mouse.move(box!.x + box!.width / 2, box!.y + box!.height / 2);
  const text = (await tile(page, 1).locator("[data-readout]").textContent()) ?? "";
  // The readout line writes a value with `toFixed(2)`, so its decimal point is a point, not the corner's comma.
  const found = /(-?\d+(?:\.\d+)?) dB/.exec(text);
  return found === null ? Number.NaN : Number(found[1]);
}

test("the band-pass time domain of a harmonic grid peaks at the DUT's delay and a gate around it leaves the pass band", async ({ page }) => {
  await openVna(page);
  await harmonicGrid(page);
  const vna = await openData(page);
  await vna.getByLabel("Time domain mode").selectOption("bandpass");
  await expect(vna.locator("[data-trace-data] .st")).toContainText("band-pass");

  // Tile 1 on the Time domain view of the transmission S21.
  const plot = await tileView(page, "vna_time", "s21");
  // The x axis spans the alias-free range 1/Δf = 100 ns. The peak is the DUT's ~3.9 ns group delay (a 5-pole Chebyshev
  // between two 60 ps lines, plugins/sim/src/vna_model.cpp); the bound is the lines' 120 ps and 10 ns, so the peak is
  // neither a wrap nor the far end of the range.
  await expect(plot).toHaveAttribute("data-x-min", "0", { timeout: 20_000 });
  await expect
    .poll(async () => Number(await plot.getAttribute("data-x-max")), { timeout: 20_000 })
    .toBeGreaterThan(5e-8);
  await expect
    .poll(async () => Number(await plot.getAttribute("data-peak")), { timeout: 20_000 })
    .toBeGreaterThan(120e-12);
  const peak = Number(await plot.getAttribute("data-peak"));
  expect(peak).toBeLessThan(10e-9);

  // The Log mag view of S21 at the band centre, before the gate.
  await tileView(page, "vna_logmag", "s21");
  const before = await centreDb(page);
  expect(before).toBeGreaterThan(-20); // in band the sim's S21 is above −1.5 dB

  // A wide gate around the peak, wide enough to hold the whole response: the DUT's 5-pole Chebyshev of Q 300 rings
  // long, its impulse above −40 dB of the peak from 0.88 ns to 24.95 ns, so a gate of a few nanoseconds cuts its
  // energy and the pass band drops. From 0 to 20 ns past the peak it keeps all of it, and the pass band comes back
  // within 0.11 dB (the worst in-band change over the band, measured on the sim's own ABCD model).
  await openData(page);
  await vna.getByLabel("Time gate").check();
  // The first tick seeds a valid interval around the transform's highest peak, so the gate validates at once and the
  // badge shows; it stays through the edges below (doc/webui.md#vna-views).
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  const gate = vna.getByLabel("Time gate start");
  await gate.fill("0");
  await gate.press("Enter");
  const stop = vna.getByLabel("Time gate stop");
  await stop.fill(String(peak + 20e-9));
  await stop.press("Enter");
  await vna.getByLabel("Time gate shape").selectOption("wide");
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  // An invalid gate — its start at its stop — reads the transform's reason on the time view and shows no badge; the
  // valid gate comes back for the pass-band check.
  await tileView(page, "vna_time", "s21");
  await gate.fill(String(peak + 20e-9));
  await gate.press("Enter");
  await expect(page.getByTestId("gated-badge").first()).toHaveCount(0);
  await expect(tile(page, 1).locator("[data-time-reason]")).toContainText("the gate's stop is not above its start");
  await gate.fill("0");
  await gate.press("Enter");
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  await page.keyboard.press("Escape"); // the rail aside again, so the plot takes the cursor

  await tileView(page, "vna_logmag", "s21");
  const after = await centreDb(page);
  // The gate replaced the channel's S, and the pass band is still there: within 1 dB of the ungated level.
  expect(after).toBeGreaterThan(before - 1);
});

for (const [width, height] of [[1920, 1080], [1366, 768]] as const) {
  test(`screenshots of the time domain at ${width}×${height}`, async ({ page }) => {
    await page.setViewportSize({ width, height });
    await openVna(page);
    await harmonicGrid(page);
    const vna = await openData(page);
    await vna.getByLabel("Time domain mode").selectOption("bandpass");
    // Tile 1 on the Time domain view of the reflection S11, so the DTF lists its faults.
    const plot = await tileView(page, "vna_time", "s11");
    // The transform ran: the x axis spans the alias-free range 1/Δf = 100 ns and the DTF lists the reflection's faults.
    await expect
      .poll(async () => Number(await plot.getAttribute("data-x-max")), { timeout: 20_000 })
      .toBeGreaterThan(5e-8);
    await expect
      .poll(async () => (await plot.getAttribute("data-faults")) ?? "", { timeout: 20_000 })
      .not.toBe("");
    const peak = Number(await plot.getAttribute("data-peak"));
    // The gate on around the response and the Time domain settings open beside it.
    await openData(page);
    await vna.getByLabel("Time gate").check();
    const gate = vna.getByLabel("Time gate start");
    await gate.fill("0");
    await gate.press("Enter");
    const stop = vna.getByLabel("Time gate stop");
    await stop.fill(String(peak + 20e-9));
    await stop.press("Enter");
    await vna.getByLabel("Time gate shape").selectOption("wide");
    await expect(page.getByTestId("gated-badge").first()).toBeVisible();
    await vna.getByLabel("Time domain mode").scrollIntoViewIfNeeded();
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.waitForTimeout(600); // the plot paints a frame after setting its data attributes; the settle lets that frame land so the capture shows the view, not a blank tile
    await page.screenshot({ path: `${shots}/q9i-time-${width}x${height}.png` });
    // The same view in distance, with the DTF marks: the x axis turns to metres and the faults are labelled. The first
    // Escape closes the open Traces chip (the card takes it first), the second hides the rail so the plot takes the click.
    await page.keyboard.press("Escape");
    await page.keyboard.press("Escape");
    await expect(page.locator(".rail")).toHaveCount(0);
    await tile(page, 1).getByLabel("Distance", { exact: true }).check();
    await expect(plot).toHaveAttribute("data-x-min", "0");
    await expect
      .poll(async () => (await plot.getAttribute("data-faults")) ?? "", { timeout: 20_000 })
      .not.toBe("");
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.waitForTimeout(600); // the view repaints when it turns to distance; the settle lets that frame land so the capture shows the marks, not a blank tile
    await page.screenshot({ path: `${shots}/q9i-distance-${width}x${height}.png` });
  });
}

test("the cable loss of the sim's S11 shows a value", async ({ page }) => {
  await openVna(page);
  await showRail(page);
  const vna = card(page, address);
  await vna.getByRole("button", { name: "Measure", exact: true }).click();
  const chip = page.getByRole("group", { name: "Measure" });
  await chip.getByLabel("Measurement").selectOption("cable_loss");
  // The frame's first channel is S11, a reflection, so the measurement computes: a headline value in dB and the loss
  // at both ends of the window. At the band edges the filter reflects nearly everything, so those read near 0.
  await expect(chip.getByTestId("measurement-value")).toHaveText(/\d+,\d\d dB/);
  await expect(chip).toContainText("Loss at start");
  await expect(chip).toContainText("Loss at stop");
  await expect(chip.locator('[data-testid="measurement-row"]')).toHaveCount(2);
});
