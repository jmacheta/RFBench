import { expect, test } from "@playwright/test";
import { boxOf, openAndTakeControl, openGroup } from "./helpers";

// The webServer's rfb loads every plugin next to it, so discovery may list real devices too; only the sim rows are
// asserted (as the server tests do). Every wait stays within 15 s.

test("a span write moves the x axis to the new window and the plot ends fresh", async ({ page }) => {
  await openAndTakeControl(page);
  // RBW auto goes back on so the sweeps of this test stay short whatever an earlier spec left RBW at; it lives in
  // Bandwidth (doc/plan.md#p5l).
  await openGroup(page, "Bandwidth");
  const rbwAuto = page.getByLabel("RBW auto");
  if (!(await rbwAuto.isChecked())) {
    await rbwAuto.click();
  }
  // The center goes back to the sim's default (98 MHz) whatever an earlier spec left it at, so the window is 88–108 MHz.
  await openGroup(page, "Frequency");
  const center = page.getByLabel("Center", { exact: true });
  await center.fill("98M");
  await center.press("Enter");
  const plot = page.locator('[data-stream="spectrum"]');
  // A plot appears within 10 s: the schema renders it and the first frame fills it.
  await expect(plot).toBeVisible({ timeout: 10_000 });
  // The sim's default window is 88–108 MHz; the Hz axis scales to MHz (doc/plugins/sim.md).
  await expect(plot).toHaveAttribute("data-x-min", "88", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "108", { timeout: 10_000 });
  const span = page.getByLabel("Span", { exact: true });
  await span.fill("40000000");
  await span.press("Enter");
  // The write changes the window to 78–118 MHz; the next frame carries the new span on the axis.
  await expect(plot).toHaveAttribute("data-x-min", "78", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-x-max", "118", { timeout: 10_000 });
  // Frames older than the write are greyed until one with its settings sequence arrives; this one is that frame.
  await expect(plot).toHaveAttribute("data-stale", "false");
});

test("an 8 s sweep shows the busy countdown and it decreases", async ({ page }) => {
  await openAndTakeControl(page);
  // The sweep time field is read-only while its auto switch is on, so auto goes off first; both live in Sweep
  // (doc/plan.md#p5l).
  await openGroup(page, "Sweep");
  const auto = page.getByLabel("Sweep time auto");
  await expect(auto).toBeChecked();
  await auto.click();
  const sweepTime = page.getByLabel("Sweep time", { exact: true });
  await sweepTime.fill("8");
  await sweepTime.press("Enter");
  // A sweep over 2 s makes the sim report busy until its end (doc/plugins/sim.md); the card's status strip shows it.
  const status = page.getByRole("status", { name: "Operation status" });
  await expect(status).toContainText(/busy until \d{2}:\d{2}:\d{2} \(\d+ s\)/, { timeout: 10_000 });
  // The countdown decreases: the seconds left drop within a couple of ticks.
  const left = async (): Promise<number> => Number(/\((\d+) s\)/.exec((await status.textContent()) ?? "")?.[1] ?? NaN);
  const before = await left();
  await expect.poll(left, { timeout: 5_000 }).toBeLessThan(before);
  // Auto goes back on so the device keeps its fast sweeps for the tests that follow.
  await auto.click();
});

test("fixes the y axis to the display range, follows a ref_level write and Autoscale releases it", async ({ page }) => {
  await openAndTakeControl(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  // The sim's defaults: reference level −20 dBm, display range 100 dB, so the axis is −120…−20 (doc/plugins/sim.md).
  await expect(plot).toHaveAttribute("data-y-min", "-120", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-y-max", "-20");
  // A write of ref_level moves the axis with it (doc/webui.md#screens); the field lives in Amplitude (doc/plan.md#p5l).
  await openGroup(page, "Amplitude");
  const refLevel = page.getByLabel("Reference level", { exact: true });
  await refLevel.fill("0");
  await refLevel.press("Enter");
  await expect(plot).toHaveAttribute("data-y-min", "-100", { timeout: 10_000 });
  await expect(plot).toHaveAttribute("data-y-max", "0");
  // Autoscale lets uPlot scale to the data; unchecking restores the fixed axis.
  const autoscale = page.getByRole("checkbox", { name: "Autoscale" });
  await autoscale.check();
  await expect(plot).not.toHaveAttribute("data-y-min", "-100", { timeout: 10_000 });
  await autoscale.uncheck();
  await expect(plot).toHaveAttribute("data-y-min", "-100", { timeout: 10_000 });
});

test("a unit write moves the reference level unit and the y axis label with it", async ({ page }) => {
  await openAndTakeControl(page);
  const plot = page.locator('[data-stream="spectrum"]');
  await expect(plot).toBeVisible({ timeout: 10_000 });
  // The sim's default unit is dBm (doc/plugins/sim.md).
  await expect(plot).toHaveAttribute("data-y-unit", "dBm", { timeout: 10_000 });
  await openGroup(page, "Amplitude");
  const unit = page.getByLabel("Unit", { exact: true });
  const refLevel = page.getByLabel("Reference level", { exact: true });
  // The sim keeps its state across the specs of one server run; the test sets its own reference level.
  await refLevel.fill("-20");
  await refLevel.press("Enter");
  // The field splits into the value box and the unit column, with the readouts' minus sign (doc/webui.md#screens).
  await expect.poll(() => boxOf(page, "Reference level")).toEqual({ value: "−20", unit: "dBm" });
  await unit.selectOption("dBµV");
  // The write is a schema change: the device.schema event re-renders the field's unit and the converted reference
  // level, and the next frame carries dBµV on the y axis (device model §5 Units).
  await expect
    .poll(async () => boxOf(page, "Reference level"), { timeout: 10_000 })
    .toEqual({ value: "86,99", unit: "dBµV" });
  await expect(plot).toHaveAttribute("data-y-unit", "dBµV", { timeout: 10_000 });
  await unit.selectOption("dBm");
  await expect
    .poll(async () => boxOf(page, "Reference level"), { timeout: 10_000 })
    .toEqual({ value: "−20", unit: "dBm" });
  await expect(plot).toHaveAttribute("data-y-unit", "dBm", { timeout: 10_000 });
});