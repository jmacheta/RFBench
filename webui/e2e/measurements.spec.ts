/**
 * Every measurement on the sim, one row each: 5 s without rows or boxes moving, the shown numbers those of the server's
 * header and the sim's signal, and the layout at three widths in both colour schemes.
 */

import { expect, test, type Page } from "@playwright/test";
import { measurementRows, measurements, measurementValue, zero_span_measurements, type MeasurementReadout } from "../src/lib/measure";
import { card, openGroup, OwnServer, writeSettings } from "./helpers";

const server = new OwnServer(19360);
const analyzer = "sim:analyzer";
const vna = "sim:vna?speed=5";
const widths = [1920, 1280, 800];
const schemes = ["light", "dark"] as const;
const watch_ms = 5000;

interface Header {
  x: { unit: string; start: number; stop: number; count: number; points?: number[] };
  channels: { unit: string }[];
  measure?: { measurement?: MeasurementReadout | null };
}

interface Row {
  at: "spectrum" | "zero span" | "vna";
  settings?: [string, unknown][];
  fields?: [string, string][];
  check: (result: MeasurementReadout) => void;
}

const near = (value: number | undefined, wanted: number, tolerance: number): void => {
  expect(value).toBeDefined();
  expect(Math.abs(value! - wanted), `${value} is not ${wanted} ± ${tolerance}`).toBeLessThanOrEqual(tolerance);
};
const around_tone: [string, string][] = [["Start", "99.9M"], ["Stop", "100.1M"]];
const tone: [string, unknown][] = [["sweep.start", 88e6], ["sweep.stop", 108e6], ["tone.frequency", 100e6], ["tone.level", -40], ["detector", "peak"]];
const rms: [string, unknown][] = [...tone, ["detector", "rms"]];

// The sim: one tone of −40 dBm at 100 MHz, its envelope with AM of depth 0.5 at 100 Hz, so −36.48 to −46.02 dBm.
const table: Record<string, Row | string> = {
  channel_power: { at: "spectrum", settings: rms, fields: around_tone, check: (got) => near(got.value, -40, 0.5) },
  aclr: {
    at: "spectrum",
    settings: rms,
    fields: [...around_tone, ["A1 offset", "1M"], ["A1 width", "1M"]],
    check: (got) => {
      near(got.value, -40, 0.5);
      expect(got.adjacent![0].lower_ratio!).toBeLessThan(-20);
    },
  },
  obw: { at: "spectrum", settings: tone, check: (got) => near(got.centre, 100e6, 1e5) },
  cnr: { at: "spectrum", settings: rms, fields: [...around_tone, ["Noise bandwidth", "1M"], ["Noise offset", "2M"]], check: (got) => near(got.carrier, -40, 0.5) },
  harmonics: {
    at: "spectrum",
    settings: [...tone, ["sweep.start", 10e6], ["sweep.stop", 220e6]],
    check: (got) => {
      near(got.value, -40, 1.5);
      near(got.fundamental_x, 100e6, 3e5);
      expect(got.harmonics![1].reason).toBe("outside span");
    },
  },
  // needs the server's noise gate
  toi: {
    at: "spectrum",
    settings: tone,
    check: (got) => {
      expect(got.value).toBeUndefined();
      expect(got.warnings).toContain("no two tones above the noise");
    },
  },
  peak_table: {
    at: "spectrum",
    settings: tone,
    check: (got) => {
      near(got.peaks![0].x, 100e6, 2e4);
      near(got.peaks![0].y, -40, 0.5);
    },
  },
  phase_noise: { at: "spectrum", settings: rms, check: (got) => near(got.carrier, -40, 1) },
  sem: { at: "spectrum", settings: rms, fields: around_tone, check: (got) => near(got.carrier, -40, 0.5) },
  spurious: { at: "spectrum", settings: tone, check: (got) => expect(got.passed).toBe(true) },
  noise_figure: { at: "spectrum", settings: rms, fields: [["Start", "90M"], ["Stop", "95M"]], check: (got) => near(got.value, got.density! + 174, 0.2) },
  burst: { at: "zero span", check: (got) => near(got.value, -38.3, 1.8) },
  gate: {
    at: "zero span",
    check: (got) => {
      near(got.peak, -36.48, 0.3);
      near(got.min, -46.02, 0.5);
    },
  },
  am: {
    at: "zero span",
    check: (got) => {
      near(got.value, 50, 2);
      near(got.frequency, 100, 2);
    },
  },
  filter: { at: "vna", check: (got) => expect(got.shape).toBe("bandpass") },
  cable_loss: { at: "vna", check: (got) => expect(Number.isFinite(got.value)).toBe(true) },
  compression: "the sim's VNA has no power sweep; the texts are in lib/measure_table.test.ts",
};

