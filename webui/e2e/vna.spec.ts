import { expect, test as base, type Locator, type Page } from "@playwright/test";
import { card, openGroup, OwnServer, showRail, tileEntry } from "./helpers";

const server = new OwnServer(18400);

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
      await expect(page.locator('[role="alert"]')).toHaveCount(0);
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

const tile = (page: Page, index: number): Locator => page.locator("section.tile").nth(index - 1);

/** A VNA with no saved default starts in the 2×2 preset. */
async function openVna(page: Page, address = "sim:vna?speed=5"): Promise<void> {
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  await expect(page.locator("section.tile")).toHaveCount(4);
}

/** Not transparent ones: the grid alone is far below the bar a trace reaches. */
async function inkOf(where: Locator): Promise<number> {
  return where.locator("canvas").evaluateAll((canvases) =>
    (canvases as HTMLCanvasElement[]).reduce((sum, canvas) => {
      const data = canvas.getContext("2d")?.getImageData(0, 0, canvas.width, canvas.height).data ?? new Uint8ClampedArray();
      let count = 0;
      for (let index = 3; index < data.length; index += 4) {
        count += data[index] > 0 ? 1 : 0;
      }
      return sum + count;
    }, 0),
  );
}

test("a fresh VNA opens in the 2×2 preset of S11 log mag, S11 Smith, S21 mag and phase and S11 VSWR, and every view draws", async ({ page }) => {
  await openVna(page);
  const expected = [
    ["s_parameters|vna_logmag", "S11"],
    ["s_parameters|vna_smith", "s11"],
    ["s_parameters|vna_magphase", "S21 mag,S21 phase"],
    ["s_parameters|vna_vswr", "S11"],
  ];
  for (const [index, [view, channels]] of expected.entries()) {
    await expect(page.getByLabel(`View of tile ${index + 1}`)).toHaveValue(view);
    const drawn = tile(page, index + 1).locator("[data-vna-view]");
    await expect(drawn).toHaveAttribute(view.endsWith("smith") ? "data-channel" : "data-channels", channels);
    await expect.poll(() => inkOf(tile(page, index + 1))).toBeGreaterThan(2000);
  }
  await expect(tile(page, 2).locator("canvas[data-vna-view]")).toHaveAttribute("data-points", "501");
  for (const view of ["vna_phase", "vna_polar", "vna_delay", "vna_returnloss"]) {
    await page.getByLabel("View of tile 4").selectOption(`s_parameters|${view}`);
    await expect(tile(page, 4).locator(`[data-vna-view="${view}"]`)).toBeVisible();
    await expect.poll(() => inkOf(tile(page, 4))).toBeGreaterThan(2000);
  }
});

test("each tile picks its own channel and view", async ({ page }) => {
  await openVna(page);
  await tile(page, 1).getByLabel("Channel").selectOption("s21");
  await expect(tile(page, 1).locator("[data-vna-view]")).toHaveAttribute("data-channels", "S21");
  await tile(page, 1).getByLabel("Channel").selectOption("all");
  await expect(tile(page, 1).locator("[data-vna-view]")).toHaveAttribute("data-channels", "S11,S21");
  await expect(tile(page, 4).locator("[data-vna-view]")).toHaveAttribute("data-channels", "S11");
  await page.getByLabel("View of tile 1").selectOption("s_parameters|vna_phase");
  await expect(tile(page, 1).locator("[data-vna-view]")).toHaveAttribute("data-y-max", "180");
  await tile(page, 1).getByLabel("Unwrap").check();
  await expect(tile(page, 1).locator("[data-vna-view]")).not.toHaveAttribute("data-y-max", "180");
  await page.getByLabel("View of tile 2").selectOption("s_parameters|vna_polar");
  await tile(page, 2).getByLabel("Channel").selectOption("s21");
  await expect(tile(page, 2).locator("canvas[data-vna-view]")).toHaveAttribute("data-channel", "s21");
  await expect(tile(page, 3).locator("[data-vna-view]")).toHaveAttribute("data-channels", "S21 mag,S21 phase");
});

test("the S-parameter stays when the view changes, and only views that fit it are offered", async ({ page }) => {
  await openVna(page);
  const view = page.getByLabel("View of tile 4");
  await expect(view).toHaveValue("s_parameters|vna_vswr");
  await tile(page, 4).getByLabel("Channel").selectOption("s21");
  await expect(view).toHaveValue("s_parameters|vna_logmag");
  await expect(view.locator("option", { hasText: /VSWR|Smith|Return loss/ })).toHaveCount(0);
  await view.selectOption("s_parameters|vna_phase");
  await expect(tile(page, 4).locator("[data-vna-view]")).toHaveAttribute("data-channels", "S21");
  await view.selectOption("s_parameters|vna_time");
  await expect(tile(page, 4).locator("[data-vna-view]")).toHaveAttribute("data-peak", /^[^0]/);
  await tile(page, 4).getByLabel("Channel").selectOption("s11");
  await expect(view.locator("option", { hasText: "VSWR" })).toHaveCount(1);
});

test("a marker stands in every view over frequency", async ({ page }) => {
  await openVna(page);
  const plot = tile(page, 3).locator("[data-vna-view]");
  await expect(plot).toHaveAttribute("data-x-min", /\d/);
  const box = (await plot.boundingBox())!;
  await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2, { button: "right" });
  await page.getByRole("menuitem", { name: /^Marker here|^Add marker|marker/i }).first().click();
  await expect(tile(page, 4).locator("[data-vna-view]")).toHaveAttribute("data-marker-pos", /M1:\d+/);
  await expect(tile(page, 4).locator('[data-marker="M1"] .y')).toHaveText(/\d|∞/);
  await page.getByLabel("View of tile 4").selectOption("s_parameters|vna_phase");
  await expect(tile(page, 4).locator("[data-vna-view]")).toHaveAttribute("data-marker-pos", /M1:\d+/);
});

