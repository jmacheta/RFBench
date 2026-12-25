import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { applyPreset, card, writeSettings, openGroup, OwnServer, showRail } from "./helpers";

// What the screen offers follows the data: the measurement choices per kind of data, a device with nothing to plot, the
// calibration entry, the state of an empty plot and the plots' context menu. The spec runs its own server.

const server = new OwnServer(19200);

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

test.use({ baseURL: server.base, viewport: { width: 1366, height: 768 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start({}, ["--address", "sim:ecal"]);
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const tile = (page: Page, index = 1): Locator => page.locator("section.tile").nth(index - 1);
const plot = (page: Page): Locator => tile(page).locator(".plot-canvas");
const menu = (page: Page): Locator => page.getByRole("menu", { name: "Plot actions" });
const entry = (page: Page, name: string): Locator => menu(page).getByRole("menuitem", { name });
const options = (select: Locator): Promise<string[]> => select.locator("option").allTextContents();

async function open(page: Page, address: string): Promise<string> {
  const [device] = await server.open(address);
  await page.goto(`/#/device/${device}`);
  return device;
}

async function rightClick(page: Page, fraction: number): Promise<void> {
  await expect(plot(page)).toHaveAttribute("data-x-min", /\d/);
  const box = (await plot(page).boundingBox())!;
  await plot(page).click({ button: "right", position: { x: box.width * fraction, y: box.height / 2 } });
}

test("an S-parameter stream offers no spectrum measurement, noise marker, hold or transducer", async ({ page }) => {
  await open(page, "sim:vna?speed=5");
  await openGroup(page, "Measure");
  const measure = page.getByRole("group", { name: "Measure" });
  await expect.poll(() => options(measure.getByLabel("Measurement"))).toEqual(["None", "Cable loss"]);
  await expect(measure.getByTestId("deembed")).toBeVisible();
  await expect(measure.getByTestId("transducers")).toHaveCount(0);
  await openGroup(page, "Markers");
  const markers = page.getByRole("group", { name: "Markers" });
  await markers.getByRole("button", { name: "Add marker" }).click();
  await markers.locator(".shexpand").click();
  await expect.poll(() => options(page.getByLabel("Kind of M1"))).not.toContain("Noise");
  await openGroup(page, "Traces");
  const traces = page.getByRole("group", { name: "Traces" });
  await traces.getByRole("button", { name: "Add trace" }).click();
  await traces.locator(".sect[data-trace] .shexpand").click();
  await expect.poll(() => options(traces.getByLabel(/^Mode of trace/))).toEqual(["Clear/write", "View"]);
  await expect(traces.getByLabel(/^Math of trace/)).toHaveCount(0);
});

test("a change to a zero span drops the spectrum measurement", async ({ page }) => {
  const device = await open(page, "sim:analyzer");
  await openGroup(page, "Measure");
  const select = page.getByRole("group", { name: "Measure" }).getByLabel("Measurement");
  await select.selectOption({ label: "Channel power" });
  const corner = tile(page).getByTestId("readout-corner");
  await expect(corner).toContainText(/Channel power|dBm/);
  await writeSettings(server, device, [["sweep.span", 0]]);
  await expect.poll(() => options(select)).toEqual(["None", "Burst", "Gate", "AM depth"]);
  await expect(select).toHaveValue("");
  await expect(corner).toHaveCount(0);
});

test("the Calibration key opens a discovered module from the dialog", async ({ page }) => {
  await open(page, "sim:vna?ecal=12&speed=20");
  await showRail(page);
  await card(page, "sim:vna?ecal=12&speed=20").getByRole("button", { name: /^Calibration:/ }).click();
  const dialog = page.getByRole("dialog", { name: /^Calibration of/ });
  await dialog.getByRole("button", { name: /^Open Simulated calibration module/ }).click();
  await expect(dialog.getByLabel("Module", { exact: true })).toBeVisible();
  await expect(dialog.getByTestId("cal-temperature")).toHaveText("Stable");
  await expect(dialog.getByRole("button", { name: /^Open Simulated/ })).toHaveCount(0);
});

test("a device with nothing to plot shows its controls, and a tile's device list leaves it out", async ({ page }) => {
  const [vna] = await server.open("sim:vna?speed=5");
  await open(page, "sim:ecal");
  await expect(tile(page).getByText("No data to plot")).toBeVisible();
  await showRail(page);
  const controls = card(page, "sim:ecal");
  const folded = controls.locator('.section-head button[aria-expanded="false"]');
  while ((await folded.count()) > 0) {
    await folded.first().click();
  }
  await expect(controls.getByText("temperature.stable")).toBeVisible();
  await expect(page.getByText("No trace streams")).toHaveCount(0);
  await expect(tile(page).getByRole("button", { name: /Save PNG/ })).toHaveCount(0);
  await expect(tile(page).getByLabel("View of tile 1")).toHaveCount(0);
  await controls.getByRole("button", { name: "Read", exact: true }).first().click();
  // The coefficient tables, as rows and columns.
  await expect(controls.getByRole("table", { name: "coefficients.p1_open" }).getByRole("columnheader")).toHaveText(["frequency", "s11_re", "s11_im"]);
  await showRail(page);
  await page.getByRole("button", { name: "Layout ▾" }).click();
  await expect(page.getByRole("button", { name: "Preset 2×2" })).toBeDisabled();
  await page.keyboard.press("Escape");
  await page.goto(`/#/device/${vna}`);
  await expect(tile(page).locator("[data-vna-view]").or(tile(page).locator(".plot-canvas")).first()).toBeVisible();
  await tile(page).getByRole("button", { name: "Device of tile 1" }).click();
  await expect(page.getByRole("listbox").getByRole("option")).toHaveCount(1);
});

test("a mode switch shows one plot for four, keeps the other device's tile and brings each mode's layout back", async ({ page }) => {
  await server.open("sim:vna?speed=5");
  const device = await open(page, "sim:analyzer");
  const tiles = page.locator("section.tile");
  await writeSettings(server, device, [["mode", "iq"]]);
  await expect(tiles).toHaveCount(1);
  // Four plots in this mode, and the second tile given to another device.
  await showRail(page);
  await applyPreset(page, "2×2");
  await expect(tiles).toHaveCount(4);
  const picker = (index: number): Locator => tile(page, index).getByRole("button", { name: `Device of tile ${index}` });
  await picker(2).click();
  await page.getByRole("listbox").getByRole("option", { name: /network analyzer/ }).click();
  await expect(picker(2)).toContainText("network");
  await writeSettings(server, device, [["mode", "analyzer"]]);
  await expect(tiles).toHaveCount(2);
  await expect(tile(page, 1).locator(".plot-canvas")).toBeVisible();
  await expect(picker(2)).toContainText("network");
  // The way through a mode with no data, and back to the four as they were.
  await writeSettings(server, device, [["mode", "generator"]]);
  await expect(tile(page, 1).getByText("No data to plot")).toBeVisible();
  await expect(tiles).toHaveCount(2);
  await writeSettings(server, device, [["mode", "iq"]]);
  await expect(tiles).toHaveCount(4);
  await expect(picker(2)).toContainText("network");
  await expect(picker(4)).not.toContainText("network");
});

test("a plot without a current sweep says why", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=0.05");
  await writeSettings(server, device, [["continuous", false]]);
  await page.goto(`/#/device/${device}`);
  await expect(tile(page).getByTestId("no-data")).toContainText("Stopped: press Run or Single");
  await writeSettings(server, device, [["continuous", true]]);
  await expect(tile(page).getByTestId("no-data")).toContainText(/Waiting|Sweeping|busy/);
});

test("the context menu adds markers, writes the window and works from the keyboard", async ({ page }) => {
  await open(page, "sim:analyzer");
  await rightClick(page, 0.25);
  await entry(page, "Add marker here").click();
  await expect(menu(page)).toHaveCount(0);
  await expect(plot(page)).toHaveAttribute("data-marker-pos", /M1:/);
  // A second marker; a click on the first selects it and leaves it where it is, and its menu is the marker's.
  await rightClick(page, 0.75);
  await entry(page, "Delta marker here from M1").click();
  await expect(plot(page)).toHaveAttribute("data-marker-pos", /M2:/);
  const where = async (id: string): Promise<number> => Number(((await plot(page).getAttribute("data-marker-pos")) ?? "").split(";").find((part) => part.startsWith(`${id}:`))!.split(":")[1].split(",")[0]);
  const before = await where("M1");
  const box = (await plot(page).boundingBox())!;
  await page.mouse.click(box.x + before + 3, box.y + box.height / 2);
  await page.mouse.click(box.x + before, box.y + box.height / 2, { button: "right" });
  await expect(entry(page, "Remove M1")).toBeVisible();
  await expect(entry(page, "Marker → center")).toBeVisible();
  await expect(entry(page, "Add marker here")).toHaveCount(0);
  await expect(menu(page).getByRole("menuitem", { name: /Autoscale|Export|PNG|zoom|range/ })).toHaveCount(0);
  await page.keyboard.press("Escape");
  expect(await where("M1")).toBe(before);
  await rightClick(page, 0.5);
  await expect(entry(page, "Delta marker here from M1")).toBeVisible();
  // The arrows move within the menu and Escape returns the focus to the plot.
  await expect(entry(page, "Add marker here")).toBeFocused();
  await page.keyboard.press("ArrowDown");
  await expect(entry(page, "Add peak marker")).toBeFocused();
  await page.keyboard.press("Escape");
  await expect(menu(page)).toHaveCount(0);
  await expect(plot(page)).toBeFocused();
  await page.keyboard.press("Shift+F10");
  await expect(menu(page)).toBeVisible();
  await page.mouse.click(5, 700); // outside closes
  await expect(menu(page)).toHaveCount(0);
  await showRail(page);
  await page.keyboard.press("Escape");
  const x = await plot(page).getAttribute("data-x-min");
  await rightClick(page, 0.15); // off the markers
  await entry(page, "Center here").click();
  await expect(plot(page)).not.toHaveAttribute("data-x-min", x!);
});
