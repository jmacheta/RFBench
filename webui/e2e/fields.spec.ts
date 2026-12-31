import { expect, test, type Locator, type Page } from "@playwright/test";
import { card, openGroup, OwnServer, showWaterfall, writeSettings } from "./helpers";

const server = new OwnServer(19500);

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

/** A wrong text stays in the box until the field is left; the reason stays until the field is focused again. */
async function refuses(page: Page, scope: Locator, label: string, text: string, reason: string): Promise<void> {
  const field = scope.getByLabel(label, { exact: true });
  const old = await field.inputValue();
  await field.fill(text);
  await field.press("Enter");
  await expect(field).toHaveAttribute("aria-invalid", "true");
  await expect(page.locator(`[id="${await field.getAttribute("id")}-reason"]`)).toHaveText(reason);
  await field.blur();
  await expect(field).toHaveValue(old);
  await expect(page.getByRole("alert")).toHaveText(reason);
  await field.focus();
  await expect(page.getByRole("alert")).toHaveCount(0);
  // Tab alone, without Enter, must not be silent.
  await field.fill(text);
  await field.press("Tab");
  await expect(field).toHaveValue(old);
  await expect(page.getByRole("alert")).toHaveText(reason);
  await field.focus();
  await expect(page.getByRole("alert")).toHaveCount(0);
  await field.blur();
}

async function open(page: Page, address: string, mode?: string): Promise<void> {
  const [device] = await server.open(address);
  if (mode !== undefined) {
    await writeSettings(server, device, [["mode", mode]]);
  }
  await page.goto(`/#/device/${device}`);
}

test("markers, display line, level offset and measurement fields say why they take nothing", async ({ page }) => {
  await open(page, "sim:analyzer");
  const own = card(page, "sim:analyzer");
  await openGroup(page, "Markers", own);
  await refuses(page, own, "Peak excursion", "abc", "not a number");
  await refuses(page, own, "Peak excursion", "-3", "negative");
  await refuses(page, own, "Display line", "abc", "not a number");
  await own.getByRole("button", { name: "Add marker" }).click();
  await own.locator('.sect[data-marker="M1"] .shexpand').click();
  await own.getByLabel("Kind of M1").selectOption("x");
  await refuses(page, own, "Position of M1", "abc", "not a number");
  await own.getByRole("button", { name: "Add marker" }).click();
  await own.locator('.sect[data-marker="M2"] .shexpand').click();
  await own.getByLabel("Kind of M2").selectOption("ndb");
  await refuses(page, own, "Distance of M2", "3 dBm", "unknown unit `dBm`");
  await openGroup(page, "Amplitude", own);
  await refuses(page, own, "Level offset", "3 dBm", "unknown unit `dBm`");
  await openGroup(page, "Measure", own);
  await own.getByLabel("Measurement", { exact: true }).selectOption("channel_power");
  await refuses(page, own, "Start of the measurement", "abc", "not a number");
});

test("IQ fields say why they take nothing", async ({ page }) => {
  await open(page, "sim:analyzer", "iq");
  const own = card(page, "sim:analyzer");
  await openGroup(page, "Traces", own);
  await refuses(page, own, "Filter offset", "abc", "not a number");
  await refuses(page, own, "Filter bandwidth", "-1", "negative");
  await openGroup(page, "Bandwidth", own);
  await refuses(page, own, "Spectrum RBW", "abc", "not a number");
});

test("the waterfall's floor takes its unit and stays below the ceiling", async ({ page }) => {
  await open(page, "sim:analyzer");
  await showWaterfall(page);
  await page.getByRole("button", { name: "Display", exact: true }).click();
  const popup = page.getByRole("group", { name: "Waterfall display settings" });
  await popup.getByLabel("Follow level axis").uncheck();
  await refuses(page, popup, "Floor", "abc", "not a number");
  await refuses(page, popup, "Ceiling", "-500", "not above the floor");
  await popup.getByLabel("Floor").fill("−100 dBm");
  await popup.getByLabel("Floor").press("Enter");
  await expect(popup.getByLabel("Floor")).toHaveValue("−100");
});

test("monitor fields: a wrong text says why, an emptied one shows its default", async ({ page }) => {
  await open(page, "sim:analyzer");
  const own = card(page, "sim:analyzer");
  await openGroup(page, "Measure", own);
  const monitor = own.getByTestId("monitor");
  await monitor.locator(".shexpand").click();
  await monitor.getByRole("button", { name: "More" }).click();
  await refuses(page, own, "Threshold", "abc", "not a number");
  await refuses(page, own, "Hold", "abc", "not a number");
  const hysteresis = own.getByLabel("Hysteresis");
  await hysteresis.fill("");
  await hysteresis.press("Enter");
  await expect(hysteresis).toHaveValue("1");
});

