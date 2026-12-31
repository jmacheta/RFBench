import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, openGroup, OwnServer, showRail, writeSettings } from "./helpers";

const server = new OwnServer(19120);
const address = "sim:vna?speed=5";
const shots = process.env.SHOT_DIR ?? "test-results";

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

async function openVna(page: Page, select?: string): Promise<void> {
  const [id] = await server.open(address);
  if (select !== undefined) {
    await writeSettings(server, id, [["s_parameters.select", select]]);
  }
  await page.goto(`/#/device/${id}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
  await showRail(page);
  await page.keyboard.press("Escape");
}

/**
 * A harmonic grid the low-pass mode accepts: 10 MHz to 5.01 GHz in 501 points, so the step equals the start. The alias-free
 * range is then 1/Δf = 100 ns.
 */
async function harmonicGrid(page: Page): Promise<void> {
  await showRail(page);
  await openGroup(page, "Frequency");
  for (const [label, value] of [["Start", "10M"], ["Stop", "5.01G"]] as const) {
    const field = page.getByLabel(label, { exact: true });
    await field.fill(value);
    await field.press("Enter");
    await expect(field).toHaveValue(/./);
  }
}

/** A chip key toggles, so each is pressed only while its `aria-expanded` is not true. */
async function openData(page: Page): Promise<Locator> {
  await showRail(page);
  const vna = card(page, address);
  const key = vna.getByRole("button", { name: "Traces", exact: true });
  if ((await key.getAttribute("aria-expanded")) !== "true") {
    await key.click();
  }
  const expand = vna.locator("[data-time-domain] .shexpand");
  await expand.waitFor({ state: "visible" });
  if ((await expand.getAttribute("aria-expanded")) !== "true") {
    await expand.click();
  }
  return vna;
}

/** Switching a view clears the tile's settings, so the channel goes after it. */
async function tileView(page: Page, view: string, channel: string): Promise<Locator> {
  await page.getByLabel("View of tile 1").selectOption(`s_parameters|${view}`);
  const select = tile(page, 1).getByLabel("Channel");
  await select.selectOption(channel);
  await expect(select).toHaveValue(channel);
  return tile(page, 1).locator("[data-vna-view]");
}

/** From the cursor readout, in dB; NaN when it holds none. */
async function centreDb(page: Page): Promise<number> {
  const plot = tile(page, 1).locator("[data-vna-view]");
  const box = await plot.boundingBox();
  expect(box).not.toBeNull();
  await page.mouse.move(box!.x + box!.width / 2, box!.y + box!.height / 2);
  const text = (await tile(page, 1).locator(".cursor-tag.point:visible").first().textContent()) ?? "";
  const found = /([−-]?\d+(?:\.\d+)?) dB/.exec(text);
  return found === null ? Number.NaN : Number(found[1].replace("−", "-"));
}

test("the band-pass time domain of a harmonic grid peaks at the DUT's delay and a gate around it leaves the pass band", async ({ page }) => {
  await openVna(page);
  await harmonicGrid(page);
  const vna = await openData(page);
  await vna.getByLabel("Time domain mode").selectOption("bandpass");
  await expect(vna.locator("[data-time-domain] .st")).toContainText("band-pass");

  const plot = await tileView(page, "vna_time", "s21");
  // The peak is the DUT's ~3.9 ns group delay; between the lines' 120 ps and 10 ns it is neither a wrap nor the far end of the
  // range.
  await expect(plot).toHaveAttribute("data-x-min", "0");
  await expect
    .poll(async () => Number(await plot.getAttribute("data-x-max")))
    .toBeGreaterThan(5e-8);
  await expect
    .poll(async () => Number(await plot.getAttribute("data-peak")))
    .toBeGreaterThan(120e-12);
  const peak = Number(await plot.getAttribute("data-peak"));
  expect(peak).toBeLessThan(10e-9);

  await tileView(page, "vna_logmag", "s21");
  const before = await centreDb(page);
  expect(before).toBeGreaterThan(-20); // in band the sim's S21 is above −1.5 dB

  // The filter rings long, above −40 dB of the peak to 25 ns: a gate of a few nanoseconds would lower the pass band.
  await openData(page);
  await vna.getByLabel("Time gate").check();
  // The first tick seeds a valid interval around the transform's highest peak.
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  const gate = vna.getByLabel("Time gate start");
  await gate.fill("0");
  await gate.press("Enter");
  const stop = vna.getByLabel("Time gate stop");
  await stop.fill(`${peak + 20e-9} s`);
  await stop.press("Enter");
  await vna.getByLabel("Time gate shape").selectOption("wide");
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  // A start at its stop: the time view gives the reason and no badge shows.
  await tileView(page, "vna_time", "s21");
  await gate.fill(`${peak + 20e-9} s`);
  await gate.press("Enter");
  await expect(page.getByTestId("gated-badge").first()).toHaveCount(0);
  await expect(tile(page, 1).locator("[data-time-reason]")).toContainText("the gate's stop is not above its start");
  await gate.fill("0");
  await gate.press("Enter");
  await expect(page.getByTestId("gated-badge").first()).toBeVisible();
  await page.keyboard.press("Escape"); // the rail aside, so the plot takes the cursor

  await tileView(page, "vna_logmag", "s21");
  const after = await centreDb(page);
  expect(after).toBeGreaterThan(before - 1);
});

for (const [width, height] of [[1920, 1080], [1366, 768]] as const) {
  test(`screenshots of the time domain at ${width}×${height}`, async ({ page }) => {
    await page.setViewportSize({ width, height });
    await openVna(page);
    await harmonicGrid(page);
    const vna = await openData(page);
    await vna.getByLabel("Time domain mode").selectOption("bandpass");
    const plot = await tileView(page, "vna_time", "s11");
    // The alias-free range 1/Δf = 100 ns.
    await expect
      .poll(async () => Number(await plot.getAttribute("data-x-max")))
      .toBeGreaterThan(5e-8);
    await expect
      .poll(async () => (await plot.getAttribute("data-faults")) ?? "")
      .not.toBe("");
    const peak = Number(await plot.getAttribute("data-peak"));
    await openData(page);
    await vna.getByLabel("Time gate").check();
    const gate = vna.getByLabel("Time gate start");
    await gate.fill("0");
    await gate.press("Enter");
    const stop = vna.getByLabel("Time gate stop");
    await stop.fill(`${peak + 20e-9} s`);
    await stop.press("Enter");
    await vna.getByLabel("Time gate shape").selectOption("wide");
    await expect(page.getByTestId("gated-badge").first()).toBeVisible();
    await vna.getByLabel("Time domain mode").scrollIntoViewIfNeeded();
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.waitForTimeout(600); // the plot paints a frame after setting its data attributes: the capture must not show a blank tile
    await page.screenshot({ path: `${shots}/time-${width}x${height}.png` });
    // The first Escape closes the open chip, the second hides the rail so the plot takes the click.
    await page.getByRole("button", { name: "Hide the device rail" }).click();
    await expect(page.locator(".rail")).toHaveCount(0);
    await tile(page, 1).getByLabel("Distance", { exact: true }).check();
    await expect(plot).toHaveAttribute("data-x-min", "0");
    await expect
      .poll(async () => (await plot.getAttribute("data-faults")) ?? "")
      .not.toBe("");
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.waitForTimeout(600); // the view repaints when it turns to distance
    await page.screenshot({ path: `${shots}/distance-${width}x${height}.png` });
  });
}

test("the cable loss of the sim's S11 shows a value", async ({ page }) => {
  await openVna(page);
  await showRail(page);
  const vna = card(page, address);
  await vna.getByRole("button", { name: "Measure", exact: true }).click();
  const chip = page.getByRole("group", { name: "Measure" });
  await chip.getByLabel("Measurement").selectOption("cable_loss");
  // At the band edges the filter reflects nearly everything, so the loss reads near 0 there.
  await expect(chip.getByTestId("measurement-value")).toHaveText(/\d+\.\d\d dB/);
  await expect(chip).toContainText("Loss at start");
  await expect(chip).toContainText("Loss at stop");
  await expect(chip.locator('[data-testid="measurement-row"]')).toHaveCount(2);
});

test("the filter of the sim is a bandpass, and another reference impedance moves the Smith chart", async ({ page }) => {
  await openVna(page, "full");
  await showRail(page);
  const vna = card(page, address);
  await vna.getByRole("button", { name: "Measure", exact: true }).click();
  const chip = page.getByRole("group", { name: "Measure" });
  await chip.getByLabel("Measurement").selectOption("filter");
  await expect(chip.locator('[data-testid="measurement-row"]')).toHaveCount(5);
  await expect(chip).toContainText("Bandpass");
  await chip.getByRole("button", { name: /^De-embedding/ }).click();
  const reference = chip.getByLabel("Ref. impedance");
  await reference.fill("-3");
  await reference.press("Enter");
  await expect(chip.getByRole("alert")).toHaveText("not above 0");
  await reference.blur();
  await expect(reference).toHaveValue("50");
  await expect(chip.getByRole("alert")).toHaveCount(0);
  await reference.fill("75");
  await reference.press("Enter");
  await expect(chip).toContainText("Z0 75 Ω");
  await expect(page.getByText("Z0 75 Ω", { exact: true }).first()).toBeAttached();
  //SHOT filter
});

test("switching dB in the time view builds its axes anew", async ({ page }) => {
  await openVna(page);
  await harmonicGrid(page);
  const vna = await openData(page);
  await vna.getByLabel("Time domain mode").selectOption("bandpass");
  const plot = await tileView(page, "vna_time", "s21");
  await page.keyboard.press("Escape");
  await expect.poll(async () => Number(await plot.getAttribute("data-peak"))).toBeGreaterThan(0);
  // The axis title is drawn on the canvas; a plot keeps the one it was built with.
  const over = await plot.locator(".u-over").elementHandle();
  await tile(page, 1).getByRole("checkbox", { name: "dB" }).check();
  await expect.poll(() => over!.evaluate((el) => el.isConnected)).toBe(false);
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await page.screenshot({ path: `${shots}/time-db-${scheme}.png` });
  }
});

test("the time view takes no marker keys", async ({ page }) => {
  await openVna(page);
  await harmonicGrid(page);
  const plot = await tileView(page, "vna_time", "s21");
  await page.keyboard.press("Escape");
  await expect(plot).toHaveAttribute("aria-label", "vna_time plot");
  await plot.focus();
  await page.keyboard.press("n");
  await tileView(page, "vna_logmag", "s21");
  await showRail(page);
  await page.waitForTimeout(500); // a marker would come with the next sweep
  await expect(tile(page, 1).getByTestId("readout-corner").locator("[data-marker]")).toHaveCount(0);
});
