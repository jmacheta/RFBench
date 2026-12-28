import { expect, test } from "@playwright/test";
import { readFileSync } from "node:fs";
import { card, openGroup, OwnServer, writeSettings } from "./helpers";

// The marker trend of a sim tone whose level and frequency the test moves, and of an S-parameter.

const server = new OwnServer(19300);

test.use({ baseURL: server.base, viewport: { width: 1280, height: 900 } });
test.beforeEach(() => server.start());
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

test("the trend follows the level and the frequency of the markers and is exported", async ({ page }) => {
  const [device] = await server.open("sim:analyzer?speed=10");
  await page.goto(`/#/device/${device}`);
  await page.getByLabel("View of tile 1").selectOption("spectrum|trend");
  const tile = page.getByRole("region", { name: "Tile 1", exact: true });
  await expect(tile.getByText("No markers")).toBeVisible();
  await openGroup(page, "Markers", card(page, "sim:analyzer?speed=10"));
  await page.getByRole("button", { name: "Add marker" }).click();
  const plot = tile.locator(".plot-canvas");
  const facts = tile.getByTestId("trend-facts");
  await expect(plot).toHaveAttribute("data-y-unit", "dBm");
  await expect(plot).toHaveAttribute("data-x-max", "10");
  await expect(facts).toContainText(/M1−(39|40)\.\d dBm, drift [+−]?0\.\d\d dB, spread 0\.\d\d dB/);
  await writeSettings(server, device, [["tone.level", -30]]);
  await expect(facts).toContainText(/drift \+(9|10)\.\d\d dB/);
  await tile.getByLabel("Trend of").selectOption("x");
  await writeSettings(server, device, [["tone.frequency", 100.5e6]]);
  await expect(facts).toContainText(/drift \+\d+(\.\d+)? kHz/);
  await tile.getByLabel("Trend of").selectOption("measurement");
  await expect(tile.getByText("No measurement")).toBeVisible();
  await tile.getByRole("button", { name: "Export", exact: false }).first().click();
  const download = page.waitForEvent("download");
  await page.getByRole("button", { name: /^Export CSV of tile 1/ }).click();
  const lines = readFileSync(await (await download).path(), "utf8").trim().split("\n").filter((line) => !line.startsWith("#"));
  expect(lines[0]).toBe("time,elapsed_s,M1_level_dBm,M1_x_Hz");
  expect(lines[1]).toMatch(/^20\d\d-.*Z,0,-(39|40)(\.\d+)?,\d+/);

  // The samples outlast another view; Restart forgets them.
  await tile.getByLabel("Trend of").selectOption("level");
  await page.getByLabel("View of tile 1").selectOption("spectrum|trace");
  await page.getByLabel("View of tile 1").selectOption("spectrum|trend");
  await expect(facts).toContainText(/drift \+(9|10)\.\d\d dB/);
  await tile.getByRole("button", { name: "Restart" }).click();
  await expect(facts).toContainText(/drift [+−]?0\.\d\d dB/);
});

test("a marker of a network analyzer is followed on the tile's S-parameter, in phase too", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=10");
  await page.goto(`/#/device/${device}`);
  await openGroup(page, "Markers", card(page, "sim:vna?speed=10"));
  await page.getByRole("button", { name: "Add marker" }).click();
  await page.getByLabel("View of tile 1").selectOption({ label: "Marker trend" });
  const tile = page.getByRole("region", { name: "Tile 1", exact: true });
  await expect(tile.getByTestId("trend-facts")).toContainText(/M1−\d+\.\d+ dB, drift/);
  await tile.getByLabel("Trend of").selectOption("phase");
  await expect(tile.locator(".plot-canvas")).toHaveAttribute("data-y-unit", "°");
});
