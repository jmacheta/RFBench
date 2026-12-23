import { expect, test, type Page } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";
import { discover_interval_ms } from "../src/lib/discovery";

// A server that goes away under a page: the banner, the frozen screen that still exports, and Reconnect. The spec stops
// and restarts a server of its own.

const server = new OwnServer(18900);
let running = false;

const lost = "Connection to the server lost. The screen shows the last received data.";

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);
test.beforeEach(async () => {
  await server.start();
  running = true;
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await stop();
});

async function stop(): Promise<void> {
  if (running) {
    running = false;
    await server.stop();
  }
}

/** Whether an element lies under an inert one. */
const frozen = (page: Page, selector: string): Promise<boolean> =>
  page.locator(selector).first().evaluate((element) => element.closest("[inert]") !== null);

test("a server that stops under a sweep: the banner, nothing looks live or takes input, the last data exports", async ({ page }) => {
  const [id] = await server.open("sim:analyzer");
  await page.goto(`/#/device/${id}`);
  const plot = page.locator(".plot-canvas").first();
  await expect(plot).toHaveAttribute("data-series", "1");
  await showRail(page);
  const scope = card(page, "sim:analyzer");
  await scope.getByRole("button", { name: "Take control" }).click();
  await expect(page.locator("section.tile .in-control")).toBeVisible();
  await expect(scope.getByRole("button", { name: "Stop", exact: true })).toBeEnabled();
  await expect(page.getByRole("alert")).toHaveCount(0);

  await stop();
  await expect(page.getByRole("alert")).toContainText(lost);
  await expect(page.locator(".in-control")).toHaveCount(0);
  await expect(scope.locator(".run-stop")).toBeDisabled();
  for (const selector of [".rail", ".plot-canvas", ".tabs", '[aria-label="Close tile 1"]', "section.tile select"]) {
    expect(await frozen(page, selector), selector).toBe(true);
  }
  // Maximize would remount the tile and drop its data.
  await page.keyboard.press("Alt+m");
  await expect(plot).toHaveAttribute("data-series", "1");
  expect(await frozen(page, ".plot-canvas")).toBe(true);
  // The rail closes, and the last data still leaves the page.
  await page.keyboard.press("Escape");
  for (const name of [/Export CSV/, /Save PNG/]) {
    const [download] = await Promise.all([page.waitForEvent("download"), page.getByRole("button", { name }).click()]);
    expect(download.suggestedFilename()).toMatch(/_spectrum_/);
  }
});

test("a server that stops under the devices page: the banner, no more discovery; Reconnect gives a live page", async ({ page }) => {
  await page.goto("/");
  const open = page.getByRole("button", { name: "Open sim:analyzer" });
  await expect(open).toBeVisible();

  await stop();
  await expect(page.getByRole("alert")).toContainText(lost);
  // One alert only, past the discovery interval: a discovery that went on would add its error.
  await page.waitForTimeout(discover_interval_ms + 500);
  await expect(page.getByRole("alert")).toHaveCount(1);
  await expect(page.getByText("Discovering…")).toHaveCount(0);
  await expect(page.getByText(/^every /)).toHaveCount(0);
  expect(await frozen(page, '[aria-label="Open sim:analyzer"]')).toBe(true);

  await server.start();
  running = true;
  await page.getByRole("button", { name: "Reconnect" }).click();
  await expect(page.getByRole("alert")).toHaveCount(0);
  await open.click();
  await expect(page.locator(".plot-canvas").first()).toHaveAttribute("data-series", "1");
});