test("de-embedding fields say why they take nothing", async ({ page }) => {
  await open(page, "sim:vna?speed=5");
  const sent: string[] = [];
  page.on("websocket", (socket) => socket.on("framesent", (frame) => sent.push(String(frame.payload))));
  await page.reload();
  const own = card(page, "sim:vna?speed=5");
  await openGroup(page, "Measure", own);
  await page.getByTestId("deembed").locator(".shexpand").click();
  const writes = (): number => sent.filter((message) => message.includes('"measure.set"')).length;
  const before = writes();
  await refuses(page, own, "Port 1 velocity factor", "1.5", "not above 0 and at most 1");
  await refuses(page, own, "Ref. impedance", "-3", "not above 0");
  await refuses(page, own, "Port 1 delay", "abc", "not a number");
  expect(writes()).toBe(before);
});

test("an axis field reads a unit and a prefix, and says why it takes nothing", async ({ page }) => {
  await open(page, "sim:analyzer");
  const handle = page.getByRole("button", { name: "Level axis range" }).first();
  await handle.click();
  const fields = page.getByRole("form", { name: "Level range" });
  await fields.getByLabel("Min").fill("abc");
  await fields.getByRole("button", { name: "Set", exact: true }).click();
  await expect(fields.getByRole("alert")).toHaveText("Min: not a number");
  const danger = await page.evaluate(() => {
    const probe = document.body.appendChild(document.createElement("i"));
    probe.style.color = "var(--danger)";
    const color = getComputedStyle(probe).color;
    probe.remove();
    return color;
  });
  await expect(fields.getByRole("alert")).toHaveCSS("color", danger);
  await expect(fields.getByLabel("Min")).toHaveCSS("border-top-color", danger);
  await fields.getByLabel("Min").fill("-90 dBm");
  await fields.getByLabel("Max").fill("−10");
  await fields.getByRole("button", { name: "Set", exact: true }).click();
  await expect(fields).toHaveCount(0);
});

test("a table cell says why it takes nothing", async ({ page }) => {
  await open(page, "sim:receiver");
  const own = card(page, "sim:receiver");
  await openGroup(page, "Sweep", own);
  const cell = own.getByRole("table", { name: "Ranges" }).locator('input[inputmode="decimal"]').first();
  const old = await cell.inputValue();
  await cell.fill("abc");
  await cell.press("Tab");
  await expect(cell).toHaveValue(old);
  await expect(own.getByRole("alert")).toHaveText("not a number");
  await cell.focus();
  await expect(own.getByRole("alert")).toHaveCount(0);
});

/** Every `measure.set` is made one the server refuses while `on` says so. */
async function refusing(page: Page, on: () => boolean): Promise<void> {
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const upstream = socket.connectToServer();
    socket.onMessage((message) => upstream.send(on() && typeof message === "string" && message.includes('"measure.set"') ? message.replace(/"excursion":[0-9.]+/, '"excursion":-3') : message));
  });
}

test("a refused setting is said once, under its section", async ({ page }) => {
  let refuse = false;
  await refusing(page, () => refuse);
  await open(page, "sim:analyzer");
  await openGroup(page, "Traces", card(page, "sim:analyzer"));
  await openGroup(page, "Markers", card(page, "sim:analyzer"));
  refuse = true;
  await page.getByRole("button", { name: "Add marker" }).click();
  await expect(page.getByRole("alert")).toHaveCount(1);
  await expect(card(page, "sim:analyzer").locator(".section-head:has(button[aria-label='Markers']) + .refusal")).toBeVisible();
  // Closed again, the refusal stays under the card's sections.
  await card(page, "sim:analyzer").getByRole("button", { name: "Markers", exact: true }).click();
  await expect(page.getByRole("alert")).toHaveCount(1);
});

test("a refused standard is said in the Standards section", async ({ page }) => {
  let refuse = false;
  await refusing(page, () => refuse);
  await open(page, "sim:analyzer");
  await openGroup(page, "Standards", card(page, "sim:analyzer"));
  refuse = true;
  await page.getByLabel("Standard", { exact: true }).selectOption({ index: (await page.getByLabel("Standard", { exact: true }).locator("option").count()) - 1 });
  await expect(card(page, "sim:analyzer").locator(".section-head:has(button[aria-label='Standards']) + .refusal")).toBeVisible();
  await expect(page.getByRole("alert")).toHaveCount(1);
});