test("a window write reaches every tile", async ({ page }) => {
  await openVna(page);
  await showRail(page);
  const vna = card(page, "sim:vna?speed=5");
  await openGroup(page, "Frequency", vna);
  for (const [label, text] of [["Center", "2.45G"], ["Span", "400M"], ["Points", "201"]]) {
    const field = vna.getByLabel(label, { exact: true });
    await field.fill(text);
    await field.press("Enter");
  }
  for (const index of [1, 3, 4]) {
    const plot = tile(page, index).locator("[data-vna-view]");
    await expect(plot).toHaveAttribute("data-x-min", "2.25");
    await expect(plot).toHaveAttribute("data-x-max", "2.65");
  }
  await expect(tile(page, 2).locator("canvas[data-vna-view]")).toHaveAttribute("data-points", "201");
});

test("the calibration state shows on the card and on every tile of an uncalibrated device", async ({ page }) => {
  await openVna(page);
  await showRail(page);
  await expect(card(page, "sim:vna?speed=5").getByRole("button", { name: /^Calibration:/ }).locator(".summary")).toHaveText("no calibration");
  await expect(page.locator(".tile .uncal")).toHaveCount(4);
  await page.goto("about:blank");
  await openVna(page, "sim:vna?speed=5&calibrated=1");
  await showRail(page);
  await expect(card(page, "sim:vna?speed=5&calibrated=1").getByRole("button", { name: /^Calibration:/ }).locator(".summary")).toHaveText("SOLT");
  await expect(tile(page, 1).locator("[data-vna-view]")).toHaveAttribute("data-x-min", /./);
  await expect(page.locator(".tile .uncal")).toHaveCount(0);
});

test("the Smith chart reads out the impedance under the cursor", async ({ page }) => {
  await openVna(page);
  const smith = tile(page, 2).locator("canvas[data-vna-view]");
  await expect(smith).toHaveAttribute("data-points", "501");
  const box = await smith.boundingBox();
  expect(box).not.toBeNull();
  await page.mouse.move(box!.x + box!.width / 2, box!.y + box!.height / 2); // Γ = 0: the in-band match near 50 Ω
  await expect(tile(page, 2).locator("[data-readout]")).toHaveText(/GHz {2}Z \d+\.\d\d [+−] j\d+\.\d\d Ω/);
});

for (const [width, height] of [[1920, 1080], [1366, 768]] as const) {
  test(`screenshot of the VNA preset at ${width}×${height}`, async ({ page }) => {
    await page.setViewportSize({ width, height });
    await openVna(page);
    for (const index of [1, 2, 3, 4]) {
      await expect.poll(() => inkOf(tile(page, index))).toBeGreaterThan(2000);
    }
    const smith = tile(page, 2).locator("canvas[data-vna-view]");
    const box = await smith.boundingBox();
    await page.mouse.move(box!.x + box!.width * 0.45, box!.y + box!.height / 2);
    await page.screenshot({ path: `test-results/vna-${width}x${height}.png` });
  });
}

test("a schema event keeps the uncalibrated chip of the card until a frame says otherwise", async ({ page }) => {
  let drop = false;
  let pass = false;
  let again = (): void => {};
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    server.onMessage((message) => {
      if (typeof message === "string") {
        if (message.includes('"device.schema"')) {
          again = () => socket.send(message);
        }
        socket.send(message);
      } else if (pass) {
        socket.send(message);
      } else if (!drop) {
        const length = message.readUInt32LE(0);
        const header = JSON.parse(message.subarray(4, 4 + length).toString());
        const head = Buffer.from(JSON.stringify({ ...header, uncalibrated: true }));
        const prefix = Buffer.alloc(4);
        prefix.writeUInt32LE(head.length);
        socket.send(Buffer.concat([prefix, head, Buffer.alloc((4 - (head.length % 4)) % 4), message.subarray(4 + length + ((4 - (length % 4)) % 4))]));
      }
    });
  });
  const address = "sim:vna?speed=5&calibrated=1";
  const [id] = await server.open(address);
  await page.goto(`/#/device/${id}`);
  await showRail(page);
  const state = card(page, address).getByRole("button", { name: /^Calibration:/ }).locator(".summary");
  await expect(state).toHaveText("uncalibrated");
  drop = true;
  again();
  await page.waitForTimeout(300); // nothing shows that the event has been taken
  await expect(state).toHaveText("uncalibrated");
  pass = true;
  await expect(state).toHaveText("SOLT");
});

test("Run on a stopped device keeps what a tile mounted after the last sweep shows", async ({ page }) => {
  const address = "sim:vna?speed=0.2";
  await openVna(page, address);
  await showRail(page);
  const vna = card(page, address);
  await expect(page.locator(".tile .uncal")).toHaveCount(4, { timeout: 15_000 });
  await vna.getByRole("button", { name: /Stop$/ }).click();
  await expect(vna.getByRole("button", { name: /Run$/ })).toBeEnabled();
  const url = page.url();
  await page.goto("/#/");
  await page.goto(url);
  await expect(page.locator(".tile .uncal")).toHaveCount(4);
  await showRail(page);
  await vna.getByRole("button", { name: /Run$/ }).click();
  await expect(vna.getByRole("button", { name: /Stop$/ })).toBeEnabled();
  expect(await page.locator(".tile .uncal").count()).toBe(4); // the next sweep is seconds away
  await expect(await tileEntry(page, 1, "Export PNG of tile 1")).toBeEnabled({ timeout: 500 });
});
