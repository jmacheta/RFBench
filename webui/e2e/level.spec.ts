import { expect, test as base, type Page } from "@playwright/test";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { card, openGroup, OwnServer, writeSettings } from "./helpers";

// Two sim analyzers joined by the simulated cable; the server's files go to a directory of the test.

const server = new OwnServer(18090);
let data = "";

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
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1280, height: 800 } });
test.setTimeout(150_000);
test.beforeEach(async () => {
  data = mkdtempSync(join(tmpdir(), "rfbench-level-"));
  await server.start({ XDG_DATA_HOME: data });
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
  rmSync(data, { recursive: true, force: true });
});

const dialog = (page: Page) => page.getByRole("dialog", { name: /^Level calibration of/ });

async function openReceiver(page: Page) {
  const [sdr, generator] = await server.open("sim:analyzer?cable=1", "sim:analyzer?speed=20");
  await writeSettings(server, sdr, [["mode", "iq"]]);
  await writeSettings(server, sdr, [["iq.center", 3e8]]);
  await page.goto(`/#/device/${sdr}`);
  await openGroup(page, "Amplitude");
  const receiver = card(page, "sim:analyzer?cable=1");
  return { receiver, generator };
}

test("a run with a generator measures, saves and calibrates the levels; the stored calibration is managed", async ({ page }) => {
  const { receiver, generator } = await openReceiver(page);
  await expect(receiver.getByText("Level: dBFS, not calibrated")).toBeVisible();
  await receiver.getByRole("button", { name: "Calibrate…" }).click();
  const box = dialog(page);
  await expect(box.getByText("None yet.")).toBeVisible();

  await box.getByRole("radio", { name: /sim/i }).check();
  await box.getByRole("button", { name: "Next" }).click();
  await expect(box.getByRole("heading", { name: "Step 2 of 4: Connection" })).toBeFocused();
  await expect(box.getByRole("button", { name: "Start", exact: true })).toBeDisabled();
  await box.getByLabel("Loss (dB)").fill("20");
  await box.getByLabel("Generator level (dBm)").fill("5");
  await expect(box.getByTestId("level-input")).toHaveText("−15 dBm; limit −20 dBm");
  await box.getByRole("button", { name: "Start", exact: true }).click();
  await expect(box.getByRole("alert")).toHaveText(/above the -20 dBm the input may see/);
  await box.getByLabel("Generator level (dBm)").fill("-15");
  await expect(box.getByTestId("level-input")).toHaveText("−35 dBm; limit −20 dBm");
  await box.getByLabel("Start", { exact: true }).fill("10M");
  await box.getByLabel("Stop").fill("1G");
  await box.getByRole("button", { name: "Check the connection" }).click();
  await expect(box.getByText("Tone detected")).toBeVisible();
  await box.getByRole("button", { name: "Start", exact: true }).click();
  await expect(box.getByRole("progressbar", { name: "Calibration progress" })).toBeVisible();
  await expect(box.getByRole("img", { name: /^Correction over frequency/ })).toBeVisible();
  await expect(box.getByRole("status").filter({ hasText: "Saved and in use" })).toContainText("10 MHz – 1 GHz", { timeout: 120_000 });
  await box.getByLabel("Name").fill("cable");
  await box.getByRole("button", { name: "Save" }).click();
  await expect(box).toBeHidden();

  await expect(receiver.getByText("Level: dBm, calibration cable (10 MHz – 1 GHz)")).toBeVisible();
  const tile = page.getByRole("region", { name: "Tile 1", exact: true });
  await expect(tile.getByText("calibrated", { exact: true })).toBeVisible();
  await writeSettings(server, (await server.rpc("devices.list")).devices[0].device, [["iq.center", 2e9]]);
  await expect(receiver.getByText(/^Level: dBFS: .* is above the calibrated range/)).toBeVisible();
  await expect(tile.getByText("dBFS: outside calibration")).toBeVisible();
  expect((await server.rpc("device.read", { device: generator, ids: ["mode"], refresh: true })).values.mode).toBe("analyzer");

  await receiver.getByRole("button", { name: "Calibrate…" }).click();
  const stored = box.getByRole("list", { name: "Stored calibrations" });
  await expect(stored.getByRole("listitem")).toContainText(["cable (in use)"]);
  const download = page.waitForEvent("download");
  await stored.getByRole("button", { name: "Export cable" }).click();
  expect((await download).suggestedFilename()).toBe("level-cable.json");
  await stored.getByRole("button", { name: "Rename cable" }).click();
  await stored.getByLabel("New name of cable").fill("roof");
  await stored.getByRole("button", { name: "Apply" }).click();
  await expect(stored.getByRole("listitem")).toContainText(["roof (in use)"]);
  await box.getByRole("button", { name: "Do not use any" }).click();
  await expect(receiver.getByText("Level: dBFS, not calibrated")).toBeVisible();
  await stored.getByRole("button", { name: "Use roof" }).click();
  await expect(receiver.getByText(/^Level: (dBm|dBFS:)/)).toBeVisible();
  await stored.getByRole("button", { name: "Delete roof" }).click();
  await stored.getByRole("button", { name: "Delete", exact: true }).click();
  await expect(box.getByText("None yet.")).toBeVisible();

  await box.getByRole("radio", { name: /^A file/ }).check();
  await box.getByLabel("Calibration file").setInputFiles({ name: "table.csv", mimeType: "text/csv", buffer: Buffer.from("Hz,dB\n1e7,-20\n4e9,0\n") });
  await expect(stored.getByRole("listitem")).toContainText(["table (in use)"]);
});

test("a generator set by hand is asked for, and a run can be cancelled from the keyboard", async ({ page }) => {
  const { receiver, generator } = await openReceiver(page);
  await writeSettings(server, generator, [["mode", "generator"]]);
  await receiver.getByRole("button", { name: "Calibrate…" }).press("Enter");
  const box = dialog(page);
  await box.getByRole("radio", { name: "A generator set by hand" }).press("Space");
  await box.getByRole("button", { name: "Next" }).press("Enter");
  await box.getByLabel("Loss (dB)").fill("20");
  await box.getByLabel("Start", { exact: true }).fill("10M");
  await box.getByLabel("Stop").fill("1G");
  await box.getByRole("button", { name: "Start", exact: true }).press("Enter");
  const asked = box.getByRole("alert").filter({ hasText: "Set the generator to" });
  await expect(asked).toContainText("100 MHz");
  await expect(asked).toContainText("output off");
  // A level that cannot be read is not replaced by the asked one.
  await asked.getByRole("textbox").fill("-28 dBn");
  await asked.getByRole("button", { name: "Continue" }).press("Enter");
  await expect(box.getByRole("alert").filter({ hasText: "Level: unknown unit" })).toBeVisible();
  await expect(asked).toContainText("output off");
  await asked.getByRole("textbox").fill("");
  await asked.getByRole("button", { name: "Continue" }).press("Enter");
  await expect(asked).toContainText("output on");
  // A folded card forgets nothing the running calibration needs.
  await page.keyboard.press("Escape");
  await receiver.getByRole("button", { name: /^Collapse/ }).click();
  await receiver.getByRole("button", { name: /^Expand/ }).click();
  await receiver.getByRole("button", { name: "Calibrate…" }).press("Enter");
  await box.getByRole("button", { name: "Cancel" }).press("Enter");
  await expect(box.getByRole("alert")).toHaveText("Cancelled, nothing saved.");
  await expect(box.getByText("Switch the output of your generator off.")).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(box).toBeHidden();
  await expect(receiver.getByText("Level: dBFS, not calibrated")).toBeVisible();
});
