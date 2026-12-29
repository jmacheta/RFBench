import { expect, test } from "@playwright/test";
import { card, openGroup, OwnServer } from "./helpers";

// The simulated receiver: its readings, a scan of ranges, its peaks and their final measurement.

const server = new OwnServer(19340);
const address = "sim:receiver?speed=10";

test.use({ baseURL: server.base, viewport: { width: 1600, height: 1000 } });
test.beforeEach(() => server.start());
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

test("a receiver reads levels, scans its ranges and measures the peaks", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  const receiver = card(page, address);
  const plot = page.getByRole("region", { name: "Tile 1", exact: true }).locator(".plot-canvas");
  const levels = page.getByRole("region", { name: "Tile 2", exact: true }).getByTestId("levels");

  await expect(levels.locator(".tuned")).toHaveText("1 MHz");
  await expect(levels.getByLabel("Quasi-peak")).toHaveText(/^\d+\.\d+ dBµV$/);
  await openGroup(page, "Receiver", receiver);
  await receiver.getByLabel("Frequency", { exact: true }).fill("25 MHz");
  await receiver.getByLabel("Frequency", { exact: true }).press("Enter");
  await expect(levels.locator(".tuned")).toHaveText("25 MHz");
  await receiver.getByLabel("Detector 2").selectOption({ label: "Off" });
  await expect(levels.locator(".level")).toHaveCount(2);
  await receiver.getByLabel("Detector 2").selectOption({ label: "CISPR RMS" });
  await expect(levels.getByLabel("CISPR RMS")).toBeVisible();

  await receiver.getByRole("button", { name: "Single" }).click();
  await expect(plot).toHaveAttribute("data-log-x", "window");
  await expect(plot).toHaveAttribute("data-x-max", "1");
  await openGroup(page, "Peaks", receiver);
  await expect(page.getByTestId("no-data")).toHaveCount(0);
  await expect(levels.getByLabel("Peak", { exact: true })).toBeVisible();
  await expect.poll(async () => {
    await receiver.getByRole("button", { name: "Search peaks" }).click();
    return ((await plot.getAttribute("data-points")) ?? "").split(",").length;
  }).toBe(20);
  await receiver.getByRole("button", { name: "Final measurement" }).click();
  await expect(plot).toHaveAttribute("data-points", /final/, { timeout: 15_000 });
  await expect(receiver.getByRole("table", { name: "Final results" })).toContainText("Quasi-peak");
  //SHOT receiver
});

test("the ranges take their options from lists and the axis can be linear", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  const receiver = card(page, address);
  await openGroup(page, "Sweep", receiver);
  const preamp = receiver.getByLabel("Ranges row 2 Preamp");
  await preamp.selectOption({ label: "On" });
  await expect(preamp).toHaveValue("on");
  await receiver.getByLabel("Ranges row 1 RBW").fill("8 kHz");
  await receiver.getByLabel("Ranges row 1 RBW").press("Enter");
  await expect(receiver.getByLabel("Ranges row 1 RBW")).toHaveValue("9 kHz");
  await receiver.getByRole("button", { name: "Single" }).click();
  const plot = page.getByRole("region", { name: "Tile 1", exact: true }).locator(".plot-canvas");
  await expect(plot).toHaveAttribute("data-log-x", "window");
  await page.getByRole("button", { name: "More for tile 1" }).click();
  await page.getByRole("button", { name: "Linear frequency axis" }).click();
  await expect(plot).toHaveAttribute("data-log-x", "");
  //SHOT receiver-linear
});

test("the plot's menu tunes the receiver and adds a peak; the levels have a trend", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  const plot = page.getByRole("region", { name: "Tile 1", exact: true }).locator(".plot-canvas");
  await card(page, address).getByRole("button", { name: "Single" }).click();
  await expect(plot).toHaveAttribute("data-log-x", "window");
  await plot.click({ button: "right", position: { x: 400, y: 200 } });
  await page.getByRole("menuitem", { name: "Tune receiver here" }).click();
  await expect(page.getByTestId("levels").locator(".tuned")).not.toHaveText("1 MHz");
  await plot.click({ button: "right", position: { x: 400, y: 200 } });
  await page.getByRole("menuitem", { name: "Add to peak list" }).click();
  await expect(plot).toHaveAttribute("data-points", "peak");
  const receiver = card(page, address);
  await openGroup(page, "Peaks", receiver);
  await receiver.getByRole("button", { name: "Delete Peak list row 1" }).click();
  await expect(receiver.getByRole("button", { name: "Delete Peak list row 1" })).toHaveCount(0);
  await receiver.getByRole("button", { name: "Add Peak list row" }).click();
  await expect(receiver.getByLabel("Peak list row 1 Frequency")).toBeVisible();
  await expect(receiver.getByLabel("Peak list row 1 Frequency")).not.toHaveValue("9 kHz");
  await page.getByLabel("View of tile 2").selectOption({ label: "Level trend · Receiver" });
  await expect(page.getByTestId("trend-facts")).toContainText(/Peak.*drift/);
  //SHOT receiver-trend
});