const all = [...measurements, ...zero_span_measurements];

test("every measurement has a row", () => {
  expect(Object.keys(table).sort()).toEqual(all.map((entry) => entry.id).sort());
});

test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });

/** The last measurement header of every stream, from the page's own socket. */
function headers(page: Page): { last: Header | null } {
  const held: { last: Header | null } = { last: null };
  page.on("websocket", (socket) =>
    socket.on("framereceived", ({ payload }) => {
      if (typeof payload !== "string") {
        const length = payload.readUInt32LE(0);
        const header = JSON.parse(payload.subarray(4, 4 + length).toString()) as Header;
        if (header.measure?.measurement) {
          held.last = header;
        }
      }
    }),
  );
  return held;
}

const panel = '[role="group"][aria-label="Measure"]';

/** What changed over the frames of `ms`: texts that moved, rows that came or went, a number that became words. */
function watched(page: Page, ms: number): Promise<string[]> {
  return page.evaluate(
    ([selector, ms]) =>
      new Promise<string[]>((resolve) => {
        const cells = (): { key: string; kind: string; box: string }[] =>
          [...document.querySelectorAll(`${selector} .pgrid > *, ${selector} [data-testid="measurement-line"] *, [data-testid="readout-corner"] .r > *`)].map((el) => {
            const text = (el.textContent ?? "").trim();
            const box = el.getBoundingClientRect();
            // digits may change, words and labels may not
            const kind = el.matches(".lab, .nm") ? text : text.replace(/−?\d+(\.\d+)?/g, "#");
            return { key: el.className, kind, box: [box.x, box.y, box.width, box.height].map(Math.round).join() };
          });
        const first = cells();
        const changes = new Set<string>();
        const until = performance.now() + (ms as number);
        const step = (): void => {
          const now = cells();
          if (now.length !== first.length) {
            changes.add(`${first.length} elements became ${now.length}`);
          }
          now.slice(0, first.length).forEach((cell, at) => {
            if (cell.kind !== first[at].kind) {
              changes.add(`${at} ${cell.key}: ${first[at].kind} became ${cell.kind}`);
            } else if (cell.box !== first[at].box) {
              changes.add(`${at} ${cell.key} ${cell.kind}: box ${first[at].box} became ${cell.box}`);
            }
          });
          if (performance.now() < until) {
            requestAnimationFrame(step);
          } else {
            resolve([...changes].slice(0, 12));
          }
        };
        requestAnimationFrame(step);
      }),
    [panel, ms] as const,
  );
}

/** Cut, overlapping or outside texts of the panel's section and of the plot's corner. */
function layoutFaults(page: Page): Promise<string[]> {
  return page.evaluate((selector) => {
    const faults: string[] = [];
    const root = document.documentElement;
    if (root.scrollWidth > root.clientWidth) {
      faults.push(`the page scrolls sideways by ${root.scrollWidth - root.clientWidth} px`);
    }
    const name = (el: Element): string => `${el.tagName}.${el.className} "${(el.textContent ?? "").trim().slice(0, 40)}"`;
    for (const container of document.querySelectorAll(`${selector}, [data-testid="readout-corner"]`)) {
      const outer = container.getBoundingClientRect();
      for (const el of container.querySelectorAll<HTMLElement>("*")) {
        const box = el.getBoundingClientRect();
        if (box.width === 0 || el.closest("dialog:not([open])") !== null) {
          continue;
        }
        if (box.left < outer.left - 1 || box.right > outer.right + 1) {
          faults.push(`outside its container: ${name(el)}`);
        }
        const words = el.children.length === 0 && el.tagName !== "SELECT" && el.tagName !== "OPTION";
        if (words && el.clientWidth > 0 && el.scrollWidth > el.clientWidth + 1) {
          faults.push(`cut off: ${name(el)}`);
        }
      }
    }
    for (const grid of document.querySelectorAll(`${selector} .pgrid, [data-testid="readout-corner"] .rocorner`)) {
      const cells = [...grid.querySelectorAll(grid.matches(".rocorner") ? ".r > *" : ":scope > *")].map((el) => [el, el.getBoundingClientRect()] as const);
      cells.forEach(([el, a], at) => {
        for (const [other, b] of cells.slice(at + 1)) {
          if (Math.min(a.right, b.right) - Math.max(a.left, b.left) > 1 && Math.min(a.bottom, b.bottom) - Math.max(a.top, b.top) > 1) {
            faults.push(`overlap: ${name(el)} and ${name(other)}`);
          }
        }
      });
    }
    return faults.slice(0, 12);
  }, panel);
}

const plotHeight = (page: Page): Promise<number> => page.locator("section.tile .u-over").first().evaluate((el) => el.clientHeight);

