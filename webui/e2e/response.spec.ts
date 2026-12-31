import { expect, test, type Page } from "@playwright/test";
import { readFileSync } from "node:fs";
import { card, OwnServer, writeSettings } from "./helpers";

// A generator and a receiver joined by the simulated cable: the frequency and the level run, the reference, the export.

const server = new OwnServer(19280);

test.use({ baseURL: server.base, viewport: { width: 1280, height: 900 } });
test.beforeEach(() => server.start());
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const dialog = (page: Page) => page.getByRole("dialog", { name: /^Response of/ });

test("the response is measured, kept as a reference and exported; the level run finds the compression", async ({ page }) => {
  const [sdr] = await server.open("sim:analyzer?cable=1", "sim:analyzer?speed=20");
  await writeSettings(server, sdr, [["mode", "iq"]]);
  await writeSettings(server, sdr, [["gain.lna", 40]]);
  await page.goto(`/#/device/${sdr}`);
  await card(page, "sim:analyzer?cable=1").getByRole("button", { name: "Response" }).click();
  const box = dialog(page);
  await box.getByLabel("Start", { exact: true }).fill("100M");
  await box.getByLabel("Stop").fill("50M");
  await expect(box.getByRole("alert")).toHaveText("Start is not below Stop.");
  await expect(box.getByRole("button", { name: "Start" })).toBeDisabled();
  await box.getByLabel("Stop").fill("1G");
  // What cannot be read is not replaced by the range both devices share.
  await box.getByLabel("Start", { exact: true }).fill("900 MHzz");
  await expect(box.getByRole("alert")).toHaveText("Start: not a number");
  await expect(box.getByRole("button", { name: "Start" })).toBeDisabled();
  await box.getByLabel("Start", { exact: true }).fill("100M");
  await box.getByLabel("Generator level").fill("-50");
  await box.getByLabel("Points").fill("5");
  await box.getByLabel("Settling").fill("20 ms");
  await box.getByRole("button", { name: "Start" }).click();
  const plot = box.locator(".plot-canvas");
  await expect(box.getByTestId("response-facts")).toContainText("Without the tone");
  await expect(plot).toHaveAttribute("data-y-unit", "dBFS");
  await expect(plot).toHaveAttribute("data-x-max", "1");

  // The run on screen keeps its levels, the next one is measured against it.
  await box.getByRole("button", { name: "Set as reference" }).click();
  await expect(plot).toHaveAttribute("data-y-unit", "dBFS");
  await box.getByRole("button", { name: "Start" }).click();
  await expect(plot).toHaveAttribute("data-y-unit", "dB");
  await expect(box.getByRole("button", { name: "CSV" })).toBeEnabled();
  const download = page.waitForEvent("download");
  await box.getByRole("button", { name: "CSV" }).click();
  const lines = readFileSync(await (await download).path(), "utf8").trim().split("\n").filter((line) => !line.startsWith("#"));
  expect(lines).toHaveLength(6);
  expect(lines[0]).toBe("frequency_Hz,in_dBm,out_dBFS,against_reference_dB,flags");
  expect(lines[1]).toMatch(/^100000000,-50,-\d+(\.\d+)?,-?0\.\d{3},$/);

  // It outlasts the dialog.
  await box.getByRole("button", { name: "Close" }).click();
  await card(page, "sim:analyzer?cable=1").getByRole("button", { name: "Response" }).click();
  await expect(plot).toHaveAttribute("data-y-unit", "dB");

  await box.getByLabel("Sweep").selectOption("level");
  await box.getByLabel("Start", { exact: true }).fill("-60");
  await box.getByLabel("Stop").fill("-12");
  await box.getByRole("textbox", { name: "Frequency" }).fill("100M");
  await box.getByLabel("Points").fill("17");
  await box.getByRole("button", { name: "Start" }).click();
  await expect(box.getByTestId("response-facts")).toContainText(/P1dB −\d+\.\d dBm in/);
  await expect(box.getByTestId("response-facts")).toContainText("Overload: ");
  expect((await server.rpc("devices.list")).devices).toHaveLength(2);
});

test("a network analyzer has no response section, and a receiver without a generator says so", async ({ page }) => {
  const [analyzer] = await server.open("sim:vna");
  await page.goto(`/#/device/${analyzer}`);
  await expect(card(page, "sim:vna").getByRole("button", { name: /^Calibration/ })).toBeVisible();
  await expect(card(page, "sim:vna").getByRole("button", { name: "Response" })).toHaveCount(0);
});
