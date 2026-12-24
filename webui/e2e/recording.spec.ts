import { expect, test } from "@playwright/test";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { controlWrite, OwnServer, ring, showRail } from "./helpers";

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
  await controlWrite(server, sim, [["mode", "iq"]]);

  await page.goto(`${server.base}/#/device/${sim}`);
  await showRail(page);
  await ring(page).getByRole("button", { name: "Take control" }).click();
  const recording = ring(page).getByRole("group", { name: "IQ recording" });
  await recording.getByLabel("Recording limit", { exact: true }).fill("60");
  await recording.getByRole("button", { name: "Record" }).click();
  await expect(recording.getByRole("status")).toContainText("Recording");
  await expect(recording.getByRole("status")).not.toContainText(/Recording 0 B/);
  await recording.getByRole("button", { name: "Stop recording" }).click();
  await expect(recording.getByRole("status")).toContainText("stopped");

  await page.goto(`${server.base}/#/`);
  const table = page.getByRole("table").filter({ hasText: "Recordings" });
  const row = table.getByRole("row").filter({ hasText: "Simulated analyzer" });
  await expect(row).toContainText("MS/s");
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  await expect(discovered).toContainText("sim:analyzer");
  await expect(discovered).not.toContainText("file:");
  const file = await page.request.get(`${server.base}${await row.getByRole("link", { name: /^Download the data/ }).getAttribute("href")}`);
  expect(file.ok()).toBe(true);
  expect((await file.body()).length).toBeGreaterThan(8);

  await row.getByRole("button", { name: /^Open / }).click();
  await expect(page).toHaveURL(/#\/device\/file_/);
  await showRail(page);
  await expect(page.getByRole("region", { name: /^Device Recording / })).toBeVisible();

  const opened = (await server.rpc("devices.list")).devices.find((entry: { address: string }) => entry.address.startsWith("file:"));
  await server.rpc("device.close", { device: opened.device });
  await page.goto(`${server.base}/#/`);
  page.once("dialog", (dialog) => void dialog.accept());
  await row.getByRole("button", { name: /^Delete / }).click();
  await expect(page.getByText("No recording.")).toBeVisible();
});
