import { expect, test as base } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer, tileEntry } from "./helpers";

// The spectrum the server computes from an IQ stream: a device in IQ mode shows it in its tile, and the Traces chip
// changes how it is taken. The spec runs its own server; every test fails on a console error or a page error.

const server = new OwnServer(18700);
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

test("an IQ stream has a spectrum and a waterfall whose RBW and window the Bandwidth chip sets", async ({ page }) => {
  const [device] = await server.open(address);
  await writeSettings(server, device, [["mode", "iq"], ["tone.frequency", 100.1e6]]);
  await page.goto(`/#/device/${device}`);
  const tile = page.locator("section.tile").first();
  await expect(tile.locator(".plot-canvas")).toBeVisible();
  const line = page.getByTestId("trace-provenance").first();
  await expect(line).toContainText("RBW 489"); // 2.0044 bins of 1 MS/s / 4096
  await (await tileEntry(page, 1, "Show provenance")).click();
  const full = tile.locator("p.provenance");
  await expect(full).toContainText("Window blackman_harris");
  await expect(full).toContainText("FFT size 4096");

  await openGroup(page, "Bandwidth", card(page, address));
  const chip = page.getByRole("group", { name: "Spectrum from IQ" });
  await chip.getByLabel("Spectrum window").selectOption("hann");
  await expect(full).toContainText("Window hann");
  await chip.getByLabel("Spectrum RBW").fill("1 kHz");
  await chip.getByLabel("Spectrum RBW").press("Enter");
  await expect(line).toContainText(/RBW 1(,0+)? kHz/);

  await tile.getByRole("combobox", { name: "View of tile 1" }).selectOption("rx.spectrum|waterfall");
  await expect(tile.locator("canvas").first()).toBeVisible();
});
