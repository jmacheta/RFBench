import { expect, test as base, type Page } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

// Limit lines on the sim analyzer: a line drawn on the plot with the PASS/FAIL badge of the server's verdict, the worst
// margin in the readout corner, a CSV file imported through the Measure chip, and "stop on fail" stopping the device's
// continuous run the way the Stop key does. The spec runs its own server; every test fails on a console error, a page
// error or an error banner.

const server = new OwnServer(18970);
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

/** Opens the sim and the page on it, with the Measure chip's Limit lines section open. */
async function openLimits(page: Page): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, address).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  await page.getByTestId("limit-lines").locator(".shexpand").click(); // the Limit lines section opens
  return device;
}

const badge = (page: Page) => page.getByTestId("limit-badge").first();
/** One limit line's section in the Measure chip. */
const sect = (page: Page, id: string) => page.getByTestId("limit-lines").locator(`.sect[data-limit="${id}"]`);

/** Sets one point field of a line and commits it with Enter. */
async function setPoint(page: Page, id: string, point: number, which: "x" | "y", text: string): Promise<void> {
  const input = page.getByLabel(`${id} point ${point} ${which}`);
  await input.fill(text);
  await input.press("Enter");
}

/** The number of series the first plot draws, for the drawn limit line. */
const seriesCount = (page: Page) => page.locator(".plot-canvas").first().getAttribute("data-series").then(Number);

/** The sweep number of the provenance line, which stops rising when the device's run stops. */
const sweepOf = async (page: Page): Promise<number> =>
  Number(/sweep (\d+)/.exec((await page.getByTestId("trace-provenance").first().textContent()) ?? "")?.[1] ?? 0);

test("an added line fails under the tone, passes above it, and is drawn on the plot", async ({ page }) => {
  await openLimits(page);
  const before = await seriesCount(page);
  await page.getByTestId("add-limit").click();
  await expect(sect(page, "L1")).toBeVisible();
  // The new line spans the window ten dB above the tone, inside the plot: everything is below it, so the badge says PASS once a frame carries it.
  await expect(badge(page)).toHaveText("PASS");
  await expect(badge(page)).toHaveAttribute("data-passed", "true");
  await expect.poll(() => seriesCount(page)).toBe(before + 1); // the line is drawn beside the trace
  await expect(page.getByTestId("limits-corner").first()).toContainText("Limits");
  // The tone (100 MHz, −40 dBm) sits above a −50 dBm line: FAIL, and the corner shows the margin.
  await sect(page, "L1").locator(".shexpand").click();
  await expect(page.getByLabel("L1 point 1 y")).toHaveValue(/^[-−]30(\.0*)?$/);
  await setPoint(page, "L1", 1, "y", "-50");
  await setPoint(page, "L1", 2, "y", "-50");
  await expect(badge(page)).toHaveText("FAIL");
  await expect(badge(page)).toHaveAttribute("data-passed", "false");
  const margin = page.getByTestId("limits-corner").first().locator(".num");
  await expect
    .poll(async () => Number.parseFloat(((await margin.textContent()) ?? "").replaceAll("−", "-")))
    .toBeLessThan(0);
  // Above the tone again: PASS, and the drawn line follows the edited points.
  await setPoint(page, "L1", 1, "y", "-30");
  await setPoint(page, "L1", 2, "y", "-30");
  await expect(badge(page)).toHaveText("PASS");
});

test("a CSV file imported through the chip becomes a drawn line with the server's verdict", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("import-limits").setInputFiles({
    name: "mask.csv",
    mimeType: "text/csv",
    buffer: Buffer.from("# unit=dBm interp=lin kind=upper\nx,y\n88000000,-60\n108000000,-60\n"),
  });
  await expect(sect(page, "L1")).toBeVisible();
  await expect(sect(page, "L1").locator(".st")).toContainText("Upper · T1 · dBm · 2 points");
  await expect(badge(page)).toHaveText("FAIL"); // the tone is above the −60 dBm line
  await expect(page.getByTestId("limits-corner").first()).toBeVisible();
});

test("stop on fail stops the continuous run when a frame fails", async ({ page }) => {
  await openLimits(page);
  const held = card(page, address);
  await expect(held.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
  await page.getByTestId("stop-on-fail").check();
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  await setPoint(page, "L1", 1, "y", "-50");
  await setPoint(page, "L1", 2, "y", "-50");
  await expect(badge(page)).toHaveText("FAIL");
  // The server stopped the run the way the Stop key does: the card's button says Run again, and the frames stop.
  await expect(held.getByRole("button", { name: "Run", exact: true })).toBeVisible();
  await page.waitForTimeout(600); // the frame in flight, if any, still arrives
  const frozen = await sweepOf(page);
  await page.waitForTimeout(1000);
  expect(await sweepOf(page)).toBe(frozen);
});

test("a limit point's x shows in SI units and reads back what was typed", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  const x = page.getByLabel("L1 point 1 x");
  await expect(x).not.toHaveValue(/^\d{6,}$/); // not raw Hz
  await setPoint(page, "L1", 1, "x", "95M");
  await expect(x).toHaveValue("95");
  await expect(x.locator("xpath=following-sibling::span[1]")).toHaveText("MHz");
});
