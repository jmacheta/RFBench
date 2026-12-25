import { expect, test, type Page } from "@playwright/test";
import { readFileSync } from "node:fs";
import { card, openGroup, openSim, OwnServer, writeSettings } from "./helpers";

// Phase noise, the emission mask and the spurious search on the sim analyzer (a tone at 100 MHz, −40 dBm, over a noise
// floor): their table dialogs, their lines in the panel, the L(f) view, and the mask's export and import. The spec
// runs its own server.

const server = new OwnServer(19260);
const address = "sim:analyzer";

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

async function setField(page: Page, label: string, text: string): Promise<void> {
  const field = page.getByLabel(label, { exact: true });
  await field.fill(text);
  await field.press("Enter");
}

test("phase noise, the emission mask and the spurious search show their results", async ({ page }) => {
  const problems: string[] = [];
  page.on("pageerror", (error) => problems.push(error.message));
  await openSim(page);
  const device = /#\/device\/([^/?]+)/.exec(page.url())![1];
  await writeSettings(server, device, [["detector", "rms"], ["sweep.start", 90e6], ["sweep.stop", 110e6]]);
  await openGroup(page, "Measure", card(page, address));
  const select = page.getByLabel("Measurement", { exact: true });
  const rows = page.locator('[data-testid="measurement-row"]');
  const value = page.getByTestId("measurement-value");

  const lines = page.getByTestId("measurement-line");
  const dialog = page.getByRole("dialog");
  const plot = page.locator('section[aria-label="Tile 1"] .plot-canvas');

  // The view says what to do before the measurement is chosen.
  await page.getByLabel("View of tile 1").selectOption("spectrum|phase_noise");
  await expect(page.getByText("Choose Phase noise in the Measure section")).toBeVisible();

  await select.selectOption("phase_noise");
  await page.getByRole("button", { name: "Edit offsets…" }).click();
  await expect(dialog.locator("tbody tr")).toHaveCount(4);
  await dialog.getByRole("button", { name: "Remove offset 4" }).click();
  await expect(dialog.locator("tbody tr")).toHaveCount(3);
  await setField(page, "Offset 1", "10k");
  await setField(page, "Offset 2", "1M");
  await setField(page, "Offset 3", "5M");
  await dialog.getByRole("button", { name: "Close" }).click();
  // RBW = span / 500 = 30 kHz on the 1-3-10 ladder: 10 kHz is too near the carrier, the far offsets sit on the floor.
  await expect(lines).toHaveCount(3);
  await expect(lines.filter({ hasText: "below 3 RBW" })).toHaveCount(1);
  await expect(lines.filter({ hasText: /≤ −\d+,\d\d dBc\/Hz/ }).first()).toBeVisible();
  await expect(page.getByRole("img", { name: "Phase noise against offset" })).toBeVisible();
  await expect(value).toContainText("dBc/Hz");

  // L(f) in the tile: a log axis of the offset, dBc/Hz, and an axis that stays from sweep to sweep.
  await expect(plot).toHaveAttribute("data-y-unit", "dBc/Hz");
  const axis = () => plot.evaluate((element: HTMLElement) => [element.dataset.yMin, element.dataset.yMax, element.dataset.xMin, element.dataset.xMax].join());
  const held = await axis();
  const [, , low, high] = held.split(",").map(Number);
  expect(Math.log10(low) % 1).toBe(0);
  expect(Math.log10(high) % 1).toBe(0);
  await page.waitForTimeout(1500);
  expect(await axis()).toBe(held);
  await page.screenshot({ path: "test-results/phase-noise-1920x1080.png" });

  // Limits: none, no verdict line. The sim's sidebands are all floor, so a generous line passes and a tight one decides
  // nothing; a transducer factor that raises 101-103 MHz above the floor fails it.
  const verdict = page.getByTestId("verdict-corner");
  await expect(verdict).toBeHidden();
  await page.getByRole("button", { name: "Edit offsets…" }).click();
  await setField(page, "Offset 1", "100k");
  await setField(page, "Offset 2", "2M");
  await setField(page, "Offset 1 limit", "-20");
  await setField(page, "Offset 3 limit", "-20");
  await expect(verdict).toContainText("PASS");
  await expect(rows.first()).toHaveText("pass");
  await expect(lines.filter({ hasText: "PASS" })).toHaveCount(2);
  await setField(page, "Offset 3 limit", "-200");
  await expect(lines.filter({ hasText: "no verdict" })).toHaveCount(1);
  await setField(page, "Offset 3 limit", "-20");
  await dialog.getByRole("button", { name: "Close" }).click();
  await page.getByTestId("transducers").locator(".shexpand").click();
  await page.getByTestId("import-transducers").setInputFiles({
    name: "bump.csv",
    mimeType: "text/csv",
    buffer: Buffer.from("# kind=loss name=Bump\nf,db\n90000000,0\n100900000,0\n101000000,40\n103000000,40\n103100000,0\n110000000,0\n"),
  });
  await page.getByRole("button", { name: "Edit offsets…" }).click();
  await setField(page, "Offset 2 limit", "-150");
  await expect(verdict).toContainText(/FAIL, −\d+,\d\d dB at/);
  await expect(rows.first()).toHaveText("FAIL");
  await expect(lines.filter({ hasText: "FAIL" })).toHaveCount(1);
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await page.waitForTimeout(800);
    await page.screenshot({ path: `test-results/phase-noise-limits-dialog-${scheme}.png` });
    await page.keyboard.press("Escape");
    await page.waitForTimeout(500);
    await page.screenshot({ path: `test-results/phase-noise-limits-${scheme}.png` });
    await page.getByRole("button", { name: "Edit offsets…" }).click();
  }
  await dialog.getByRole("button", { name: "Close" }).click();
  await page.getByLabel("Apply Bump").uncheck();

  await page.getByLabel("View of tile 1").selectOption("spectrum|trace");
  await select.selectOption("sem");
  await expect(rows.first()).toHaveText("pass");
  await expect(lines).toHaveCount(2);
  await page.getByRole("button", { name: "Edit mask…" }).click();
  await setField(page, "Segment 2 limit dBc", "-90");
  await expect(rows.first()).toHaveText("FAIL");
  await expect(lines.first()).toContainText("−90 dBc"); // the failing segment leads
  await expect(lines.first()).toContainText("FAIL");
  await dialog.getByRole("button", { name: "Duplicate segment 2" }).click();
  await expect(lines).toHaveCount(3);
  await dialog.getByRole("button", { name: "Remove segment 3" }).click();
  await dialog.getByRole("button", { name: "+ Add segment" }).click();
  await expect(lines).toHaveCount(3);
  await dialog.getByRole("button", { name: "Remove segment 3" }).click();
  await expect(lines).toHaveCount(2);
  await page.screenshot({ path: "test-results/sem-1920x1080.png" });
  const download = page.waitForEvent("download");
  await dialog.getByRole("button", { name: "Export mask CSV" }).click();
  const file = await (await download).path();
  const csv = readFileSync(file, "utf8");
  expect(csv).toContain("start,stop,side,dbc,dbm,ibw");
  await page.getByLabel("Mask file").setInputFiles({ name: "mask.csv", mimeType: "text/csv", buffer: Buffer.from(csv.replace("-90", "-20")) });
  await expect(rows.first()).toHaveText("pass");
  // Escape closes the dialog and leaves the section open.
  await page.keyboard.press("Escape");
  await expect(dialog).toBeHidden();
  await expect(lines).toHaveCount(2);

  await select.selectOption("spurious");
  await setField(page, "Exclude ± of the measurement", "0");
  await page.getByRole("button", { name: "Edit ranges…" }).click();
  await setField(page, "Range 1 limit", "-60");
  await dialog.getByRole("button", { name: "Close" }).click();
  await expect(rows.first()).toHaveText("FAIL");
  await expect(rows.filter({ hasText: "100 MHz" })).toHaveCount(1);
  await expect(lines).toHaveText([/90–110 MHz\s*−60 dBm\s*margin −\d+,\d\d dB\s*FAIL/]);
  await page.screenshot({ path: "test-results/spurious-1920x1080.png" });
  expect(problems).toEqual([]);
});