test.afterAll(async () => {
  await server.stop();
});

test("each measurement holds still, shows the server's numbers and fits", async ({ page }) => {
  test.setTimeout(900_000);
  await server.start();
  const problems: string[] = [];
  page.on("console", (message) => {
    if (message.type() === "error") {
      problems.push(message.text());
    }
  });
  page.on("pageerror", (error) => problems.push(error.message));
  const held = headers(page);
  const ids: Record<string, string> = {};
  [ids.spectrum, ids.vna] = await server.open(analyzer, vna);
  ids["zero span"] = ids.spectrum;
  let shownAt = "";

  for (const [id, row] of Object.entries(table)) {
    if (typeof row === "string" || (process.env.RFBENCH_ONLY !== undefined && !process.env.RFBENCH_ONLY.split(",").includes(id))) {
      continue;
    }
    await test.step(id, async () => {
      const device = ids[row.at];
      const address = row.at === "vna" ? vna : analyzer;
      const select = page.getByLabel("Measurement", { exact: true });
      await page.setViewportSize({ width: 1920, height: 1080 });
      if (shownAt !== row.at) {
        if (row.at === "zero span") {
          await writeSettings(server, device, [["sweep.center", 100e6], ["sweep.span", 0]]);
          await writeSettings(server, device, [["sweep_time.auto", false], ["sweep_time", 0.1]]);
        }
        await page.goto(`/#/device/${device}`);
        await openGroup(page, "Measure", card(page, address));
        shownAt = row.at;
      }
      await writeSettings(server, device, row.settings ?? []);
      await select.selectOption("");
      await expect(page.getByTestId("measurement-corner")).toHaveCount(0);
      const bare: number[] = [];
      for (const width of widths) {
        await page.setViewportSize({ width, height: 1080 });
        await expect.poll(async () => plotHeight(page)).toBeGreaterThan(0);
        bare.push(await plotHeight(page));
      }
      await page.setViewportSize({ width: 1920, height: 1080 });
      held.last = null;
      await select.selectOption(id);
      for (const [label, text] of row.fields ?? []) {
        const field = page.getByLabel(`${label} of the measurement`);
        await field.fill(text);
        await field.press("Enter");
        await expect(field).not.toHaveValue(/[kMG]$/);
      }
      await expect.poll(() => held.last?.measure?.measurement?.id).toBe(id);
      if (all.find((entry) => entry.id === id)?.averaged === true) {
        await expect(page.getByTestId("trace-provenance").first()).toContainText("average 10/10");
      }
      await page.waitForTimeout(1500); // the last written field has reached the frames

      expect.soft(await watched(page, watch_ms), `${id} holds still`).toEqual([]);

      for (const [at, width] of widths.entries()) {
        await page.setViewportSize({ width, height: 1080 });
        for (const scheme of schemes) {
          await page.emulateMedia({ colorScheme: scheme });
          await page.waitForTimeout(300);
          expect.soft(await layoutFaults(page), `${id} at ${width} ${scheme}`).toEqual([]);
          expect.soft(await plotHeight(page), `${id} at ${width}: the plot keeps its height`).toBe(bare[at]);
          await page.screenshot({ path: `test-results/measurements/${id}-${width}-${scheme}.png` });
        }
      }
      await page.setViewportSize({ width: 1920, height: 1080 });

      // A stopped device: the last frame is what is on screen.
      await writeSettings(server, device, [["continuous", false]]);
      await page.waitForTimeout(1000);
      const header = held.last!;
      const result = header.measure!.measurement!;
      for (const key of Object.keys(result) as (keyof MeasurementReadout)[]) {
        if (result[key] === null) {
          delete result[key];
        }
      }
      const step = (header.x.stop - header.x.start) / (header.x.count - 1);
      await expect.soft(page.getByTestId("measurement-value"), id).toHaveText(measurementValue(result, step));
      const rows = measurementRows(result, header.x.unit, header.channels[0].unit, step);
      await expect.soft(page.getByTestId("measurement-row"), id).toHaveText(rows.map((entry) => entry.value));
      expect.soft(await page.locator(`${panel}, [data-testid="readout-corner"]`).allInnerTexts().then((texts) => texts.join("\n")), id).not.toMatch(/[-−]0(\.0+)?(?![\d.])|NaN|undefined/);
      test.info().annotations.push({ type: id, description: JSON.stringify(result).slice(0, 300) });
      expect.soft(() => row.check(result), `${id}: ${JSON.stringify(result).slice(0, 200)}`).not.toThrow();
      await writeSettings(server, device, [["continuous", true]]);
    });
  }
  expect(problems).toEqual([]);
  await page.goto("about:blank");
});
