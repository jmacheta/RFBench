import { expect, test as base, type Page } from "@playwright/test";
import { card, writeSettings, openGroup, OwnServer, tileEntry } from "./helpers";

const server = new OwnServer(18760);
const address = "sim:analyzer";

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

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

/** The tone 100 kHz above the centre. */
async function open(page: Page, modulation: string): Promise<void> {
  const [device] = await server.open(address);
  await writeSettings(server, device, [["mode", "iq"]]);
  await writeSettings(server, device, [["tone.frequency", 100.1e6], ["tone.modulation", modulation], ["tone.level", 0]]); // 0 dBm is full scale
  await page.goto(`/#/device/${device}`);
}

const tile = (page: Page) => page.locator("section.tile").first();
async function show(page: Page, view: string): Promise<void> {
  await tile(page).getByLabel("Data of tile 1").selectOption(/\|iq_/.test(view) ? "iq" : "spectrum");
  await tile(page).getByRole("combobox", { name: "View of tile 1" }).selectOption(view);
}
const plot = (page: Page) => tile(page).locator(".plot-canvas");

async function range(page: Page): Promise<[number, number]> {
  return [Number(await plot(page).getAttribute("data-y-min")), Number(await plot(page).getAttribute("data-y-max"))];
}

async function offset(page: Page, text: string): Promise<void> {
  await openGroup(page, "Traces", card(page, address));
  const box = page.getByRole("group", { name: "Traces" }).getByLabel("Filter offset");
  await box.fill(text);
  await box.press("Enter");
}

test("the Traces header names what the spectrum draws, both receivers", async ({ page }) => {
  const [device] = await server.open(`${address}?rx_channels=2`);
  await writeSettings(server, device, [["mode", "iq"]]);
  await page.goto(`/#/device/${device}`);
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect(page.getByRole("button", { name: "Traces", exact: true })).toHaveAccessibleDescription(/^RX1 ?, RX2$/);
});

test("an AM tone has I and Q, its envelope against time and a still axis; the chip sets the span", async ({ page }) => {
  await open(page, "am");
  await show(page, "rx.time|iq_iq");
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await show(page, "rx.time|iq_amplitude");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "FS");
  await expect.poll(async () => (await range(page))[1]).toBeGreaterThanOrEqual(1);
  const before = await range(page);
  expect(before[0]).toBe(0);
  await page.waitForTimeout(500); // frames keep coming, the axis stays
  expect(await range(page)).toEqual(before);
  await tile(page).getByLabel("Amplitude scale").selectOption("db");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "dBFS");

  await openGroup(page, "Traces", card(page, address));
  const chip = page.getByRole("group", { name: "Traces" });
  await chip.getByLabel("Capture span").fill("2 ms");
  await chip.getByLabel("Capture span").press("Enter");
  await expect.poll(async () => Number(await plot(page).getAttribute("data-x-max"))).toBeLessThan(2.01);

  const csv = page.waitForEvent("download");
  await (await tileEntry(page, 1, "Export CSV of tile 1")).click();
  const text = await (await (await csv).createReadStream()).toArray();
  expect(Buffer.concat(text).toString()).toContain("time_s,level_dBFS");
});

test("an FM tone swings around the filter's offset on an axis of half the rate, and a marker reads it", async ({ page }) => {
  await open(page, "fm");
  await show(page, "rx.time|iq_frequency");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "Hz");
  await expect.poll(() => range(page)).toEqual([-500_000, 500_000]);
  await offset(page, "100 kHz");
  await (await tileEntry(page, 1, "Show sweep settings")).click();
  await expect(tile(page).locator("p.provenance")).toContainText("iqv.offset 100000");
  await plot(page).click({ button: "right", position: { x: 300, y: 100 } });
  await page.getByRole("menuitem", { name: "Add marker here" }).click();
  await expect(plot(page)).toHaveAttribute("data-marker-pos", /M1:/);
  await show(page, "rx.time|iq_phase");
  await expect.poll(() => range(page)).toEqual([-180, 180]);
});

test("an FM tone demodulates: deviation and rate read out, the spectrum stands on its axes and off says so", async ({ page }) => {
  await open(page, "fm"); // the sim's FM: 5 kHz of deviation at 1 kHz
  await show(page, "rx.demod|iq_demod");
  await expect(tile(page).locator("p.message")).toContainText("Demodulation is off");
  await openGroup(page, "Traces", card(page, address));
  const chip = page.getByRole("group", { name: "Traces" });
  await expect(chip.getByLabel("De-emphasis")).toHaveCount(0);
  await offset(page, "100 kHz");
  for (const [label, value] of [["Filter bandwidth", "40 kHz"], ["Capture span", "10 ms"]]) {
    await chip.getByLabel(label).fill(value);
    await chip.getByLabel(label).press("Enter");
  }
  await chip.getByLabel("Demodulation").selectOption("fm");
  await expect(chip.getByLabel("De-emphasis")).toBeVisible();
  const result = (name: string) => tile(page).locator(`[data-result="${name}"]`);
  await expect(result("FM deviation ½ p-p")).toContainText(/^.*(4.99|5) kHz/);
  await expect(result("Modulation rate")).toContainText("1.0000 kHz");
  // A marker's readout joins the results in their box, it does not lie over them.
  await plot(page).click({ button: "right", position: { x: 300, y: 100 } });
  await page.getByRole("menuitem", { name: "Add marker here" }).click();
  await expect(tile(page).locator('[data-marker="M1"]')).toBeVisible();
  await expect(tile(page).getByTestId("readout-corner")).toHaveCount(1);
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await page.screenshot({ path: `test-results/demod-corner-${scheme}.png` });
  }
  await expect(plot(page)).toHaveAttribute("data-y-unit", "Hz");
  await expect(plot(page)).toHaveAttribute("data-x-unit", "ms");
  const before = await range(page);
  expect(before[0]).toBe(-before[1]);
  await page.waitForTimeout(500);
  expect(await range(page)).toEqual(before);
  await chip.getByLabel("Demodulation").selectOption("am");
  await expect(chip.getByLabel("De-emphasis")).toHaveCount(0);
  await show(page, "rx.audio|iq_audio");
  await expect(plot(page)).toHaveAttribute("data-y-unit", "dB%");
  await expect.poll(async () => Number(await plot(page).getAttribute("data-x-max"))).toBeLessThan(41);
});

