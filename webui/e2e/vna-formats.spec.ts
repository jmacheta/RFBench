import { readFileSync } from "node:fs";
import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, OwnServer, showRail, tileEntry } from "./helpers";

// The VNA formats of the UI: smoothing changing the drawn trace, a phase limit line's PASS/FAIL badge, a ripple band's
// brackets and result, and the marker's impedance in the Smith chart's corner. The spec runs its own server on 18980.
// Every test fails on a console error, a page error or an error banner.

const server = new OwnServer(18980);
const address = "sim:vna?speed=5";
// The screenshots of the VNA scene: test-results by default, the SHOT_DIR directory when the environment sets one.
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
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);

/** Opens a sim VNA through the protocol and the page on it; the 2×2 preset of S11 log mag, S11 Smith, S21 mag + phase and S11 VSWR. */
async function openVna(page: Page): Promise<void> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
}

/** Opens the Measure chip of the VNA card and one of its sections; the card shows one chip at a time. */
async function openMeasure(page: Page, section: "limit-lines" | "ripple"): Promise<Locator> {
  await showRail(page);
  const vna = card(page, address);
  await vna.getByRole("button", { name: "Measure", exact: true }).click();
  const chip = page.getByRole("group", { name: "Measure" });
  await chip.getByTestId(section).locator(".shexpand").click();
  return chip;
}

/** The span of the values the tile draws, from its CSV export. */
async function drawnSpan(page: Page): Promise<number> {
  const [download] = await Promise.all([page.waitForEvent("download"), (await tileEntry(page, 1, /Export CSV/)).click()]);
  const rows = readFileSync(await download.path(), "utf8").split("\n").filter((line) => line !== "" && !line.startsWith("#"));
  const values = rows.slice(1).map((line) => Number(line.split(",")[1]));
  return Math.max(...values) - Math.min(...values);
}

test("smoothing flattens the drawn log magnitude and the axis stays", async ({ page }) => {
  await openVna(page);
  const plot = tile(page, 1).locator("[data-vna-view]");
  await expect(plot).toHaveAttribute("data-y-min", /-?\d/);
  const axis = [await plot.getAttribute("data-y-min"), await plot.getAttribute("data-y-max")];
  const before = await drawnSpan(page);
  expect(before).toBeGreaterThan(10); // the filter's shape spans more than one 10 dB step
  await showRail(page);
  const vna = card(page, address);
  await vna.getByRole("button", { name: "Traces", exact: true }).click();
  await vna.locator("[data-trace-data] .shexpand").click(); // the Data section opens
  const smoothing = vna.getByLabel("Smoothing", { exact: true });
  await smoothing.fill("100");
  await smoothing.press("Enter");
  await expect(vna.locator("[data-trace-data] .st")).toContainText("smooth 100%");
  await page.getByRole("button", { name: "Hide the device rail" }).click();
  await expect.poll(() => drawnSpan(page), { timeout: 20_000 }).toBeLessThan(before / 2);
  // The trace changed, the axis did not.
  expect([await plot.getAttribute("data-y-min"), await plot.getAttribute("data-y-max")]).toEqual(axis);
});

test("a phase limit line shows its FAIL and its PASS badge", async ({ page }) => {
  await openVna(page);
  const chip = await openMeasure(page, "limit-lines");
  await page.getByTestId("add-limit").click();
  const line = chip.locator('.sect[data-limit="L1"]');
  await line.locator(".shexpand").click();
  await line.getByLabel("Format of L1").selectOption("phase");
  const badge = page.getByTestId("limit-badge").first();
  // The upper line at 0°: the phase of S11 runs above 0 somewhere, so the server's verdict is FAIL.
  await expect(badge).toHaveAttribute("data-passed", "false");
  // Raised to 180° every point sits at or below it: PASS.
  for (const point of [1, 2]) {
    const field = line.getByLabel(`L1 point ${point} y`);
    await field.fill("180");
    await field.press("Enter");
  }
  await expect(badge).toHaveAttribute("data-passed", "true");
  await expect(badge).toHaveText("PASS");
});

