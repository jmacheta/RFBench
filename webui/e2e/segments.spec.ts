import { expect, test } from "@playwright/test";
import { card, openGroup, OwnServer } from "./helpers";

// A segmented VNA sweep, its table edited by hand.

const server = new OwnServer(19320);

test.use({ baseURL: server.base, viewport: { width: 1600, height: 1000 } });
test.beforeEach(() => server.start());
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

test("a segmented sweep takes the place of the window and its table is edited row by row", async ({ page }) => {
  const [device] = await server.open("sim:vna?speed=10");
  await page.goto(`/#/device/${device}`);
  const vna = card(page, "sim:vna?speed=10");
  await openGroup(page, "Sweep", vna);
  await vna.getByLabel("Sweep type").selectOption({ label: "Segments" });
  const cell = (row: number, column: string) => vna.getByLabel(`Segments row ${row} ${column}`, { exact: true });
  await expect(cell(2, "Start")).toHaveValue("2.2 GHz");
  await expect(cell(2, "IFBW")).toHaveValue("1 kHz");
  await expect(cell(1, "Level")).toHaveValue("−10");
  const plot = page.locator("section.tile").first().locator(".plot-canvas");
  const window = async (): Promise<number[]> => [Number(await plot.getAttribute("data-x-min")), Number(await plot.getAttribute("data-x-max"))];
  await expect.poll(() => window()).toEqual([1, 4]);
  //SHOT segments

  await cell(3, "Stop").fill("3.5 GHz");
  await cell(3, "Stop").press("Enter");
  await expect.poll(() => window()).toEqual([1, 3.5]);

  await vna.getByRole("button", { name: "Add Segments row" }).click();
  await expect(cell(4, "Start")).toHaveValue("3.5 GHz"); // a copy goes on above
  await expect(cell(4, "Stop")).toHaveValue("4.3 GHz");

  await cell(4, "Stop").fill("1 GHz");
  await cell(4, "Stop").press("Enter");
  await expect(vna.getByText("segment 4: the stop is not above the start")).toBeVisible();
  await expect(cell(4, "Stop")).toHaveValue("4.3 GHz");

  await vna.getByRole("button", { name: "Delete Segments row 1" }).click();
  await expect(cell(1, "Start")).toHaveValue("2.2 GHz");
  await expect(cell(4, "Start")).toHaveCount(0);
  await expect.poll(() => window()).toEqual([2.2, 4.3]);
  //SHOT segments2

  const frequency = vna.getByRole("button", { name: "Frequency", exact: true });
  await expect(frequency).toHaveCount(0); // nothing in it applies
  await vna.getByLabel("Sweep type").selectOption({ label: "Frequency" });
  await expect.poll(() => window()).toEqual([1.5, 3.5]);
  await expect(frequency).toBeVisible();
});
