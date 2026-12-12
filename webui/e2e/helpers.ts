import { expect, type Page } from "@playwright/test";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).

/**
 * Opens the sim analyzer from the Devices screen and lands on its device screen.
 *
 * @param page the page to drive
 */
export async function openSim(page: Page): Promise<void> {
  await page.goto("/");
  // Discovery runs on its own while the list is shown (doc/plan.md#p5n), so the specs never click a button.
  // The discovered devices table only: an earlier spec may leave the sim open, and its "Open devices" row would
  // otherwise match the same filter and break the strict mode.
  const discovered = page.getByRole("table").filter({ hasText: "Discovered devices" });
  const row = discovered.getByRole("row").filter({ hasText: "sim:analyzer" });
  await row.getByRole("button", { name: "Open sim:analyzer" }).click();
  await expect(page).toHaveURL(/#\/device\//);
}

/**
 * Opens the sim analyzer and takes control of it.
 *
 * @param page the page to drive
 */
export async function openAndTakeControl(page: Page): Promise<void> {
  await openSim(page);
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
}

/**
 * Opens a softkey group (or the Details pane) on the device screen, so that a spec can touch its fields; a group that
 * is already open stays open, because pressing its key again would close it.
 *
 * @param page the page to drive
 * @param name the key's label, e.g. "Frequency", "Sweep" or "Details"
 */
export async function openGroup(page: Page, name: string): Promise<void> {
  const key = page.getByRole("button", { name, exact: true });
  if ((await key.getAttribute("aria-pressed")) !== "true") {
    await key.click();
  }
}

/**
 * Shows the waterfall: the "2 stacked" preset puts the trace over its waterfall.
 *
 * @param page the page to drive
 */
export async function showWaterfall(page: Page): Promise<void> {
  await page.getByRole("button", { name: "Preset 2 stacked" }).click();
}

/**
 * Hides the waterfall: the "1" preset leaves the single trace tile.
 *
 * @param page the page to drive
 */
export async function hideWaterfall(page: Page): Promise<void> {
  await page.getByRole("button", { name: "Preset 1", exact: true }).click();
}