test("a PSK tone at the filter's offset has four constellation points on a square", async ({ page }) => {
  await open(page, "psk");
  await show(page, "rx.constellation|iq_constellation");
  const canvas = tile(page).locator("canvas");
  await expect(canvas).toHaveAttribute("data-points", "4096");
  await offset(page, "100 kHz");
  await expect(canvas).toHaveAttribute("data-clipped", "0");
  const radius = Number(await canvas.getAttribute("data-radius"));
  expect(radius).toBeGreaterThanOrEqual(1);
  expect(radius).toBeLessThan(2);

  // the dots stand in four places: the trace colour's pixels fill the four quadrants and leave the axes free
  await expect
    .poll(() =>
      canvas.evaluate((element: HTMLCanvasElement) => {
        const context = element.getContext("2d")!;
        const { width, height } = element;
        const data = context.getImageData(0, 0, width, height).data;
        const quadrants = new Set<string>();
        for (let y = 0; y < height; y += 1) {
          for (let x = 0; x < width; x += 1) {
            const at = (y * width + x) * 4;
            const blue = data[at + 2] > 150 && data[at] < 80 && data[at + 3] > 200;
            if (blue) {
              quadrants.add(`${x > width / 2}${y > height / 2}`);
            }
          }
        }
        return quadrants.size;
      }),
    )
    .toBe(4);
});

test("the CCDF tells a constant envelope from noise, which lies on the Gaussian curve", async ({ page }) => {
  await open(page, "fm");
  await show(page, "rx.ccdf|iq_ccdf");
  const read = async (label: string): Promise<number> => parseFloat(await tile(page).locator(`[data-result="${label}"] .num`).innerText());
  await expect(plot(page)).toHaveAttribute("data-series", "2");
  await expect.poll(() => read("Peak / average")).toBeLessThan(2);
  //SHOT ccdf_fm
  await offset(page, "-300 kHz");
  const box = page.getByRole("group", { name: "Traces" }).getByLabel("Filter bandwidth");
  await box.fill("100 kHz");
  await box.press("Enter");
  await expect.poll(() => read("10 %")).toBeCloseTo(3.6, 0);
  //SHOT ccdf_noise
});

test("an IQ field shows the whole value it holds", async ({ page }) => {
  await open(page, "am");
  await openGroup(page, "Traces", card(page, address));
  const box = page.getByRole("group", { name: "Traces" }).getByLabel("Filter offset");
  await box.fill("1.2345 kHz");
  await box.press("Enter");
  await expect(box).toHaveValue("1.2345");
});

test("a refused IQ value is named by its label", async ({ page }) => {
  await open(page, "am");
  await openGroup(page, "Traces", card(page, address));
  const group = page.getByRole("group", { name: "Traces" });
  await group.getByLabel("Demodulation").selectOption("fm");
  await group.getByLabel("Post high-pass").fill("-1 kHz");
  await group.getByLabel("Post high-pass").press("Enter");
  await expect(group.getByRole("alert")).toHaveText("negative");
});

test("the CCDF levels shown are the server's", async ({ page }) => {
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    server.onMessage((message) => {
      if (typeof message === "string") {
        socket.send(message);
        return;
      }
      const length = message.readUInt32LE(0);
      const header = JSON.parse(message.subarray(4, 4 + length).toString());
      if (header.info?.["ccdf.average"] !== undefined) {
        header.info["ccdf.level_10"] = 12.34;
        delete header.info["ccdf.level_1"];
      }
      const head = Buffer.from(JSON.stringify(header));
      const prefix = Buffer.alloc(4);
      prefix.writeUInt32LE(head.length);
      socket.send(Buffer.concat([prefix, head, Buffer.alloc((4 - (head.length % 4)) % 4), message.subarray(4 + length + ((4 - (length % 4)) % 4))]));
    });
  });
  await open(page, "fm");
  await show(page, "rx.ccdf|iq_ccdf");
  await expect(tile(page).locator('[data-result="10 %"] .num')).toHaveText("12.34 dB");
  await expect(tile(page).locator('[data-result="1 %"] .num')).toHaveText("–");
});
