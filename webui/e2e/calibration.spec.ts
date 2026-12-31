import { expect, test as base, type Page } from "@playwright/test";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { card, openGroup, OwnServer, showRail, writeSettings } from "./helpers";

// Its saved calibrations go to a directory of the test.

const server = new OwnServer(18600);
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
test.beforeEach(async () => {
  data = mkdtempSync(join(tmpdir(), "rfbench-cal-"));
  process.env.XDG_DATA_HOME = data;
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
  rmSync(data, { recursive: true, force: true });
  delete process.env.XDG_DATA_HOME;
});

const dialog = (page: Page) => page.getByRole("dialog", { name: /^Calibration of/ });

/** From the VNA's chip. */
async function openDialog(page: Page, vna = "sim:vna?ecal=12&speed=20", module: string | null = "sim:ecal") {
  const [id] = await server.open(vna, ...(module === null ? [] : [module]));
  // Both transmitting ports: a two-port calibration does not apply to a forward-only sweep.
  await writeSettings(server, id, [["s_parameters.select", "full"]]);
  await page.goto(`/#/device/${id}`);
  await showRail(page);
  const vnaCard = card(page, vna);
  const chip = vnaCard.getByRole("button", { name: /^Calibration:/ }).locator(".summary");
  await chip.click();
  await expect(dialog(page)).toBeVisible();
  return { vnaCard, chip };
}

test("a run detects the ports, calibrates, and the chip says so until the sweep leaves the span", async ({ page }) => {
  const { vnaCard, chip } = await openDialog(page);
  await expect(chip).toHaveText("no calibration");
  await expect(dialog(page).getByTestId("cal-temperature")).toHaveText("Stable");
  await expect(dialog(page).getByTestId("cal-sweep")).toContainText("1.5 GHz – 3.5 GHz, 501 points");
  // The arrows write the minus of the UI, and the field reads it.
  const stimulus = dialog(page).getByLabel("Stimulus (dBm)");
  await stimulus.fill("-10");
  await stimulus.press("ArrowUp");
  await expect(stimulus).toHaveValue("−9");
  await expect(dialog(page).getByRole("button", { name: "Start" })).toBeEnabled();
  await stimulus.fill("");
  await dialog(page).getByRole("button", { name: "Start" }).click();
  await expect(dialog(page).getByText("Calibration done.")).toBeVisible();
  await expect(dialog(page).getByRole("listitem")).toHaveText(["VNA port 1: module port 1", "VNA port 2: module port 2"]);
  await expect(dialog(page).locator(".current")).toHaveText("SOLT 1,2 · 1.5 GHz–3.5 GHz");
  await page.keyboard.press("Escape");
  await expect(dialog(page)).toBeHidden();
  await expect(page.locator(".rail")).toBeVisible(); // Escape closed the dialog only
  await expect(chip).toHaveText("SOLT 1,2");
  await expect(vnaCard.getByRole("button", { name: /^Calibration:/ })).toHaveAttribute("title", "SOLT 1,2 · 1.5 GHz–3.5 GHz");
  await openGroup(page, "Frequency", vnaCard);
  const stop = vnaCard.getByLabel("Stop", { exact: true });
  await stop.fill("5G");
  await stop.press("Enter");
  await expect(chip).toHaveText("uncalibrated");
});

