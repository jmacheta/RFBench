/**
 * Every measurement on the sim, one row each, and what each row's test holds: 5 s without rows or boxes moving, the shown
 * numbers those of the server's header and the sim's signal, and the layout at three widths in both colour schemes.
 * The files measurements-*.spec.ts run a part of the rows each.
 */

import { expect, test, type Locator, type Page } from "@playwright/test";
import { measurementOf, rowTexts, valueText, type Measurement, type MeasurementMethod, type ResultRow } from "../src/lib/measurement";
import { card, openGroup, OwnServer, writeSettings, limitColorsAt } from "./helpers";

const analyzer = "sim:analyzer";
const vna = "sim:vna?speed=5";
const widths = [1920, 1280, 800];
const schemes = ["light", "dark"] as const;
const watch_ms = 5000;

interface Header {
  x: { unit: string; start: number; stop: number; count: number };
  measure?: { measurement?: Measurement | null };
}

interface Row {
  part: "measure" | "other"; // which spec runs it
  at: "spectrum" | "zero span" | "vna";
  settings?: [string, unknown][];
  fields?: [string, string][]; // by label
  table?: { button: string; cells: [string, string][] };
  check: (result: Measurement) => void;
}

const near = (value: number | undefined, wanted: number, tolerance: number): void => {
  expect(value).toBeDefined();
  expect(Math.abs(value! - wanted), `${value} is not ${wanted} ± ${tolerance}`).toBeLessThanOrEqual(tolerance);
};
const rowOf = (result: Measurement, id: string): ResultRow => {
  const found = result.rows.find((row) => row.id === id);
  expect(found, `a row ${id} among ${result.rows.map((row) => row.id).join()}`).toBeDefined();
  return found!;
};
const around_tone: [string, string][] = [["Start", "99.9M"], ["Stop", "100.1M"]];
const tone: [string, unknown][] = [["sweep.start", 88e6], ["sweep.stop", 108e6], ["tone.frequency", 100e6], ["tone.level", -40], ["detector", "peak"]];
const rms: [string, unknown][] = [...tone, ["detector", "rms"]];

// The sim: one tone of −40 dBm at 100 MHz, its envelope with AM of depth 0.5 at 100 Hz, so −36.48 to −46.02 dBm.
export const table: Record<string, Row> = {
  channel_power: {
    part: "measure",
    at: "spectrum",
    settings: rms,
    fields: [...around_tone, ["Limit", "-10"]],
    check: (got) => {
      near(got.value, -40, 0.5);
      expect(got.passed).toBe(true);
    },
  },
  aclr: {
    part: "measure",
    at: "spectrum",
    settings: rms,
    fields: around_tone,
    table: { button: "Edit adjacent channels…", cells: [["Adjacent channel 1 offset", "1M"], ["Adjacent channel 1 bandwidth", "1M"], ["Adjacent channel 1 limit", "-20"]] },
    check: (got) => {
      near(rowOf(got, "channel_power").value, -40, 0.5);
      expect(rowOf(got, "a1_lower_rel").value!).toBeLessThan(-20);
      expect(got.passed).toBe(true);
    },
  },
  obw: { part: "measure", at: "spectrum", settings: tone, fields: [["Limit", "1M"]], check: (got) => near(rowOf(got, "centre").value, 100e6, 1e5) },
  cnr: { part: "measure", at: "spectrum", settings: rms, fields: [...around_tone, ["Noise bandwidth", "1M"], ["Noise offset", "2M"]], check: (got) => near(rowOf(got, "carrier").value, -40, 0.5) },
  harmonics: {
    part: "measure",
    at: "spectrum",
    settings: [...tone, ["sweep.start", 10e6], ["sweep.stop", 220e6]],
    check: (got) => {
      near(got.value, -40, 1.5);
      near(rowOf(got, "f0").x, 100e6, 3e5);
      expect(rowOf(got, "h3").reason).toBe("outside span");
    },
  },
  toi: {
    part: "measure",
    at: "spectrum",
    settings: tone,
    check: (got) => {
      expect(got.value).toBeUndefined();
      expect(got.reason).toBe("no two tones above the noise");
    },
  },
  peak_table: {
    part: "measure",
    at: "spectrum",
    settings: tone,
    check: (got) => {
      near(rowOf(got, "p1").x, 100e6, 2e4);
      near(rowOf(got, "p1").value, -40, 0.5);
    },
  },
  phase_noise: { part: "measure", at: "spectrum", settings: rms, check: (got) => near(rowOf(got, "carrier").value, -40, 1) },
  noise_figure: { part: "measure", at: "spectrum", settings: rms, fields: [["Start", "90M"], ["Stop", "95M"]], check: (got) => near(got.value, rowOf(got, "density").value! + 174, 0.2) },
  sem: { part: "other", at: "spectrum", settings: rms, fields: around_tone, check: (got) => near(rowOf(got, "reference").value, -40, 0.5) },
  spurious: { part: "other", at: "spectrum", settings: tone, check: (got) => expect(got.passed).toBe(true) },
  burst: { part: "other", at: "zero span", check: (got) => near(got.value, -38.3, 1.8) },
  gate: {
    part: "other",
    at: "zero span",
    check: (got) => {
      near(rowOf(got, "peak").value, -36.48, 0.3);
      near(rowOf(got, "min").value, -46.02, 0.5);
    },
  },
  am: {
    part: "other",
    at: "zero span",
    check: (got) => {
      near(got.value, 50, 2);
      near(rowOf(got, "frequency").value, 100, 2);
    },
  },
  filter: { part: "other", at: "vna", settings: [["sweep.type", "frequency"]], check: (got) => expect(got.label).toContain("Bandpass") },
  cable_loss: { part: "other", at: "vna", settings: [["sweep.type", "frequency"]], check: (got) => expect(Number.isFinite(got.value)).toBe(true) },
  // A power sweep as the sim's and LibreVNA's schemas describe one; unverified on a LibreVNA.
  compression: {
    part: "other",
    at: "vna",
    settings: [["sweep.type", "power"], ["sweep.power_start", -30], ["sweep.power_stop", 0]],
    check: (got) => expect(Number.isFinite(rowOf(got, "gain").value)).toBe(true),
  },
};

