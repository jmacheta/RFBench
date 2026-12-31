import { expect, test as base, type Page } from "@playwright/test";
import { card, limitColorsAt, OwnServer, pixelOf, showRail } from "./helpers";

const server = new OwnServer(18970);
const address = "sim:analyzer";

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
test.beforeEach(async () => {
  await server.start();
});
test.afterEach(async ({ page }) => {
  await page.goto("about:blank");
  await server.stop();
});

async function openLimits(page: Page, opened = address): Promise<string> {
  const [device] = await server.open(opened);
  await page.goto(`/#/device/${device}`);
  await showRail(page);
  await card(page, opened).getByRole("button", { name: "Measure", exact: true }).click();
  await expect(page.getByRole("group", { name: "Measure" })).toBeVisible();
  await page.getByTestId("limit-lines").locator(".shexpand").click();
  return device;
}

const badge = (page: Page) => page.getByTestId("limit-badge").first();
const sect = (page: Page, id: string) => page.getByTestId("limit-lines").locator(`.sect[data-limit="${id}"]`);

async function setPoint(page: Page, id: string, point: number, which: "x" | "y", text: string): Promise<void> {
  const input = page.getByLabel(`${id} point ${point} ${which}`);
  await input.fill(text);
  await input.press("Enter");
}

/** One more with a drawn limit line. */
const seriesCount = (page: Page) => page.locator(".plot-canvas").first().getAttribute("data-series").then(Number);

/** It stops rising when the device's run stops. */
const sweepOf = async (page: Page): Promise<number> =>
  Number(/sweep (\d+)/.exec((await page.getByTestId("trace-provenance").first().textContent()) ?? "")?.[1] ?? 0);

test("an added line fails under the tone, passes above it, and is drawn on the plot", async ({ page }) => {
  await openLimits(page);
  const before = await seriesCount(page);
  await page.getByTestId("add-limit").click();
  await expect(sect(page, "L1")).toBeVisible();
  // The new line spans the window ten dB above the tone, so everything is below it.
  await expect(badge(page)).toHaveText("PASS");
  await expect(badge(page)).toHaveAttribute("data-passed", "true");
  await expect.poll(() => seriesCount(page)).toBe(before + 1); // the line is drawn beside the trace
  await expect(page.getByTestId("limits-corner").first()).toContainText("Limits");
  // The tone (100 MHz, −40 dBm) is above a −50 dBm line.
  await sect(page, "L1").locator(".shexpand").click();
  await expect(page.getByLabel("L1 point 1 y")).toHaveValue(/^[-−]30(\.0*)?$/);
  await setPoint(page, "L1", 1, "y", "-50");
  await setPoint(page, "L1", 2, "y", "-50");
  await expect(badge(page)).toHaveText("FAIL");
  await expect(badge(page)).toHaveAttribute("data-passed", "false");
  const margin = page.getByTestId("limits-corner").first().locator(".num");
  await expect
    .poll(async () => Number.parseFloat(((await margin.textContent()) ?? "").replaceAll("−", "-")))
    .toBeLessThan(0);
  await setPoint(page, "L1", 1, "y", "-30");
  await setPoint(page, "L1", 2, "y", "-30");
  await expect(badge(page)).toHaveText("PASS");
});

test("a CSV file imported through the chip becomes a drawn line with the server's verdict", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("import-limits").setInputFiles({
    name: "mask.csv",
    mimeType: "text/csv",
    buffer: Buffer.from("# unit=dBm interp=lin kind=upper\nx,y\n88000000,-60\n108000000,-60\n"),
  });
  await expect(sect(page, "L1")).toBeVisible();
  await expect(sect(page, "L1").locator(".st")).toContainText("Upper · T1 · dBm · 2 points");
  await expect(badge(page)).toHaveText("FAIL"); // the tone is above the −60 dBm line
  await expect(page.getByTestId("limits-corner").first()).toBeVisible();
});

