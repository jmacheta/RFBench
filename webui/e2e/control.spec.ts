import { expect, test, type Page } from "@playwright/test";
import { applyPreset, boxOf, card, openGroup, openSim, pickTileDevice, showRail, rpc } from "./helpers";

// A tile press hides the rail, so the specs show it again (☰) before they touch a card.

test.use({ viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);

const tiles = (page: Page) => page.locator("section.tile");

async function rbwOf(page: Page, device: string): Promise<unknown> {
  const { values } = await rpc(page, "device.read", { device, ids: [], refresh: false });
  return values[Object.keys(values).find((id) => /(^|\.)rbw$/.test(id)) as string];
}

async function writeRbw(page: Page, address: string, text: string): Promise<void> {
  const scope = card(page, address);
  await openGroup(page, "Bandwidth", scope);
  const auto = scope.getByLabel("RBW auto");
  if (await auto.isChecked()) {
    await auto.click();
  }
  const rbw = scope.getByLabel("RBW", { exact: true });
  await rbw.fill(text);
  await rbw.press("Enter");
}

test("two tiles of one device: write RBW on the card, both tiles follow", async ({ page }) => {
  await openSim(page);
  await applyPreset(page, "2 side by side");
  await expect(tiles(page)).toHaveCount(2);
  await tiles(page).nth(1).click();
  await showRail(page);
  const scope = card(page, "sim:analyzer");
  await writeRbw(page, "sim:analyzer", "3000 Hz");
  await expect.poll(() => boxOf(page, "RBW", scope)).toEqual({ value: "3", unit: "kHz" });
  await tiles(page).nth(0).click();
  await showRail(page);
  await expect.poll(() => boxOf(page, "RBW", scope)).toEqual({ value: "3", unit: "kHz" });
  // the sim is shared with the other specs
  await scope.getByLabel("RBW auto").click();
  await expect(scope.getByLabel("RBW auto")).toBeChecked();
});

test("a mixed tab: the ring follows the focused tile and a write stays on its card", async ({ page }) => {
  // Two devices of their own, so that no leftover session shares their addresses with an earlier test's.
  await page.goto("/");
  const first = (await rpc(page, "device.open", { address: "sim:analyzer?seed=2" })).device as string;
  const second = (await rpc(page, "device.open", { address: "sim:analyzer?seed=3" })).device as string;
  try {
    await page.goto(`/#/device/${first}`);
    await expect(tiles(page)).toHaveCount(1);
    await applyPreset(page, "2 side by side");
    await pickTileDevice(page, 2, "sim:analyzer?seed=3");
    await expect(page.getByLabel("View of tile 2")).toHaveValue("spectrum|waterfall");
    await showRail(page);
    await expect(card(page, "sim:analyzer?seed=2")).toBeVisible();
    await expect(card(page, "sim:analyzer?seed=3")).toBeVisible();
    await tiles(page).nth(1).click();
    await expect(tiles(page).nth(1)).toHaveAttribute("data-focused", "true");
    await showRail(page);
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", second);
    const before = await rbwOf(page, first);
    await writeRbw(page, "sim:analyzer?seed=3", "3000 Hz");
    await expect.poll(() => boxOf(page, "RBW", card(page, "sim:analyzer?seed=3"))).toEqual({ value: "3", unit: "kHz" });
    await expect.poll(() => rbwOf(page, second)).toBe(3000);
    expect(await rbwOf(page, first)).toBe(before);
    await page.screenshot({ path: "test-results/control-tile2-1920x1080.png" });
    await openGroup(page, "Frequency", card(page, "sim:analyzer?seed=3"));
    await page.screenshot({ path: "test-results/control-tile2-frequency-1920x1080.png" });
    await tiles(page).nth(0).click();
    await showRail(page);
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", first);
    await page.keyboard.press("Alt+2"); // the keyboard does not hide the rail
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", second);
  } finally {
    await rpc(page, "device.close", { device: first, force: true });
    await rpc(page, "device.close", { device: second, force: true });
  }
});