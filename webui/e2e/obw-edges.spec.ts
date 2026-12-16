import { expect, test as base, type Page } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

// The OBW's edges reach the canvas as the vertical lines of doc/webui.md#layer-2: two columns of axis colour across
// the plot's height, where no other drawing leaves one.
const server = new OwnServer(18559);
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

/** The columns of the plot's middle that hold an axis-coloured pixel across most of its height: the OBW's edges. */
async function edgeColumns(page: Page): Promise<number> {
  return page.evaluate(() => {
    const canvas = document.querySelector("canvas");
    if (!(canvas instanceof HTMLCanvasElement)) {
      return 0;
    }
    const context = canvas.getContext("2d");
    if (context === null) {
      return 0;
    }
    const { width, height } = canvas;
    const pixels = context.getImageData(0, 0, width, height).data;
    let columns = 0;
    for (let x = Math.floor(width * 0.2); x < Math.floor(width * 0.8); ++x) {
      let dark = 0;
      for (let y = 0; y < height; ++y) {
        const at = (y * width + x) * 4;
        const [r, g, b] = [pixels[at], pixels[at + 1], pixels[at + 2]];
        if (r > 74 && r < 98 && g > 80 && g < 104 && b > 88 && b < 112) {
          ++dark;
        }
      }
      if (dark > height * 0.5) {
        ++columns;
      }
    }
    return columns;
  });
}

test("the OBW draws its edges as vertical lines on the canvas", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await page.getByLabel("Measurement", { exact: true }).selectOption("obw");
  await expect.poll(() => edgeColumns(page)).toBeGreaterThanOrEqual(2);
  await expect(page.locator('[data-testid="measurement-corner"]')).toContainText("OBW");
});