test("each piece of a line has the colour of its state, which holds still in the noise", async ({ page }) => {
  await openLimits(page);
  // Far above the noise, 4 dB above the −40 dBm tone, and far below the noise.
  await page.getByTestId("import-limits").setInputFiles({
    name: "mask.csv",
    mimeType: "text/csv",
    buffer: Buffer.from("# unit=dBm interp=lin kind=upper\nx,y\n88000000,-30\n98000000,-30\n98000000,-36\n102000000,-36\n102000000,-120\n108000000,-120\n"),
  });
  const plot = page.locator(".plot-canvas").first();
  await expect.poll(async () => (await plot.getAttribute("data-limit-states"))?.split(",").filter((_, at) => at % 2 === 0)).toEqual(["pass", "close", "fail"]);
  const states = await plot.evaluate(
    (element) =>
      new Promise<string[]>((resolve) => {
        const seen = new Set([element.getAttribute("data-limit-states")!]);
        const observer = new MutationObserver(() => seen.add(element.getAttribute("data-limit-states")!));
        observer.observe(element, { attributeFilter: ["data-limit-states"] });
        setTimeout(() => {
          observer.disconnect();
          resolve([...seen]);
        }, 3000);
      }),
  );
  expect(states).toHaveLength(1);
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    for (const [x, y, state] of [[93, -30, "pass"], [101, -36, "close"], [105, -120, "fail"]] as const) {
      await expect.poll(async () => limitColorsAt(plot, await pixelOf(plot, x, y)), `${scheme} at ${x} MHz`).toContain(state);
    }
    await page.screenshot({ path: `test-results/limit-colours-${scheme}.png` });
  }
});

test("stop on fail stops the continuous run when a frame fails", async ({ page }) => {
  await openLimits(page);
  const held = card(page, address);
  await expect(held.getByRole("button", { name: "Stop", exact: true })).toBeVisible();
  await page.getByTestId("stop-on-fail").check();
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  await setPoint(page, "L1", 1, "y", "-50");
  await setPoint(page, "L1", 2, "y", "-50");
  await expect(badge(page)).toHaveText("FAIL");
  await expect(held.getByRole("button", { name: "Run", exact: true })).toBeVisible();
  await page.waitForTimeout(600); // the frame in flight, if any, still arrives
  const frozen = await sweepOf(page);
  await page.waitForTimeout(1000);
  expect(await sweepOf(page)).toBe(frozen);
});

test("a limit point's x shows in SI units and reads back what was typed", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  const x = page.getByLabel("L1 point 1 x");
  await expect(x).not.toHaveValue(/^\d{6,}$/); // not raw Hz
  await setPoint(page, "L1", 1, "x", "95M");
  await expect(x).toHaveValue("95");
  await expect(x.locator("xpath=following-sibling::span[1]")).toHaveText("MHz");
});

test("a limit in degrees or as a linear magnitude is sent as typed", async ({ page }) => {
  const sent: string[] = [];
  page.on("websocket", (socket) => socket.on("framesent", (frame) => sent.push(String(frame.payload))));
  await openLimits(page, "sim:vna");
  // a line takes its unit from the frame's channel
  await expect(page.locator(".plot-canvas").first()).toHaveAttribute("data-x-max", /\d/);
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  const y = page.getByLabel("L1 point 1 y");
  for (const [format, unit, first, second] of [["phase", "°", "0.5", "90"], ["mag", "", "0.35", "0.5"]]) {
    await page.getByLabel("Format of L1").selectOption(format);
    for (const text of [first, second]) {
      await setPoint(page, "L1", 1, "y", text);
      await expect(y).toHaveValue(text);
      await expect.poll(() => sent.filter((message) => message.includes('"measure.set"')).at(-1)).toContain(`"y":${text}`);
    }
    await expect(y.locator("xpath=following-sibling::span[1]")).toHaveText(unit);
  }
});

test("a line made relative to the reference level is taken by the server, with nothing typed for its unit", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("add-limit").click();
  await sect(page, "L1").locator(".shexpand").click();
  await page.getByLabel("Reference of L1").selectOption("ref_level");
  await expect(sect(page, "L1")).toContainText("dB · 2 points");
  await expect(page.getByLabel("L1 point 1 y")).toHaveValue("0");
  // The sim states its reference level in each frame: the line is evaluated against it.
  await expect(badge(page)).toHaveText(/PASS|FAIL/);
  await expect(sect(page, "L1").locator("xpath=..")).not.toContainText("Not evaluated");
  for (const scheme of ["light", "dark"] as const) {
    await page.emulateMedia({ colorScheme: scheme });
    await page.screenshot({ path: `test-results/limit-relative-${scheme}.png` });
  }
});

test("a ripple table of a spectrum offers no format a spectrum cannot have", async ({ page }) => {
  await openLimits(page);
  await page.getByTestId("ripple").locator(".shexpand").click();
  await page.getByTestId("add-ripple").click();
  const table = page.getByTestId("ripple").locator('.sect[data-ripple="R1"]');
  if ((await table.locator(".shexpand").getAttribute("aria-expanded")) !== "true") {
    await table.locator(".shexpand").click();
  }
  await expect(page.getByLabel("Trace of R1")).toBeVisible();
  await expect(page.getByLabel("Format of R1")).toHaveCount(0);
});
