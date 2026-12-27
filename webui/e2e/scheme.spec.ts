import { expect, test } from "@playwright/test";
import { openSim } from "./helpers";

test("the Settings menu switches the scheme and the choice survives a reload", async ({ page }) => {
  await page.emulateMedia({ colorScheme: "dark" });
  await openSim(page);
  const settings = page.getByRole("button", { name: "Settings ▾" });
  await settings.click();
  const scheme = (name: string) => page.getByRole("group", { name: "Colour scheme" }).getByRole("button", { name, exact: true });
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
  await scheme("Light").click();
  await page.reload();
  await expect(page.locator("html")).toHaveAttribute("data-scheme", "light");
  await settings.click();
  await expect(scheme("Light")).toHaveAttribute("aria-pressed", "true");
});