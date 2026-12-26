import { expect, test } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

const server = new OwnServer();

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

test("Auto set finds the strongest signal, marks it and keeps the added trace", async ({ page }) => {
  const [device] = await server.open("sim:analyzer");
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  const own = card(page, "sim:analyzer");
  await own.getByRole("button", { name: "Traces", exact: true }).click();
  await own.getByRole("button", { name: "Add trace" }).click();
  await own.getByRole("button", { name: "Markers", exact: true }).click();
  await own.getByRole("button", { name: "Add marker" }).click();
  await own.getByRole("button", { name: "Add marker" }).click();
  const marks = page.getByTestId("readout-corner").locator("[data-marker]");
  await expect(marks).toHaveCount(2);

  await own.getByRole("button", { name: "Auto set" }).click();
  const status = own.getByRole("status", { name: "Operation status" });
  await expect(status).toContainText(/Auto set: .*Hz, .* dBm/, { timeout: 15_000 });
  const { result } = await page.evaluate(() => ({ result: document.querySelector(".operation-result")?.textContent ?? "" }));
  const found = Number(/([\d.]+) MHz/.exec(result)?.[1]);
  const plot = page.locator(".plot-canvas").first();
  await expect.poll(async () => Number(await plot.getAttribute("data-x-min"))).toBeGreaterThan(found - 10);
  expect(Number(await plot.getAttribute("data-x-min"))).toBeLessThan(found);
  expect(Number(await plot.getAttribute("data-x-max"))).toBeGreaterThan(found);
  await expect(marks).toHaveCount(1);
  await expect(own.locator(".sect[data-trace]")).toHaveCount(2);
});

test("Auto set of a network analyzer keeps its sweep and drops the markers", async ({ page }) => {
  const [device] = await server.open("sim:vna");
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  const own = card(page, "sim:vna");
  await server.rpc("device.write", { device, changes: [["sweep.start", 200e6]] });
  await own.getByRole("button", { name: "Markers", exact: true }).click();
  await own.getByRole("button", { name: "Add marker" }).click();
  await expect(page.getByTestId("readout-corner").first().locator("[data-marker]").first()).toBeVisible();
  await own.getByRole("button", { name: "Auto set" }).click();
  await expect(page.getByTestId("readout-corner")).toHaveCount(0);
  expect((await server.rpc("device.read", { device, ids: [], refresh: true })).values["sweep.start"]).toBe(200e6);
});
