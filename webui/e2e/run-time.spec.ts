import { expect, test, type Page } from "@playwright/test";
import { card, openGroup, openSim, OwnServer } from "./helpers";

// The time of a run before its start, and the choice of one RBW throughout.

const server = new OwnServer(19420);
const address = "sim:analyzer";

const step = (id: string, start: number, stop: number) => ({ id, action: "sweep", start, stop, from: "zero", conditions: { rbw: 100e3, detector: "rms", trace_mode: "max_hold", sweeps: 10 } });
const profile = { inputs: [], limits: [{ start: 150e6, stop: 350e6, from: "zero", level: -40, unit: "dBm" }], steps: [step("low", 150e6, 250e6), step("high", 250e6, 350e6)] };

test.describe.configure({ mode: "serial" });
test.use({ baseURL: server.base });

let page: Page;
const problems: string[] = [];

const time = () => page.getByTestId("run-time");
const choice = () => page.getByLabel("RBW of the run");
const field = (id: string) => page.getByRole("region", { name: "Run", exact: true }).locator(`[data-step="${id}"]`);
const seconds = async (): Promise<number> => {
  const [, value, unit] = /^≈ (\d+) (s|min)$/.exec((await time().textContent()) ?? "")!;
  return Number(value) * (unit === "min" ? 60 : 1);
};

test.beforeAll(async ({ browser }) => {
  await server.start();
  page = await browser.newPage({ viewport: { width: 1920, height: 1000 }, baseURL: server.base });
  page.on("pageerror", (error) => problems.push(error.message));
  await openSim(page);
  await openGroup(page, "Standards", card(page, address));
  await page.getByLabel("Standard", { exact: true }).selectOption("run");
  await page.getByLabel("Profile file").setInputFiles({ name: "profile.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(profile)) });
});
test.afterAll(async () => {
  await page.close();
  await server.stop();
  expect(problems).toEqual([]);
});

test("the time stands before the start and follows the steps, the range and the RBW", async () => {
  await expect(time()).toHaveText(/^≈ \d+ (s|min)$/);
  await expect(field("low")).toHaveAttribute("title", /≈ \d+ (s|min)/);
  await expect(choice()).toHaveValue("profile");
  const both = await seconds();
  await field("high").click();
  await expect.poll(seconds).toBeLessThan(both);
  await field("high").click();
  await expect.poll(seconds).toBe(both);
  await page.getByLabel("To of the run").fill("200 MHz");
  await page.getByLabel("To of the run").press("Enter");
  await expect.poll(seconds).toBeLessThan(both);
  await choice().selectOption("single");
  await expect(choice()).toHaveValue("single");
  await expect(time()).toHaveText(""); // no sweep at 10 kHz was timed yet
  await choice().selectOption("profile");
  await expect(time()).toHaveText(/^≈ \d+ (s|min)$/);
});

test("nothing moves or changes while nothing is changed", async () => {
  const seen = await page.evaluate(async () => {
    const states = new Set<string>();
    const until = performance.now() + 5000;
    while (performance.now() < until) {
      const parts = [...document.querySelectorAll('[data-testid="run-time"], [aria-label="RBW of the run"], .run-strip, .run-strip .step')];
      states.add(JSON.stringify(parts.map((part) => [part.textContent, part.getAttribute("title"), part.getBoundingClientRect().toJSON()])));
      await new Promise(requestAnimationFrame);
    }
    return states.size;
  });
  expect(seen).toBe(1);
});

for (const width of [800, 1280, 1920]) {
  for (const scheme of ["light", "dark"] as const) {
    test(`the time and the choice fit at ${width} px, ${scheme}`, async ({}, info) => {
      await page.emulateMedia({ colorScheme: scheme });
      await page.setViewportSize({ width, height: 900 });
      await openGroup(page, "Standards", card(page, address));
      await choice().scrollIntoViewIfNeeded();
      await expect(time()).not.toHaveText("");
      const faults = await page.evaluate(() => {
        const out: string[] = [];
        const root = document.documentElement;
        if (root.scrollWidth > root.clientWidth) {
          out.push("the page scrolls sideways");
        }
        for (const part of document.querySelectorAll<HTMLElement>('[data-testid="run-time"], [aria-label="RBW of the run"]')) {
          const own = part.getBoundingClientRect();
          const panel = part.closest(".pgrid")!.getBoundingClientRect();
          if (part.scrollWidth > part.clientWidth + 1 || own.right > panel.right + 1 || own.left < panel.left - 1) {
            out.push(`${part.textContent} does not fit`);
          }
        }
        return out;
      });
      expect(faults).toEqual([]);
      await page.screenshot({ path: info.outputPath(`${width}-${scheme}.png`) });
    });
  }
}