test("save downloads the file, clear drops the calibration, and both loads bring it back", async ({ page }) => {
  const { chip } = await openDialog(page);
  await dialog(page).getByRole("button", { name: "Start" }).click();
  await expect(dialog(page).getByText("Calibration done.")).toBeVisible();
  const [download] = await Promise.all([page.waitForEvent("download"), dialog(page).getByRole("button", { name: "Save", exact: true }).click()]);
  expect(download.suggestedFilename()).toBe("calibration-sim-vna-1.json");
  const file = readFileSync(await download.path(), "utf8");
  expect(JSON.parse(file).format).toBe("rfbench-vna-calibration");
  const current = dialog(page).locator(".current");
  const clear = dialog(page).getByRole("button", { name: "Clear" });
  await clear.click();
  await expect(current).toHaveText("No calibration.");
  await dialog(page).getByRole("button", { name: "Load saved copy" }).click();
  await expect(current).toContainText("SOLT 1,2");
  await clear.click();
  await expect(current).toHaveText("No calibration.");
  const chooser = dialog(page).getByLabel("Calibration file");
  await chooser.setInputFiles({ name: "c.json", mimeType: "application/json", buffer: Buffer.from(file) });
  await expect(current).toContainText("SOLT 1,2");
  await clear.click();
  await chooser.setInputFiles({ name: "c.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify({ ...JSON.parse(file), vna_serial: "other-1" })) });
  await expect(dialog(page).getByRole("alert")).toContainText("belongs to the VNA other-1");
  await expect(current).toHaveText("No calibration.");
  await dialog(page).getByRole("button", { name: "Load anyway" }).click();
  await expect(current).toContainText("SOLT 1,2");
  await expect(dialog(page).getByRole("alert")).toHaveCount(0);
  await dialog(page).getByRole("button", { name: "Close" }).click();
  await expect(chip).toHaveText("SOLT 1,2");
});

test("closing keeps the run going, reopening shows it, and Abort ends it", async ({ page }) => {
  const { vnaCard, chip } = await openDialog(page, "sim:vna?ecal=12&speed=0.2");
  await dialog(page).getByRole("button", { name: "Start" }).click();
  await expect(dialog(page).getByText(/measuring|reading/)).toBeVisible();
  await dialog(page).getByRole("button", { name: "Close" }).click();
  await expect(chip).toHaveText("calibrating…");
  await expect(vnaCard.getByRole("status", { name: "Operation status" })).toContainText("Calibration");
  await chip.click();
  await expect(dialog(page).getByRole("progressbar")).toBeVisible();
  await expect(dialog(page).getByLabel("VNA port 1")).toBeDisabled();
  await dialog(page).getByRole("button", { name: "Abort" }).click();
  await expect(dialog(page).getByRole("alert")).toHaveText("Aborted. The previous calibration stays.");
  await expect(dialog(page).getByRole("button", { name: "Start" })).toBeEnabled();
  await page.keyboard.press("Escape");
  await expect(chip).toHaveText("no calibration");
});

test("a port assigned twice, nothing assigned and a server problem show in the dialog", async ({ page }) => {
  await openDialog(page, "sim:vna?speed=20"); // nothing cabled to the module
  const start = dialog(page).getByRole("button", { name: "Start" });
  const first = dialog(page).getByLabel("VNA port 1");
  const second = dialog(page).getByLabel("VNA port 2");
  await expect(start).toBeEnabled();
  await first.selectOption("2");
  await second.selectOption("2");
  await expect(dialog(page).getByRole("alert")).toHaveText("Module port 2 is assigned to more than one VNA port.");
  await expect(start).toBeDisabled();
  await first.selectOption("unused");
  await second.selectOption("unused");
  await expect(dialog(page).getByRole("alert")).toContainText("every port is unused");
  await first.selectOption("auto");
  await second.selectOption("auto");
  await start.click();
  await expect(dialog(page).getByRole("alert")).toContainText("at least one port must be assigned");
});

test("an abort that cannot put the module back says so beside the abort", async ({ page }) => {
  // The module's writes: the coefficient set, six of the detection, the open standard, then the ninth puts the ports back.
  await openDialog(page, "sim:vna?ecal=12&speed=0.2", "sim:ecal?fail_write=9");
  await dialog(page).getByLabel("Coefficient set").selectOption("FACTORY"); // the run then always writes the set
  await dialog(page).getByRole("button", { name: "Start" }).click();
  await expect(dialog(page).getByText(/measuring open/)).toBeVisible();
  await dialog(page).getByRole("button", { name: "Abort" }).click();
  await expect(dialog(page).getByRole("alert")).toHaveText(["Aborted. The previous calibration stays.", /^The devices were not put back: .*did not answer/]);
});

test("a module that does not take its ports back is an alert beside the result", async ({ page }) => {
  // The module's twelfth write is the one after the last standard.
  await openDialog(page, "sim:vna?ecal=12&speed=20", "sim:ecal?fail_write=12");
  await dialog(page).getByRole("button", { name: "Start" }).click();
  await expect(dialog(page).getByRole("alert")).toContainText("The calibration is done, but the devices were not put back");
  await expect(dialog(page).locator(".current")).toHaveText("SOLT 1,2 · 1.5 GHz–3.5 GHz");
});

test("an unstable module needs the override", async ({ page }) => {
  await openDialog(page, "sim:vna?ecal=12&speed=20", "sim:ecal?unstable=1");
  await expect(dialog(page).getByTestId("cal-temperature")).toHaveText("Not stable (heating up)");
  const start = dialog(page).getByRole("button", { name: "Start" });
  await expect(start).toBeDisabled();
  await dialog(page).getByRole("checkbox", { name: /temperature is not stable/ }).check();
  await start.click();
  await expect(dialog(page).getByText("Calibration done.")).toBeVisible();
});

test("where no module is found the dialog opens on the manual kit and still tells about the modules", async ({ page }) => {
  // Discovery finds nothing, whatever is connected to this computer.
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const upstream = socket.connectToServer();
    const asked = new Set<unknown>();
    socket.onMessage((message) => {
      if (String(message).includes('"devices.discover"')) {
        asked.add(JSON.parse(String(message)).id);
      }
      upstream.send(message);
    });
    upstream.onMessage((message) => {
      const answer = typeof message === "string" && asked.size > 0 ? JSON.parse(message) : {};
      socket.send(asked.has(answer.id) ? JSON.stringify({ ...answer, result: { devices: [] } }) : message);
    });
  });
  const [vna] = await server.open("sim:vna?speed=20");
  await page.goto(`/#/device/${vna}`);
  await showRail(page);
  await card(page, "sim:vna?speed=20").getByRole("button", { name: /^Calibration:/ }).click();
  await expect(dialog(page).getByRole("radio", { name: "Manual kit" })).toBeChecked();
  await expect(dialog(page).getByRole("button", { name: "Start manual calibration" })).toBeVisible();
  await dialog(page).getByRole("radio", { name: "Calibration module" }).check();
  await expect(dialog(page)).toContainText("No calibration module is open or found");
  await expect(dialog(page).getByRole("button", { name: "Start" })).toBeDisabled();
  await expect(dialog(page).getByRole("button", { name: "Clear" })).toBeDisabled();
});

