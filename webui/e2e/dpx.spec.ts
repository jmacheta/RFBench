import { expect, test, type Page } from "@playwright/test";
import { openGroup, OwnServer, showRail } from "./helpers";

const server = new OwnServer(19220);
const address = "sim:analyzer";

test.beforeAll(() => server.start());
test.afterAll(() => server.stop());

async function setMode(page: Page, mode: string): Promise<void> {
  await showRail(page);
  await openGroup(page, "Setup");
  await page.getByLabel("Mode", { exact: true }).selectOption(mode);
}

/** An image that was painted has many. */
const colours = (page: Page, selector: string): Promise<number> =>
  page.locator(selector).first().evaluate((canvas: HTMLCanvasElement) => {
    const data = canvas.getContext("2d")!.getImageData(0, 0, canvas.width, canvas.height).data;
    return new Set(new Uint32Array(data.buffer)).size;
  });

test("DPX mode shows the persistence with its traces and markers and the spectrogram, and back", async ({ page }) => {
  const [id] = await server.open(address);
  await page.goto(`${server.base}/#/device/${id}`);
  await showRail(page);
  await setMode(page, "dpx");

  // the persistence over the spectrogram, chosen by the streams' shapes
  const view = (tile: number) => page.getByRole("combobox", { name: `View of tile ${tile}` });
  await expect(view(1)).toHaveValue("persistence|persistence");
  await expect(view(2)).toHaveValue("spectrogram|spectrogram");
  // a view and a stream of one name are said once
  await expect(view(1).locator("option:checked")).toHaveText("Persistence");
  await expect(view(2).locator("option:checked")).toHaveText("Spectrogram");
  const first = page.locator("[data-tile-id]").first();
  await expect(first.locator("[data-heatmap]")).toHaveAttribute("data-heatmap", "101x51");
  await expect(first.locator(".legend")).toContainText("Trace 1");
  // The level axis is the bitmap's, and it is held.
  const plot = first.locator("[data-y-min]");
  await expect(plot).toHaveAttribute("data-y-min", "-100");
  await expect(plot).toHaveAttribute("data-y-max", "0");
  const spectrogram = page.locator("[data-tile-id]").nth(1).getByLabel("Colour scale maximum");
  await expect(spectrogram).toHaveValue(/\d/);
  const highest = Number((await spectrogram.inputValue()).replace("−", "-"));
  // The bitmap moves with the traces' level offset.
  await openGroup(page, "Amplitude");
  const offset = page.getByLabel("Level offset", { exact: true });
  await offset.fill("20");
  await offset.press("Enter");
  await expect(plot).toHaveAttribute("data-y-max", "20");
  // and so does the spectrogram's scale, which the server does not correct
  await expect.poll(async () => Number((await spectrogram.inputValue()).replace("−", "-"))).toBe(highest + 20);
  await offset.fill("0");
  await offset.press("Enter");
  await expect(plot).toHaveAttribute("data-y-max", "0");
  await expect(page.locator("canvas[data-spectrogram]")).toHaveAttribute("data-rows", "20");
  await expect.poll(() => colours(page, "canvas[data-spectrogram]")).toBeGreaterThan(5);

  // Escape closes the chip, then the rail.
  await page.keyboard.press("Escape");
  await page.keyboard.press("Escape");
  await first.locator(".u-over").click({ button: "right", position: { x: 200, y: 50 } });
  await page.getByRole("menuitem", { name: "Add marker here" }).click();
  await expect(first.locator(".rocorner")).toContainText("M1");

  // The user's colour scale goes before the held one and stays over a reload; Auto drops it.
  const top = first.getByLabel("Colour scale maximum");
  await top.fill("5000");
  await top.press("Enter");
  await page.reload();
  await expect(first.getByLabel("Colour scale maximum")).toHaveValue("5000");
  await first.getByRole("button", { name: "Auto" }).click();
  await expect(first.getByLabel("Colour scale maximum")).not.toHaveValue("5000");

  // The traces and markers chips know the trace stream only.
  await showRail(page);
  await openGroup(page, "Traces");
  await expect(page.getByLabel("Stream of the traces, markers and measurements")).toHaveCount(0);

  await setMode(page, "analyzer");
  await expect(view(1)).toHaveValue("spectrum|trace");
  await expect(page.locator("[data-heatmap]")).toHaveCount(0);
});
