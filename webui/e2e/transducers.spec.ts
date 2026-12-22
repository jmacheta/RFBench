import { expect, test as base, type Page } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

// The transducer chain on the sim analyzer: a factor added in the Measure chip moves the trace and is named in the
// provenance line, a table that covers part of the window leaves a gap and a warning, and an antenna factor file turns
// the axis into dBµV/m. The spec runs its own server; every test fails on a console error, a page error or an error
// banner.

const server = new OwnServer(19130);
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

/** Opens the sim and the page on it, with the Measure chip's Transducers section open. */
async function openTransducers(page: Page): Promise<void> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await page.getByTestId("transducers").locator(".shexpand").click();
}

const plot = (page: Page) => page.locator(".plot-canvas").first();
const provenance = (page: Page) => page.getByTestId("trace-provenance").first();

test("a factor is applied to the trace, named in the provenance line, and a part-window table leaves a warning", async ({ page }) => {
  await openTransducers(page);
  await page.getByTestId("add-transducer").click();
  await expect(provenance(page)).toContainText("transducers T1");
  await page.getByTestId("transducers").locator('.sect[data-transducer="T1"] .shexpand').click();
  const last = page.getByLabel("T1 point 2 frequency");
  await last.fill("100M");
  await last.press("Enter");
  await expect(page.getByTestId("transducer-warning")).toHaveText("points outside the transducer tables have no value");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "dBm");
  await page.getByLabel("Apply T1").uncheck();
  await expect(provenance(page)).not.toContainText("transducers");
  await expect(page.getByTestId("transducer-warning")).toHaveCount(0);
});

test("an imported antenna factor turns the axis into dBµV/m, in the light and the dark scheme", async ({ page }) => {
  await openTransducers(page);
  await page.getByTestId("import-transducers").setInputFiles({
    name: "horn.csv",
    mimeType: "text/csv",
    buffer: Buffer.from("# kind=antenna name=Horn\nf,db\n90000000,8\n105000000,14\n"),
  });
  await expect(plot(page)).toHaveAttribute("data-y-unit", "dBµV/m");
  await expect(provenance(page)).toContainText("transducers Horn");
  // The device's −130 … −30 dBm axis no longer applies: the plot fits the corrected values.
  await expect.poll(async () => Number(await plot(page).getAttribute("data-y-max"))).toBeGreaterThan(50);
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await expect(page.locator("html")).toHaveAttribute("data-scheme", scheme);
    await page.screenshot({ path: test.info().outputPath(`transducers-${scheme}.png`) });
  }
});

/** Types a value into one field of the factor T1 and commits it. */
async function setField(page: Page, field: string, value: string): Promise<void> {
  const input = page.getByLabel(`T1 ${field}`);
  await input.fill(value);
  await input.press("Enter");
}

test("editing a factor's dB values moves the axis, and a leading gap leaves Autoscale a finite range", async ({ page }) => {
  await openTransducers(page);
  await page.getByTestId("add-transducer").click();
  await expect(provenance(page)).toContainText("transducers T1");
  await page.getByTestId("transducers").locator('.sect[data-transducer="T1"] .shexpand').click();
  const top = async () => Number(await plot(page).getAttribute("data-y-max"));
  await expect.poll(top).toBeLessThan(0);
  await setField(page, "point 1 factor", "60");
  await setField(page, "point 2 factor", "60");
  await expect.poll(top).toBeGreaterThan(0);
  await setField(page, "point 1 frequency", "100M");
  await expect(page.getByTestId("transducer-warning")).toBeVisible();
  await page.getByRole("checkbox", { name: "Autoscale" }).check();
  await expect.poll(top).toBeGreaterThan(0);
  await expect.poll(async () => Number(await plot(page).getAttribute("data-y-min"))).toBeLessThan(await top());
  await page.screenshot({ path: test.info().outputPath("transducers-gap.png") });
});