test("a search for modules that fails is over, and the manual kit is offered", async ({ page }) => {
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const upstream = socket.connectToServer();
    let refused = false;
    socket.onMessage((message) => {
      const asked = JSON.parse(String(message));
      // the dialog's own list: the page lists the devices before the dialog opens
      if (refused && asked.method === "devices.list") {
        socket.send(JSON.stringify({ id: asked.id, error: { code: "io", message: "no list" } }));
        return;
      }
      upstream.send(message);
    });
    upstream.onMessage((message) => socket.send(message));
    refuse = () => (refused = true);
  });
  let refuse = (): boolean => false;
  const [vna] = await server.open("sim:vna?speed=20");
  await page.goto(`/#/device/${vna}`);
  await showRail(page);
  const chip = card(page, "sim:vna?speed=20").getByRole("button", { name: /^Calibration:/ });
  await expect(chip).toBeVisible();
  refuse();
  await chip.click();
  await expect(dialog(page).getByRole("alert")).toContainText("no list");
  await expect(dialog(page).getByRole("radio", { name: "Manual kit" })).toBeChecked();
  await expect(dialog(page)).not.toContainText("Looking for calibration modules");
  // the alert is the point of this test
  await dialog(page).getByRole("button", { name: "Close" }).click();
});

/** As the user's hand would with a mechanical kit. */
async function connectStandard(module: string, step: string): Promise<void> {
  const [standard, port] = step.split(" on port ");
  const changes: [string, unknown][] = port === undefined ? [["port[1].standard", "through2"]] : [[`port[${port}].standard`, standard.toLowerCase()]];
  await server.rpc("device.write", { device: module, changes });
}