test("the spurious ranges run one after another with their own settings", async ({ page }) => {
  const problems: string[] = [];
  page.on("pageerror", (error) => problems.push(error.message));
  await openSim(page);
  const device = /#\/device\/([^/?]+)/.exec(page.url())![1];
  await writeSettings(server, device, [["sweep.start", 90e6], ["sweep.stop", 110e6]]);
  await openGroup(page, "Measure", card(page, address));
  await page.getByLabel("Measurement", { exact: true }).selectOption("spurious");
  // The sim's one tone is the carrier: nothing around it is left out.
  await setField(page, "Exclude ± of the measurement", "0");
  await page.getByRole("button", { name: "Edit ranges…" }).click();
  const dialog = page.getByRole("dialog");
  // The sim has an RBW and a reference level to set and no attenuation.
  await expect(dialog.getByRole("columnheader", { name: "RBW" })).toBeVisible();
  await expect(dialog.getByRole("columnheader", { name: "Ref level" })).toBeVisible();
  await expect(dialog.getByRole("columnheader", { name: "Attenuation" })).toHaveCount(0);
  await setField(page, "Range 1 limit", "-60");
  await setField(page, "Range 1 RBW", "10k");
  await dialog.getByRole("button", { name: "+ Add range" }).click();
  await setField(page, "Range 2 to", "250M");
  await setField(page, "Range 2 from", "150M");
  await setField(page, "Range 2 limit", "-40");
  await setField(page, "Range 2 RBW", "");

  const run = dialog.getByRole("button", { name: "Run over all ranges" });
  const verdict = dialog.getByTestId("spurious-verdict");
  const rows = dialog.getByTestId("spurious-range");
  await run.click();
  await expect(verdict).toHaveText("FAIL");
  await expect(rows).toHaveCount(2);
  await expect(rows.first()).toContainText("10 kHz");
  await expect(rows.first()).toContainText("FAIL");
  await expect(rows.nth(1)).toContainText("PASS");
  await expect(dialog.getByTestId("spur").first()).toContainText("100");
  await page.screenshot({ path: "test-results/spurious-run.png" });
  await page.emulateMedia({ colorScheme: "dark" });
  await page.screenshot({ path: "test-results/spurious-run-dark.png" });
  await page.emulateMedia({ colorScheme: "light" });

  const download = page.waitForEvent("download");
  await dialog.getByRole("button", { name: "Export result CSV" }).click();
  const csv = readFileSync(await (await download).path(), "utf8");
  expect(csv).toContain("# verdict=FAIL");
  expect(csv).toMatch(/^1,90000000,110000000,-60,10000,,[^,]+,FAIL,1000?\d*/m);

  await setField(page, "Range 1 limit", "-20");
  await run.click();
  await expect(verdict).toHaveText("PASS");

  // A slow range: the run is cancelled.
  await setField(page, "Range 1 from", "99M");
  await setField(page, "Range 1 to", "101M");
  await setField(page, "Range 1 RBW", "1k");
  await run.click();
  await expect(dialog.getByRole("progressbar", { name: "Spurious search progress" })).toBeVisible();
  await expect(run).toBeDisabled();
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(dialog.getByRole("alert")).toHaveText("the spurious search was cancelled", { timeout: 30_000 });
  expect(problems).toEqual([]);
});
