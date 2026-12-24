import { expect, test } from "@playwright/test";
import { openSim } from "./helpers";

// The colour scheme switch: the Settings menu of the top bar holds the Auto/Light/Dark choice, Auto follows the system
// preference and a choice is kept in localStorage. Every wait stays within 10 s (playwright.config.ts).

test("the Settings menu switches the scheme and the choice survives a reload", async ({ page }) => {
  await page.emulateMedia({ colorScheme: "dark" });
  await openSim(page);
  const settings = page.getByRole("button", { name: "Settings ▾" });
  await settings.click();
  const scheme = (name: string) => page.getByRole("group", { name: "Colour scheme" }).getByRole("button", { name, exact: true });
  // Auto follows the system preference until a choice is made.
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await expect(scheme("Auto")).toHaveAttribute("aria-pressed", "true");
  await scheme("Light").click();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await expect(scheme("Light")).toHaveAttribute("aria-pressed", "true");
  await expect(scheme("Auto")).toHaveAttribute("aria-pressed", "false");
  await scheme("Dark").click();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await scheme("Auto").click(); // Auto again, following the system
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "dark");
  await scheme("Light").click(); // a choice is stored for the next load
  await page.reload();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await settings.click();
  await expect(scheme("Light")).toHaveAttribute("aria-pressed", "true");
});