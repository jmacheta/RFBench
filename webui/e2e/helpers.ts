import { expect, type Page } from "@playwright/test";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do).

/**
 * Opens the sim analyzer from the Devices screen and lands on its device screen.
 *
 * @param page the page to drive
 */
async function openSim(page: Page): Promise<void> {
  await page.goto("/");
  await page.getByRole("button", { name: "Discover" }).click();
  const row = page.getByRole("row").filter({ hasText: "sim:analyzer" });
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