test("a manual calibration with an own kit: every step, a reload in the middle, a repeat and Solve", async ({ page }) => {
  const { chip } = await openDialog(page);
  const module = (await server.rpc("devices.list")).devices.find((entry: { address: string }) => entry.address === "sim:ecal").device;
  await dialog(page).getByRole("radio", { name: "Manual kit" }).check();
  await expect(dialog(page).getByLabel("Module", { exact: true })).toHaveCount(0);

  await dialog(page).getByRole("button", { name: "Edit kits…" }).click();
  const editor = dialog(page).getByRole("region", { name: "Calibration kits" });
  await editor.getByRole("button", { name: "Save kit" }).click();
  await expect(editor.getByRole("alert")).toHaveText("The kit needs a name.");
  await editor.getByLabel("Name").fill("bench");
  await editor.getByRole("group", { name: "Open" }).getByLabel("C0 (10⁻¹⁵ F)").fill("49,4");
  await editor.getByRole("button", { name: "Save kit" }).click();
  await expect(dialog(page).getByLabel("Kit on port 1", { exact: true })).toHaveValue("bench");
  const [download] = await Promise.all([page.waitForEvent("download"), editor.getByRole("button", { name: "Export" }).click()]);
  const exported = readFileSync(await download.path(), "utf8");
  expect(JSON.parse(exported)).toEqual({ name: "bench", open: { c0: 49.4 } });
  await editor.getByRole("button", { name: "Delete kit" }).click();
  await editor.getByRole("button", { name: "Keep" }).click();
  await expect(dialog(page).getByLabel("Kit on port 1", { exact: true })).toHaveValue("bench");
  await editor.getByRole("button", { name: "Delete kit" }).click();
  await editor.getByRole("button", { name: "Delete", exact: true }).click();
  await expect(dialog(page).getByLabel("Kit on port 1", { exact: true })).toHaveValue("");
  await editor.getByLabel("Kit file").setInputFiles({ name: "k.json", mimeType: "application/json", buffer: Buffer.from("not a kit") });
  await expect(editor.getByRole("alert")).toHaveText("Not a calibration kit file.");
  await editor.getByLabel("Kit file").setInputFiles({ name: "k.json", mimeType: "application/json", buffer: Buffer.from(exported) });
  await expect(dialog(page).getByLabel("Kit on port 1", { exact: true })).toHaveValue("bench");

  await dialog(page).getByLabel("Kit on port 2", { exact: true }).selectOption("Ideal kit");
  await dialog(page).getByLabel("Method").selectOption("SOLT, unknown through");
  await dialog(page).getByRole("button", { name: "Start manual calibration" }).click();
  await expect(dialog(page)).toContainText("Port 1: bench, Port 2: ideal kit, unknown through");
  const steps = dialog(page).getByRole("list", { name: "Calibration steps" }).getByRole("listitem");
  await expect(steps).toHaveCount(7);
  await expect(steps.first()).toContainText("Connect the open standard to VNA port 1.");
  const solve = dialog(page).getByRole("button", { name: "Solve" });
  await expect(solve).toBeDisabled();

  async function measure(title: string, button = "Measure"): Promise<void> {
    await connectStandard(module, title);
    await dialog(page).getByRole("button", { name: `${button} ${title}` }).click();
    await expect(dialog(page).getByRole("button", { name: `Repeat ${title}` })).toBeEnabled();
  }
  await measure("Through between ports 1 and 2");
  await measure("Load on port 2");
  await measure("Open on port 1");

  await page.reload();
  await showRail(page);
  await chip.click();
  await expect(steps.filter({ hasText: "done" })).toHaveCount(3);
  for (const title of ["Short on port 1", "Load on port 1", "Open on port 2", "Short on port 2"]) {
    await measure(title);
  }
  await measure("Open on port 1", "Repeat");
  await solve.click();
  await expect(dialog(page).locator(".current")).toHaveText("SOLT 1,2 · 1.5 GHz–3.5 GHz");
  await expect(dialog(page).getByRole("button", { name: "Start manual calibration" })).toBeVisible();
});

