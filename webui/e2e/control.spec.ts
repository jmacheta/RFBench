import { expect, test, type Page } from "@playwright/test";
import { card, openGroup, openSim, rpc } from "./helpers";

// Control per device session (doc/webui.md#workspace): the device rail holds one card per device of the tab, and its
// control button, Run/Stop and Single act on that card's device, whatever the focus is.
// Every wait stays within 10 s (playwright.config.ts).

test.use({ viewport: { width: 1920, height: 1080 } });
test.setTimeout(30_000);

const tiles = (page: Page) => page.locator("section.tile");

/** The value of the RBW read through the protocol. */
async function rbwOf(page: Page, device: string): Promise<unknown> {
  const { values } = await rpc(page, "device.read", { device, ids: [], refresh: false });
  return values[Object.keys(values).find((id) => /(^|\.)rbw$/.test(id)) as string];
}

/** Turns RBW auto off and writes an RBW from the card of one device. */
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

test("two tiles of one device: take control from the card, write RBW there, both tiles follow", async ({ page }) => {
  await openSim(page);
  await page.getByRole("button", { name: "Preset 2 side by side" }).click();
  await expect(tiles(page)).toHaveCount(2);
  await tiles(page).nth(1).click();
  const scope = card(page, "sim:analyzer");
  await scope.getByRole("button", { name: "Take control" }).click();
  await expect(scope.getByRole("button", { name: "Release control" })).toBeVisible();
  await expect(page.locator("section.tile .in-control")).toHaveCount(2);
  await writeRbw(page, "sim:analyzer", "3000");
  await expect(scope.getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
  await tiles(page).nth(0).click();
  await expect(scope.getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
  // RBW auto goes back on: the sim is shared with the other specs.
  await scope.getByLabel("RBW auto").click();
  await expect(scope.getByLabel("RBW auto")).toBeChecked();
  await scope.getByRole("button", { name: "Release control" }).click();
  await expect(page.locator("section.tile .in-control")).toHaveCount(0);
});

test("a mixed tab: the ring follows the focused tile and control stays on its card", async ({ page }) => {
  // Two devices of their own, so no leftover session shares their addresses with an earlier test's; the page is on the
  // site so that its socket can open them.
  await page.goto("/");
  const first = (await rpc(page, "device.open", { address: "sim:analyzer?seed=2" })).device as string;
  const second = (await rpc(page, "device.open", { address: "sim:analyzer?seed=3" })).device as string;
  try {
    await page.goto(`/#/device/${first}`);
    await expect(tiles(page)).toHaveCount(1);
    await page.getByRole("button", { name: "Preset 2 side by side" }).click();
    await page.getByLabel("Device of tile 2").focus();
    await page.getByLabel("Device of tile 2").selectOption("sim:analyzer?seed=3");
    await expect(page.getByLabel("View of tile 2")).toHaveValue("spectrum|waterfall");
    // The two devices of the tab have two cards; the ring sits on the card of the focused tile.
    await expect(page.locator(".card")).toHaveCount(2);
    await tiles(page).nth(1).click();
    await expect(tiles(page).nth(1)).toHaveAttribute("data-focused", "true");
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", second);
    await card(page, "sim:analyzer?seed=3").getByRole("button", { name: "Take control" }).click();
    await expect(card(page, "sim:analyzer?seed=3").getByRole("button", { name: "Release control" })).toBeVisible();
    await expect(tiles(page).nth(1).locator(".in-control")).toHaveCount(1);
    await expect(tiles(page).nth(0).locator(".in-control")).toHaveCount(0);
    const before = await rbwOf(page, first);
    await writeRbw(page, "sim:analyzer?seed=3", "3000");
    await expect(card(page, "sim:analyzer?seed=3").getByLabel("RBW", { exact: true })).toHaveValue("3 kHz");
    expect(await rbwOf(page, second)).toBe(3000);
    expect(await rbwOf(page, first)).toBe(before);
    await page.screenshot({ path: "test-results/control-tile2-in-control-1920x1080.png" });
    await openGroup(page, "Frequency", card(page, "sim:analyzer?seed=3"));
    await page.screenshot({ path: "test-results/control-tile2-frequency-1920x1080.png" });
    // The first device's card is free: its fields stay read-only.
    await openGroup(page, "Frequency", card(page, "sim:analyzer?seed=2"));
    await expect(card(page, "sim:analyzer?seed=2").getByLabel("Center", { exact: true })).toBeDisabled();
    await tiles(page).nth(0).click();
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", first);
    await expect(card(page, "sim:analyzer?seed=2").getByRole("button", { name: "Take control" })).toBeVisible();
    await page.keyboard.press("Alt+2");
    await expect(page.locator(".card.rung")).toHaveAttribute("data-device", second);
    await card(page, "sim:analyzer?seed=3").getByRole("button", { name: "Release control" }).click();
  } finally {
    await rpc(page, "device.close", { device: first });
    await rpc(page, "device.close", { device: second });
  }
});