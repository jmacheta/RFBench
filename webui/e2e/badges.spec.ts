import { expect, test as base, type Page } from "@playwright/test";
import { openAndTakeControl, openGroup, OwnServer } from "./helpers";

// Q17: the sim's overloaded frames show the OVLD badge in the plot's top-left corner and it clears when clean again;
// the input warning shows the INPUT (near) or INPUT MAX (over) badge beside it (doc/webui.md#screens,
// doc/measurement.md#input-warning). The sim's maximum safe input is +20 dBm (sim.md), its frames overload while the
// tone stands more than 10 dB above the reference level. The spec runs its own server; every test fails on a console
// error, a page error or an error banner.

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

/**
 * Writes one field of the device card through its chip and puts the rail aside again, so the plot stands free.
 *
 * @param page the page to drive
 * @param chip the chip's label, e.g. "Setup"
 * @param label the field's accessible name, e.g. "Tone level"
 * @param value the text to send
 */
async function writeField(page: Page, chip: string, label: string, value: string): Promise<void> {
  await openGroup(page, chip);
  const field = page.getByLabel(label, { exact: true });
  await field.fill(value);
  await field.press("Enter");
  await page.keyboard.press("Escape"); // the chip closes first
  if ((await page.locator(".rail").count()) > 0) {
    await page.keyboard.press("Escape"); // then the rail stands aside: the plots show
  }
}

test("the sim's overloaded frames show the OVLD badge and it clears when clean", async ({ page }) => {
  await openAndTakeControl(page);
  const ovld = page.getByTestId("ovld-badge");
  await expect(ovld).toHaveCount(0); // the default tone −40 dBm stands below the −20 dBm reference level + 10 dB

  // The tone 20 dB above the reference level overloads the frames (sim.md); the badge names the device.
  await writeField(page, "Setup", "Tone level", "0");
  await expect(ovld).toBeVisible();
  await expect(ovld).toHaveAttribute("title", /reports an overloaded input$/);
  await page.screenshot({ path: "test-results/q17-ovld.png" });

  // The tone back at −40 dBm: the badge clears 1 s after the last overloaded frame.
  await writeField(page, "Setup", "Tone level", "-40");
  await expect(ovld).toHaveCount(0);
});

test("the input warning shows the INPUT and the INPUT MAX badges", async ({ page }) => {
  await openAndTakeControl(page);
  const input = page.getByTestId("input-badge");
  await expect(input).toHaveCount(0);

  // The reference level goes up so the tone stays below it + 10 dB: no OVLD badge in these states.
  await writeField(page, "Amplitude", "Reference level", "40");

  // A tone at 12 dBm reads ≈ 12 dBm on the frame: within 10 dB below the +20 dBm maximum — `near`, amber.
  await writeField(page, "Setup", "Tone level", "12");
  await expect(input).toBeVisible();
  await expect(input).toHaveAttribute("data-state", "near");
  await expect(input).toHaveText("INPUT");
  await expect(input).toHaveAttribute("title", /Input 12 dBm, maximum 20 dBm/);
  await page.screenshot({ path: "test-results/q17-input-near.png" });

  // A tone at 25 dBm stands at or above the maximum — `over`, red.
  await writeField(page, "Setup", "Tone level", "25");
  await expect(input).toHaveAttribute("data-state", "over");
  await expect(input).toHaveText("INPUT MAX");
  await expect(page.getByTestId("ovld-badge")).toHaveCount(0); // 25 dBm stays below the +40 dBm reference + 10 dB
  await page.screenshot({ path: "test-results/q17-input-over.png" });

  // The tone back down: the badge clears 1 s after the last warned frame.
  await writeField(page, "Setup", "Tone level", "-40");
  await expect(input).toHaveCount(0);
});