test("a TRL calibration asks for the line's delay and its own steps", async ({ page }) => {
  const { chip } = await openDialog(page, "sim:vna?ecal=12&speed=20", "sim:ecal?line=1");
  await dialog(page).getByRole("radio", { name: "Manual kit" }).check();
  await dialog(page).getByLabel("Method").selectOption("TRL");
  const begin = dialog(page).getByRole("button", { name: "Start manual calibration" });
  await expect(begin).toBeDisabled();
  await dialog(page).getByLabel("Line delay").fill("-100");
  await expect(begin).toBeDisabled();
  await dialog(page).getByLabel("Line delay").fill("100");
  //SHOT trl_start
  await begin.click();
  await expect(dialog(page)).toContainText("Port 1: ideal kit, Port 2: ideal kit, TRL, line 100 ps");
  const module = (await server.rpc("devices.list")).devices.find((entry: { address: string }) => entry.address.startsWith("sim:ecal")).device;
  for (const [step, port, standard] of [["Short on port 1", 1, "short"], ["Short on port 2", 2, "short"], ["Through between ports 1 and 2", 1, "zero2"], ["Line between ports 1 and 2", 1, "line2"]] as const) {
    await writeSettings(server, module, [[`port[${port}].standard`, standard]]);
    await dialog(page).getByRole("button", { name: `Measure ${step}` }).click();
    await expect(dialog(page).getByRole("button", { name: `Repeat ${step}` })).toBeEnabled();
  }
  //SHOT trl_steps
  await dialog(page).getByRole("button", { name: "Solve" }).click();
  await expect(dialog(page).locator(".current")).toHaveText("TRL 1,2 · 1.5 GHz–3.5 GHz");
  await page.keyboard.press("Escape");
  await expect(chip).toHaveText("TRL 1,2");
});

test("a held setting that changes ends a manual calibration and the dialog says why; Cancel ends one too", async ({ page }) => {
  await openDialog(page, "sim:vna?ecal=12&speed=20", null); // no module: the manual way alone
  await dialog(page).getByRole("radio", { name: "Manual kit" }).check();
  await dialog(page).getByRole("checkbox", { name: "Port 2" }).uncheck();
  const begin = dialog(page).getByRole("button", { name: "Start manual calibration" });
  await begin.click();
  await expect(dialog(page).getByRole("listitem")).toHaveCount(3);
  await dialog(page).getByRole("button", { name: "Cancel calibration" }).click();
  await expect(dialog(page).getByRole("listitem")).toHaveCount(0);
  await begin.click();
  await expect(dialog(page).getByRole("listitem")).toHaveCount(3);
  await page.keyboard.press("Escape");
  const vnaCard = card(page, "sim:vna?ecal=12&speed=20");
  await openGroup(page, "Frequency", vnaCard);
  const stop = vnaCard.getByLabel("Stop", { exact: true });
  await stop.fill("3G");
  await stop.press("Enter");
  await expect(vnaCard.getByText(/held by the manual calibration/).first()).toBeVisible();
  const center = vnaCard.getByLabel("Center", { exact: true });
  await center.fill("2G");
  await center.press("Enter");
  await vnaCard.getByRole("button", { name: /^Calibration:/ }).click();
  await expect(dialog(page).getByRole("alert")).toContainText(/The manual calibration ended: .* changed/);
  await expect(begin).toBeEnabled();
});

test("a module closed while the dialog is open is no longer offered", async ({ page }) => {
  const [other] = await server.open("sim:ecal?line=1");
  await openDialog(page);
  const modules = dialog(page).getByLabel("Module", { exact: true }).locator("option");
  await expect(modules).toHaveCount(2);
  await server.rpc("device.close", { device: other, force: true });
  await expect(modules).toHaveCount(1);
});

test("opening the dialog does not take the devices that are no module into use", async ({ page }) => {
  const { chip } = await openDialog(page);
  await dialog(page).getByRole("button", { name: "Close" }).click();
  const [other] = await server.open("sim:analyzer"); // after the page took the devices of its cards
  await chip.click();
  await expect(dialog(page).getByRole("button", { name: "Detect ports", exact: true })).toBeEnabled();
  // It stays open for others while the page watches it.
  expect(await server.rpc("device.close", { device: other })).not.toHaveProperty("closed", false);
});
