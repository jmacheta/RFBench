import { expect, test as base, type Page } from "@playwright/test";
import { openSim, openGroup, OwnServer } from "./helpers";

// The sim's maximum safe input is +20 dBm; its frames overload while the tone stands more than 10 dB above the reference
// level.

const server = new OwnServer(18950);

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
      await expect(page.locator('[role="alert"]')).toHaveCount(0);
    },
    { auto: true },
  ],
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
test.setTimeout(60_000);
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

/** The rail is put aside again, so that the plot stands free. */
async function writeField(page: Page, chip: string, label: string, value: string): Promise<void> {
  await openGroup(page, chip);
  const field = page.getByLabel(label, { exact: true });
  await field.fill(value);
  await field.press("Enter");
  await page.keyboard.press("Escape"); // the chip closes first
  if ((await page.locator(".rail").count()) > 0) {
    await page.keyboard.press("Escape"); // then the rail
  }
}

test("the sim's overloaded frames show the OVLD badge and it clears when clean", async ({ page }) => {
  await openSim(page);
  const ovld = page.getByTestId("ovld-badge");
  await expect(ovld).toHaveCount(0); // the tone at −40 dBm stands below the −20 dBm reference level + 10 dB

  await writeField(page, "Setup", "Tone level", "0");
  await expect(ovld).toBeVisible();
  await expect(ovld).toHaveAttribute("title", /reports an overloaded input$/);
  await page.screenshot({ path: "test-results/ovld.png" });

  await writeField(page, "Setup", "Tone level", "-40");
  await expect(ovld).toHaveCount(0);
});

test("the input warning shows the INPUT and the INPUT MAX badges", async ({ page }) => {
  await openSim(page);
  const input = page.getByTestId("input-badge");
  await expect(input).toHaveCount(0);

  await writeField(page, "Amplitude", "Reference level", "40");

  // within 10 dB below the maximum
  await writeField(page, "Setup", "Tone level", "12");
  await expect(input).toBeVisible();
  await expect(input).toHaveAttribute("data-state", "near");
  await expect(input).toHaveText("INPUT");
  await expect(input).toHaveAttribute("title", /Input 12 dBm, maximum 20 dBm/);
  await page.screenshot({ path: "test-results/input-near.png" });

  // above the maximum
  await writeField(page, "Setup", "Tone level", "25");
  await expect(input).toHaveAttribute("data-state", "over");
  await expect(input).toHaveText("INPUT MAX");
  await expect(page.getByTestId("ovld-badge")).toHaveCount(0); // 25 dBm stays below the +40 dBm reference + 10 dB
  await page.screenshot({ path: "test-results/input-over.png" });

  await writeField(page, "Setup", "Tone level", "-40");
  await expect(input).toHaveCount(0);
});