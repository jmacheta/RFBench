import { expect, test } from "@playwright/test";
import { card, OwnServer, showRail } from "./helpers";

const server = new OwnServer();
const address = "sim:analyzer";

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const read = async (device: string, id: string): Promise<unknown> => (await server.rpc("device.read", { device, ids: [], refresh: true })).values[id];

test("Preset sets the start settings and drops markers, traces, memories and the zoom", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  const own = card(page, address);
  await server.rpc("device.write", { device, changes: [["sweep.start", 95e6], ["ref_level", 0]] });
  const plot = page.locator(".plot-canvas").first();
  await expect(plot).toHaveAttribute("data-x-min", "95");
  await own.getByRole("button", { name: "Markers", exact: true }).click();
  await own.getByRole("button", { name: "Add marker" }).click();
  await own.getByRole("button", { name: "Traces", exact: true }).click();
  await own.getByRole("button", { name: "Add trace" }).click();
  await expect(own.locator(".sect[data-trace]")).toHaveCount(2);
  await expect(page.getByTestId("readout-corner").locator("[data-marker]")).toHaveCount(1);

  const box = (await plot.boundingBox())!;
  await page.mouse.move(box.x + box.width * 0.2, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.4, box.y + box.height / 2, { steps: 5 });
  await page.mouse.up();
  await expect(plot).not.toHaveAttribute("data-x-min", "95");

  await showRail(page);
  await own.getByRole("button", { name: "Preset" }).click();
  await expect(own.getByRole("status", { name: "Operation status" })).toContainText("Preset: done");
  await expect(plot).toHaveAttribute("data-x-min", "88");
  await expect(plot).toHaveAttribute("data-x-max", "108");
  await expect(plot).toHaveAttribute("data-y-max", "-20");
  await expect(own.locator(".sect[data-trace]")).toHaveCount(1);
  await expect(page.getByTestId("readout-corner")).toHaveCount(0);
  expect(await read(device, "ref_level")).toBe(-20);
});

test("Preset asks first while an output is on", async ({ page }) => {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  await server.rpc("device.write", { device, changes: [["mode", "generator"]] });
  await server.rpc("device.write", { device, changes: [["generator.output", true]] });
  await showRail(page);
  const own = card(page, address);
  await expect(own.getByText("output on", { exact: true })).toBeVisible();
  page.once("dialog", (dialog) => void dialog.dismiss());
  await own.getByRole("button", { name: "Preset" }).click();
  expect(await read(device, "generator.output")).toBe(true);
  page.once("dialog", (dialog) => void dialog.accept());
  await own.getByRole("button", { name: "Preset" }).click();
  await expect.poll(() => read(device, "generator.output")).toBe(false);
});