test("a ripple band shows its bracket and result on the matching view", async ({ page }) => {
  await openVna(page);
  const chip = await openMeasure(page, "ripple");
  await page.getByTestId("add-ripple").click();
  const table = chip.locator('.sect[data-ripple="R1"]');
  await expect(table).toBeVisible(); // a new table opens at once
  const plot = tile(page, 1).locator("[data-vna-view]");
  // The band spans the window: its bracket marks 1.5…3.5 GHz on the log mag view, and a 0 limit fails.
  await expect(plot).toHaveAttribute("data-bands", "R1:1.5|3.5");
  const badge = page.getByTestId("ripple-badge").first();
  await expect(badge).toHaveAttribute("data-passed", "false");
  const max = table.getByLabel("R1 band 1 max ripple");
  await max.fill("100");
  await max.press("Enter");
  await expect(badge).toHaveAttribute("data-passed", "true");
  await expect(badge).toHaveText("PASS");
  // A second band on the full-window table starts over at the window's start, valid and inside it.
  await table.getByLabel("Add a band to R1").click();
  await expect(plot).toHaveAttribute("data-bands", "R1:1.5|3.5,1.5|2.5");
  // The new band's limit is 0 dB, so it fails once the server has measured it; a limit of 100 dB passes it.
  await expect(badge).toHaveAttribute("title", /^band 2 of R1 fails/);
  const second = table.getByLabel("R1 band 2 max ripple");
  await second.fill("100");
  await second.press("Enter");
  await expect(badge).toHaveAttribute("data-passed", "true");
  // A table in another format draws no bracket on this view.
  await table.getByLabel("Format of R1").selectOption("phase");
  await expect(plot).toHaveAttribute("data-bands", "");
  // The swr format draws its bracket on the VSWR view, whose id differs from the format's name.
  await table.getByLabel("Format of R1").selectOption("swr");
  await page.getByLabel("View of tile 1").selectOption("s_parameters|vna_vswr");
  await expect(plot).toHaveAttribute("data-bands", "R1:1.5|3.5,1.5|2.5");
});

test("the marker shows its impedance on the Smith chart", async ({ page }) => {
  await openVna(page);
  const smith = tile(page, 2).locator("canvas[data-vna-view]");
  await expect(smith).toHaveAttribute("data-points", "501");
  const box = await smith.boundingBox();
  expect(box).not.toBeNull();
  await page.mouse.click(box!.x + box!.width / 2, box!.y + box!.height / 2, { button: "right" }); // Γ = 0: the in-band match near 50 Ω
  await page.getByRole("menuitem", { name: "Add marker here" }).click();
  const corner = tile(page, 2).locator("[data-testid='readout-corner']");
  await expect(corner.locator("[data-marker='M1']")).toBeVisible();
  await expect(corner.locator("[data-marker='M1'] .num.y")).toHaveText(/\d+\.\d\d [+−] j\d+\.\d\d/);
  await expect(corner.locator("[data-marker='M1'] .u").last()).toHaveText("Ω");
});

for (const [width, height] of [[1920, 1080], [1366, 768]] as const) {
  test(`screenshots of the VNA scene at ${width}×${height}`, async ({ page }) => {
    await page.setViewportSize({ width, height });
    await openVna(page);
    // The phase limit shows on tile 4's phase view; the ripple band on tile 1's log mag view.
    await page.getByLabel("View of tile 4").selectOption("s_parameters|vna_phase");
    // The Measure chip: the Limit lines and the Ripple section; the phase limit at 90° fails inside the plot and the
    // band at 0 fails, so both badges and the drawn line show.
    const chip = await openMeasure(page, "limit-lines");
    await page.getByTestId("add-limit").click();
    const line = chip.locator('.sect[data-limit="L1"]');
    await line.locator(".shexpand").click();
    await line.getByLabel("Format of L1").selectOption("phase");
    for (const point of [1, 2]) {
      const field = line.getByLabel(`L1 point ${point} y`);
      await field.fill("90");
      await field.press("Enter");
    }
    await chip.getByTestId("ripple").locator(".shexpand").click();
    await page.getByTestId("add-ripple").click();
    await expect(page.getByTestId("limit-badge").first()).toHaveAttribute("data-passed", "false");
    await expect(page.getByTestId("ripple-badge").first()).toHaveAttribute("data-passed", "false");
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.screenshot({ path: `${shots}/measure-${width}x${height}.png` });
    // The Traces chip: the Data section with smoothing on; the card shows one chip at a time.
    const vna = card(page, address);
    await vna.getByRole("button", { name: "Traces", exact: true }).click();
    await vna.locator("[data-trace-data] .shexpand").click();
    const smoothing = vna.getByLabel("Smoothing", { exact: true });
    await smoothing.fill("40");
    await smoothing.press("Enter");
    await expect(vna.locator("[data-trace-data] .st")).toContainText("smooth 40%");
    await expect(page.getByTestId("ripple-badge").first()).toHaveAttribute("data-passed", "false");
    await page.evaluate(() => (document.activeElement instanceof HTMLElement ? document.activeElement.blur() : undefined));
    await page.screenshot({ path: `${shots}/data-${width}x${height}.png` });
  });
}