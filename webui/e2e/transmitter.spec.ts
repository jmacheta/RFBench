import { expect, test, type Page } from "@playwright/test";
import { readFileSync } from "node:fs";
import { card, openGroup, openSim, OwnServer, writeSettings } from "./helpers";

// Phase noise, the emission mask and the spurious search on the sim analyzer (a tone at 100 MHz, −40 dBm, over a noise
// floor): their tables, the L(f) plot, and the mask's export and import. The spec runs its own server.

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

  await select.selectOption("phase_noise");
  await setField(page, "Offsets of the measurement", "10k; 1M; 5M");
  // RBW = span / 500 = 30 kHz on the 1-3-10 ladder: 10 kHz is too near the carrier, the far offsets sit on the floor.
  await expect(rows.filter({ hasText: "below 3 RBW" })).toHaveCount(1);
  await expect(rows.filter({ hasText: "at most" }).first()).toBeVisible();
  await expect(page.getByRole("img", { name: "Phase noise against offset" })).toBeVisible();
  await expect(value).toContainText("dBc/Hz");
  await page.screenshot({ path: "test-results/phase-noise-1920x1080.png" });

  await select.selectOption("sem");
  await expect(rows.first()).toHaveText("pass");
  await setField(page, "Segment 1 limit dBc", "-90");
  await expect(rows.first()).toHaveText("FAIL");
  await page.screenshot({ path: "test-results/sem-1920x1080.png" });
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: "Export mask CSV" }).click();
  const file = await (await download).path();
  const csv = readFileSync(file, "utf8");
  expect(csv).toContain("start,stop,side,dbc,dbm,ibw");
  await page.getByLabel("Mask file").setInputFiles({ name: "mask.csv", mimeType: "text/csv", buffer: Buffer.from(csv.replace("-90", "-20")) });
  await expect(rows.first()).toHaveText("pass");

  await select.selectOption("spurious");
  await setField(page, "Exclude ± of the measurement", "0");
  await setField(page, "Range 1 limit", "-60");
  await expect(rows.first()).toHaveText("FAIL");
  await expect(rows.filter({ hasText: "100 MHz" })).toHaveCount(1);
  await page.screenshot({ path: "test-results/spurious-1920x1080.png" });
  expect(problems).toEqual([]);
});
