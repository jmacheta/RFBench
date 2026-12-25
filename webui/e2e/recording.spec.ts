import { expect, test } from "@playwright/test";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { writeSettings, OwnServer, ring, showRail, openGroup } from "./helpers";

// Recording the sim's IQ stream and playing it back, on a server of its own whose data directory is a temporary one.

const server = new OwnServer(19240);
let data = "";

test.beforeAll(async () => {
  data = mkdtempSync(join(tmpdir(), "rfbench-recording-"));
  await server.start({ XDG_DATA_HOME: data, LOCALAPPDATA: data });
});

test.afterAll(async () => {
  await server.stop();
  rmSync(data, { recursive: true, force: true });
});

test("records the sim's IQ stream, lists it, plays it back and deletes it", async ({ page }) => {
  const [sim] = await server.open("sim:analyzer");
  await writeSettings(server, sim, [["mode", "iq"]]);

  await page.goto(`${server.base}/#/device/${sim}`);
  await openGroup(page, "Record");
  const recording = ring(page).getByRole("group", { name: "IQ recording" });
  await recording.getByLabel("Recording limit", { exact: true }).fill("60");
  await recording.getByRole("button", { name: "Record" }).click();
  await expect(recording.getByRole("status")).toContainText("Recording");
  await expect(recording.getByRole("status")).not.toContainText(/Recording 0 B/);
  await recording.getByRole("button", { name: "Stop recording" }).click();
  await expect(recording.getByRole("status")).toContainText("stopped");
  // The message of the end opens what was recorded.
  await recording.getByRole("button", { name: /^Open the recording/ }).click();
  await expect(page).toHaveURL(/#\/device\/file%3A/);
  const played = (await server.rpc("devices.list")).devices.find((entry: { address: string }) => entry.address.startsWith("file:"));
  await server.rpc("device.close", { device: played.device, force: true });

  await page.goto(`${server.base}/#/`);
  const table = page.getByRole("table").filter({ hasText: "Recordings" });
  // The heading says it; the table's caption only names the table.
  await expect(page.getByRole("table", { name: "Recordings" })).toBeVisible();
  expect((await table.locator("caption").boundingBox())!.width).toBeLessThanOrEqual(1);
  const row = table.getByRole("row").filter({ hasText: "Simulated analyzer" });
  await expect(row).toContainText("MS/s");
  const discovered = page.getByRole("table").filter({ hasText: "Devices" }).first();
  await expect(discovered).toContainText("sim:analyzer");
  await expect(discovered).not.toContainText("file:");
  const file = await page.request.get(`${server.base}${await row.getByRole("link", { name: /^Download the data/ }).getAttribute("href")}`);
  expect(file.ok()).toBe(true);
  expect((await file.body()).length).toBeGreaterThan(8);

  await row.getByRole("button", { name: /^Open / }).click();
  await expect(page).toHaveURL(/#\/device\/file%3A/);
  await showRail(page);
  const playback = page.getByRole("region", { name: /^Device Recording / });
  await expect(playback).toBeVisible();
  // A playback is not recorded again: it would only copy the file.
  await expect(playback.getByRole("group", { name: "IQ recording" })).toHaveCount(0);
  // A name longer than the card (a recording from a device with a long serial) is read whole in the header.
  const whole = await playback.locator("h2").evaluate((heading) => {
    const name = heading.textContent;
    heading.textContent = "Recording 0009070602503135_20261224-000000_0009070602503135";
    const fits = heading.scrollWidth <= heading.clientWidth;
    heading.textContent = name;
    return fits;
  });
  expect(whole).toBe(true);

  const opened = (await server.rpc("devices.list")).devices.find((entry: { address: string }) => entry.address.startsWith("file:"));
  await server.rpc("device.close", { device: opened.device, force: true });
  await page.goto(`${server.base}/#/`);
  page.once("dialog", (dialog) => void dialog.accept());
  await row.getByRole("button", { name: /^Delete / }).click();
  await expect(page.getByRole("heading", { name: "Recordings" })).toHaveCount(0);
});

test("records both receivers, says so before and in the list, and plays one of them back", async ({ page }) => {
  const [sim] = await server.open("sim:analyzer?rx_channels=2");
  await writeSettings(server, sim, [["mode", "iq"]]);

  await page.goto(`${server.base}/#/device/${sim}`);
  await openGroup(page, "Record");
  const recording = ring(page).getByRole("group", { name: "IQ recording" });
  await expect(recording).toContainText("2 channels, 2 x 1 MS/s, 16 MB/s");
  await recording.getByLabel("Recording limit", { exact: true }).fill("0.2");
  await recording.getByRole("button", { name: "Record" }).click();
  await expect(recording.getByRole("status")).toContainText("the limit was reached");
  await server.rpc("device.close", { device: sim, force: true });

  await page.goto(`${server.base}/#/`);
  const table = page.getByRole("table", { name: "Recordings" });
  const row = table.getByRole("row").filter({ hasText: "Simulated analyzer" });
  await expect(table.getByRole("columnheader", { name: "Channels" })).toBeVisible();
  await expect(row.getByRole("cell").nth(2)).toHaveText("2");

  await row.getByRole("button", { name: /^Open / }).click();
  await expect(page).toHaveURL(/#\/device\/file%3A/);
  await openGroup(page, "Setup");
  await expect(ring(page).getByLabel("Receiver", { exact: true })).toHaveValue("both");
});