export async function listedMethods(server: OwnServer): Promise<MeasurementMethod[]> {
  return (await server.rpc("measure.methods")).methods as MeasurementMethod[];
}

/** The last measurement header, from the page's own socket. */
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

const groups = '[role="group"][aria-label="Measure"], [role="group"][aria-label="Standards"]';

/** What changed over the frames of `ms`: texts that moved, rows that came or went, a number that became words. */
function watched(page: Page, ms: number): Promise<string[]> {
  return page.evaluate(
    ([selector, ms]) =>
      new Promise<string[]>((resolve) => {
        const inside = [".pgrid > *", ".measured", ".measured > *", ".measured .end > *"];
        const all = [...(selector as string).split(", ").flatMap((root) => inside.map((part) => `${root} ${part}`)), '[data-testid="readout-corner"] .r > *'].join();
        const cells = (): { key: string; kind: string; box: string }[] =>
          [...document.querySelectorAll(all)].map((el) => {
            const text = (el.textContent ?? "").trim();
            const box = el.getBoundingClientRect();
            // digits may change, words and labels may not
            const kind = el.matches(".lab, .what, .nm") ? text : text.replace(/−?\d+(\.\d+)?/g, "#");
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
    [groups, ms] as const,
  );
}

/** Cut, overlapping or outside texts of the panel's sections and of the plot's corner. */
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
        if (box.width === 0 || el.closest("dialog:not([open]), svg") !== null) {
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
    const grids: [string, string][] = [[".pgrid", ":scope > *"], [".results", ".measured > span:not(.end), .measured .end > *"], [".rocorner", ".r > *"]];
    for (const [grid, cell] of grids) {
      for (const container of document.querySelectorAll(`${grid}`)) {
        const cells = [...container.querySelectorAll(cell)].map((el) => [el, el.getBoundingClientRect()] as const).filter(([, box]) => box.width > 0);
        cells.forEach(([el, a], at) => {
          for (const [other, b] of cells.slice(at + 1)) {
            if (Math.min(a.right, b.right) - Math.max(a.left, b.left) > 1 && Math.min(a.bottom, b.bottom) - Math.max(a.top, b.top) > 1) {
              faults.push(`overlap: ${name(el)} and ${name(other)}`);
            }
          }
        });
      }
    }
    return faults.slice(0, 12);
  }, groups);
}

const plotHeight = (page: Page): Promise<number> => page.locator("section.tile .u-over").first().evaluate((el) => el.clientHeight);

/** Each row's cells as one string, as `rowTexts` gives them. */
const shownRows = (rows: Locator): Promise<string[]> =>
  rows.evaluateAll((elements) => elements.map((el) => [".what", ".x", ".val", ".lim", ".mg", ".vd"].map((part) => el.querySelector(part)?.textContent ?? "").join("|")));

export function measurementSpec(part: Row["part"], port: number): void {
  const server = new OwnServer(port);
  test.use({ baseURL: server.base, viewport: { width: 1920, height: 1080 } });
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
    const methods = await listedMethods(server);
    let shownAt = "";

    // The server's list decides what runs: a method without a row fails.
    for (const method of methods.filter((entry) => table[entry.id]?.part !== (part === "measure" ? "other" : "measure"))) {
      const id = method.id;
      const row = table[id];
      expect.soft(row, `${id} has a row`).toBeDefined();
      if (row === undefined || (process.env.RFBENCH_ONLY !== undefined && !process.env.RFBENCH_ONLY.split(",").includes(id))) {
        continue;
      }
      await test.step(id, async () => {
        const device = ids[row.at];
        const address = row.at === "vna" ? vna : analyzer;
        const section = method.group === "standards" ? "Standards" : "Measure";
        await page.setViewportSize({ width: 1920, height: 1080 });
        if (shownAt !== row.at) {
          if (row.at === "zero span") {
            await writeSettings(server, device, [["sweep.center", 100e6], ["sweep.span", 0]]);
            await writeSettings(server, device, [["sweep_time.auto", false], ["sweep_time", 0.1]]);
          }
          await page.goto(`/#/device/${device}`);
          shownAt = row.at;
        }
        await openGroup(page, section, card(page, address));
        const select = page.getByLabel(method.group === "standards" ? "Standard" : "Measurement", { exact: true });
        const panel = page.locator(`[role="group"][aria-label="${section}"]`);
        await writeSettings(server, device, row.settings ?? []);
        await select.selectOption("");
        await expect(page.getByTestId("measurement-corner")).toHaveCount(0);
        const bare: number[] = [];
        for (const width of widths) {
          await page.setViewportSize({ width, height: 1080 });
          // A plot being rebuilt has no height, one not laid out anew yet the old one.
          let height = 0;
          await expect(async () => {
            height = await plotHeight(page);
            await page.waitForTimeout(300);
            expect(height).toBeGreaterThan(0);
            expect(await plotHeight(page)).toBe(height);
          }).toPass();
          bare.push(height);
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
        if (row.table !== undefined) {
          await panel.getByRole("button", { name: row.table.button }).click();
          for (const [label, text] of row.table.cells) {
            const cell = page.getByLabel(label, { exact: true });
            await cell.fill(text);
            await cell.press("Enter");
          }
          await page.getByRole("button", { name: "Close", exact: true }).click();
        }
        await expect.poll(() => held.last?.measure?.measurement?.id).toBe(id);
        if (method.average === true) {
          await expect(page.getByTestId("trace-provenance").first()).toContainText("average 10/10");
        }
        await page.waitForTimeout(1500); // the last written field has reached the frames

        expect.soft(await watched(page, watch_ms), `${id} holds still`).toEqual([]);

        const pieces = held.last!.measure!.measurement!.art.limits ?? [];
        if (pieces.length > 0) {
          const plot = page.locator("section.tile .plot-canvas").first();
          await expect.soft(plot, `${id}: the pieces' colours`).toHaveAttribute("data-limit-states", pieces.map((piece) => piece.state ?? "none").join());
          const drawn = ((await plot.getAttribute("data-segments")) ?? "").split(";").map((part) => part.split(",").map(Number));
          for (const [index, [x1, y1, x2, y2]] of drawn.entries()) {
            expect.soft(await limitColorsAt(plot, { x: (x1 + x2) / 2, y: (y1 + y2) / 2 }), `${id}, piece ${index}`).toContain(pieces[index].state ?? "none");
          }
        }

        for (const [at, width] of widths.entries()) {
          await page.setViewportSize({ width, height: 1080 });
          for (const scheme of schemes) {
            await page.emulateMedia({ colorScheme: scheme });
            await page.waitForTimeout(300);
            expect.soft(await layoutFaults(page), `${id} at ${width} ${scheme}`).toEqual([]);
            expect.soft(await plotHeight(page), `${id} at ${width}: the plot keeps its height`).toBe(bare[at]);
            await panel.scrollIntoViewIfNeeded();
            await page.screenshot({ path: `test-results/measurements/${id}-${width}-${scheme}.png` });
          }
        }
        await page.setViewportSize({ width: 1920, height: 1080 });

        // A stopped device: the last frame is what is on screen.
        await writeSettings(server, device, [["continuous", false]]);
        await page.waitForTimeout(1000);
        const header = held.last!;
        const result = measurementOf(header.measure!)!;
        const step = (header.x.stop - header.x.start) / (header.x.count - 1);
        await expect.soft(panel.getByTestId("measurement-value"), id).toHaveText(valueText(result, header.x.unit, step));
        const rows = rowTexts(result, header.x.unit, step).map((entry) => [entry.label, entry.x, entry.value, entry.limit, entry.margin, entry.verdict].join("|"));
        await expect.soft.poll(() => shownRows(panel.getByTestId("measurement-row")), id).toEqual(rows);
        expect.soft(await page.locator(`${groups}, [data-testid="readout-corner"]`).allInnerTexts().then((texts) => texts.join("\n")), id).not.toMatch(/[-−]0(\.0+)?(?![\d.])|NaN|undefined/);
        test.info().annotations.push({ type: id, description: JSON.stringify(result).slice(0, 300) });
        expect.soft(() => row.check(result), `${id}: ${JSON.stringify(result).slice(0, 300)}`).not.toThrow();
        await select.selectOption("");
        await writeSettings(server, device, [["continuous", true]]);
      });
    }
    expect(problems).toEqual([]);
    await page.goto("about:blank");
  });
}
