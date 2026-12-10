import { expect, test, type Page } from "@playwright/test";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do). Every wait stays within 10 s (playwright.config.ts).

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
async function openAndTakeControl(page: Page): Promise<void> {
  await openSim(page);
  await page.getByRole("button", { name: "Take control" }).click();
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
}

test("coerces an RBW outside the ladder and shows the coerced value and outcome", async ({ page }) => {
  await openAndTakeControl(page);
  const auto = page.getByLabel("RBW auto");
  const rbw = page.getByLabel("RBW", { exact: true });
  // The RBW control is read-only while its auto switch is on (doc/webui.md#screens), so the test turns auto off first.
  await expect(auto).toBeChecked();
  await expect(rbw).toBeDisabled();
  await auto.click();
  await expect(rbw).toBeEnabled();
  await rbw.fill("4000");
  await rbw.press("Enter");
  // The sim coerces 4 kHz to the nearest ladder step, 3 kHz, and the response carries the outcome.
  await expect(rbw).toHaveValue("3000");
  await expect(page.getByText(/coerced/)).toBeVisible();
});

test("runs self_test, shows its progress and ends it as cancelled", async ({ page }) => {
  await openAndTakeControl(page);
  await page.getByRole("button", { name: "Self test" }).click();
  await expect(page.getByRole("progressbar")).toBeVisible();
  await expect(page.getByText(/self test/)).toBeVisible();
  await page.getByRole("button", { name: "Cancel" }).click();
  await expect(page.getByText(/cancelled/i)).toBeVisible();
});

test("rebuilds the panel on a mode change and back", async ({ page }) => {
  await openAndTakeControl(page);
  const mode = page.getByLabel("Mode", { exact: true });
  await mode.selectOption("iq");
  // An iq-only parameter appears and an analyzer-only one disappears.
  await expect(page.getByLabel("Sample rate", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Start", { exact: true })).toHaveCount(0);
  await mode.selectOption("analyzer");
  await expect(page.getByLabel("Start", { exact: true })).toBeVisible();
  await expect(page.getByLabel("Sample rate", { exact: true })).toHaveCount(0);
});

test("a second context sees the first's changes, is read-only and cannot take control", async ({ browser }) => {
  const contextA = await browser.newContext();
  const pageA = await contextA.newPage();
  await openAndTakeControl(pageA);

  const contextB = await browser.newContext();
  const pageB = await contextB.newPage();
  // The device id is the first one the server assigned; both contexts land on the same open device.
  await pageB.goto("/#/device/d1");
  // The tone frequency exists in every mode, so this test does not depend on the mode another test left behind.
  const toneB = pageB.getByLabel("Tone frequency", { exact: true });
  await expect(toneB).toBeVisible();
  // Without control the fields are read-only and the panel offers "Take control".
  await expect(toneB).toBeDisabled();
  await expect(pageB.getByRole("button", { name: "Take control" })).toBeVisible();
  await pageB.getByRole("button", { name: "Take control" }).click();
  // The busy error names the holder while the first context holds control.
  await expect(pageB.getByRole("alert")).toContainText(/controlled by/);

  // A change made by the first context reaches the second within 5 s.
  const toneA = pageA.getByLabel("Tone frequency", { exact: true });
  await toneA.fill("101000000");
  await toneA.press("Enter");
  await expect(toneB).toHaveValue("101000000", { timeout: 5000 });

  await contextA.close();
  await contextB.close();
});

test("control survives leaving and re-entering the device screen", async ({ page }) => {
  await openAndTakeControl(page);
  // Leaving unwatches but does not release control; the server sends no device.control when watching again.
  await page.getByRole("link", { name: "All devices" }).click();
  await expect(page.getByRole("button", { name: "Discover" })).toBeVisible();
  await page.getByRole("link", { name: "d1", exact: true }).click();
  await expect(page).toHaveURL(/#\/device\//);
  // The panel bootstraps the holder from devices.list, so this client is still the controller and stays writable.
  await expect(page.getByRole("button", { name: "Release control" })).toBeVisible();
  await expect(page.getByRole("button", { name: "Take control" })).toHaveCount(0);
});