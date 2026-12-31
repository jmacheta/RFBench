import type { ExportSettings } from "./export_settings";
import type { Fact, PicturePart } from "./picture";
import { cssColor, plot_font } from "./plot";
import { numberText } from "./format";
import { palettes, palette_size, pixelCss } from "./waterfall";

/** `swatch` draws the line's sample before the text. */
export interface Cell {
  text: string;
  bold?: boolean;
  color?: string;
  swatch?: { color: string; dash?: number[] };
}
export interface Table {
  head: string[];
  right: boolean[]; // the columns of numbers
  rows: Cell[][];
}

// A unit of the page is 0.2 mm, so the text has the same size at every width and resolution.
const units_per_mm = 5;
export const margin = 24;
export const gap = 24;
export const bar_room = 78;
export const pixelsPerUnit = (settings: ExportSettings): number => settings.dpi / 25.4 / units_per_mm;

/** The canvas is made when the height is known. */
export class Page {
  y = margin;
  readonly width: number;
  readonly inner: number;
  readonly scale: number;
  readonly #ops: ((ctx: CanvasRenderingContext2D) => void)[] = [];
  readonly #ruler = document.createElement("canvas").getContext("2d") as CanvasRenderingContext2D;

  constructor(settings: ExportSettings) {
    this.width = settings.width * units_per_mm;
    this.inner = this.width - 2 * margin;
    this.scale = pixelsPerUnit(settings);
  }

  #font(size: number, bold: boolean): string {
    return `${bold ? 600 : 400} ${size}px ${plot_font}`;
  }

  measure(text: string, size: number, bold = false): number {
    this.#ruler.font = this.#font(size, bold);
    return this.#ruler.measureText(text).width;
  }

  op(draw: (ctx: CanvasRenderingContext2D) => void): void {
    this.#ops.push(draw);
  }

  /** One wider than `room` is drawn smaller, never cut. */
  text(text: string, x: number, y: number, size: number, look: { bold?: boolean; color?: string; align?: CanvasTextAlign; room?: number } = {}): void {
    const width = this.measure(text, size, look.bold);
    const fitted = look.room !== undefined && width > look.room ? (size * look.room) / width : size;
    this.op((ctx) => {
      ctx.font = this.#font(fitted, look.bold === true);
      ctx.fillStyle = cssColor(look.color ?? "--text", "#14171c");
      ctx.textAlign = look.align ?? "left";
      ctx.fillText(text, x, y);
    });
  }

  /** A word wider than the page, such as a long file name, is cut into lines. */
  #pieces(word: string, size: number): string[] {
    const pieces = [""];
    for (const letter of word) {
      const last = pieces[pieces.length - 1];
      if (last !== "" && this.measure(last + letter, size) > this.inner) {
        pieces.push(letter);
      } else {
        pieces[pieces.length - 1] = last + letter;
      }
    }
    return pieces;
  }

  /** Broken at spaces to fit the page. */
  lines(text: string, size: number): string[] {
    return text.trim() === "" ? [] : text.trim().split("\n").flatMap((paragraph) => {
      const lines = [""];
      for (const word of paragraph.split(" ").flatMap((one) => this.#pieces(one, size))) {
        const longer = `${lines[lines.length - 1]} ${word}`.trim();
        if (this.measure(longer, size) <= this.inner) {
          lines[lines.length - 1] = longer;
        } else {
          lines.push(word);
        }
      }
      return lines;
    });
  }

  rule(y: number, x: number, width: number, height: number, color: string): void {
    this.op((ctx) => {
      ctx.fillStyle = cssColor(color, "#c3c8d0");
      ctx.fillRect(x, y, width, height);
    });
  }

  facts(facts: Fact[]): void {
    const between = 18;
    const widths = facts.map((fact) => Math.max(this.measure(fact.label, 10.5), this.measure(fact.value, 12.5, true)));
    const columnsOf = (count: number): number[] => Array.from({ length: count }, (_, column) => Math.max(0, ...widths.filter((_width, at) => at % count === column)));
    let count = Math.min(8, facts.length);
    while (count > 1 && columnsOf(count).reduce((sum, width) => sum + width, 0) + between * (count - 1) > this.inner) {
      --count;
    }
    if (count === 0) {
      return;
    }
    const columns = columnsOf(count);
    const spare = count < 2 ? 0 : Math.min(60, (this.inner - columns.reduce((sum, width) => sum + width, 0)) / (count - 1));
    facts.forEach((fact, at) => {
      const x = margin + columns.slice(0, at % count).reduce((sum, width) => sum + width + spare, 0);
      const y = this.y + Math.floor(at / count) * 38;
      this.text(fact.label, x, y + 11, 10.5, { color: "--text-dim" });
      this.text(fact.value, x, y + 27, 12.5, { bold: true, color: fact.fail === true ? "--danger" : fact.warn === true ? "--warn" : "--text", room: this.inner });
    });
    this.y += Math.ceil(facts.length / count) * 38;
  }

  naturalWidth(table: Table): number {
    return this.#columns(table).reduce((sum, width) => sum + width, 0) + 14 * (table.head.length - 1);
  }

  #columns(table: Table): number[] {
    return table.head.map((head, at) => Math.max(this.measure(head, 10.5), ...table.rows.map((row) => this.measure(row[at].text, 12, row[at].bold) + (row[at].swatch === undefined ? 0 : 25))));
  }

  /** Returns its height; one wider than the box is drawn smaller. */
  table(table: Table, x: number, width: number): number {
    const natural = this.#columns(table);
    const total = this.naturalWidth(table);
    const shrink = Math.min(1, width / total);
    const spare = Math.max(0, width - total) / table.head.length;
    let left = x;
    const top = this.y;
    table.head.forEach((head, at) => {
      const room = natural[at] * shrink + spare;
      const right = table.right[at];
      this.text(head, right ? left + room : left, top + 11, 10.5 * shrink, { color: "--text-dim", align: right ? "right" : "left" });
      table.rows.forEach((row, line) => {
        const y = top + 33 + line * 19;
        const { text, bold, color, swatch } = row[at];
        if (swatch !== undefined) {
          this.op((ctx) => {
            ctx.strokeStyle = cssColor(swatch.color, swatch.color);
            ctx.lineWidth = 2.5;
            ctx.setLineDash(swatch.dash ?? []);
            ctx.beginPath();
            ctx.moveTo(left_of, y - 4);
            ctx.lineTo(left_of + 18, y - 4);
            ctx.stroke();
            ctx.setLineDash([]);
          });
        }
        const left_of = left;
        this.text(text, right ? left + room : left + (swatch === undefined ? 0 : 25), y, 12 * shrink, { bold, color, align: right ? "right" : "left" });
      });
      left += room + 14 * shrink;
    });
    this.rule(top + 17, x, width, 1, "--border-control");
    return 40 + (table.rows.length - 1) * 19;
  }

  tables(tables: Table[]): void {
    const held = tables.filter((table) => table.rows.length > 0);
    const widths = held.map((table) => this.naturalWidth(table));
    if (held.length === 2 && widths[0] + widths[1] + 34 <= this.inner) {
      const first = Math.min(widths[0] + 30, this.inner - 34 - widths[1]);
      this.y += Math.max(this.table(held[0], margin, first), this.table(held[1], margin + first + 34, this.inner - first - 34)) + 12;
      return;
    }
    for (const table of held) {
      this.y += this.table(table, margin, this.inner) + 12;
    }
  }

  part(part: PicturePart, x: number, y: number, width: number, height: number): void {
    const plot = part.draw(width - (part.bar === undefined ? 0 : bar_room), height);
    this.op((ctx) => ctx.drawImage(plot, x, y, plot.width / this.scale, plot.height / this.scale));
    const bar = part.bar;
    if (bar === undefined) {
      return;
    }
    const at = x + width - bar_room + 12;
    const top = y + 8;
    const room = height - 56;
    this.op((ctx) => {
      const colors = palettes[bar.palette];
      for (let line = 0; line < room; ++line) {
        const color = colors[Math.round((1 - line / room) * (palette_size - 1))];
        ctx.fillStyle = pixelCss(color);
        ctx.fillRect(at, top + line, 12, 1.5);
      }
    });
    for (let tick = 0; tick <= 5; ++tick) {
      const span = bar.max - bar.min;
      const value = bar.log === true ? bar.min + Math.expm1((1 - tick / 5) * Math.log1p(span)) : bar.max - (tick / 5) * span;
      this.text(numberText(+value.toPrecision(3)), at + 17, top + 4 + (tick / 5) * room, 11, { color: "--text-dim" });
    }
    this.op((ctx) => {
      ctx.save();
      ctx.translate(x + width - 3, top + room / 2);
      ctx.rotate(-Math.PI / 2);
      ctx.font = this.#font(11.5, true);
      ctx.fillStyle = cssColor("--text", "#14171c");
      ctx.textAlign = "center";
      ctx.fillText(bar.unit, 0, 0);
      ctx.restore();
    });
  }

  finish(): HTMLCanvasElement {
    const out = document.createElement("canvas");
    out.width = Math.round(this.width * this.scale);
    out.height = Math.ceil(this.y * this.scale);
    const ctx = out.getContext("2d") as CanvasRenderingContext2D;
    ctx.scale(this.scale, this.scale);
    ctx.fillStyle = cssColor("--surface", "#ffffff");
    ctx.fillRect(0, 0, this.width + 1, this.y + 1);
    for (const draw of this.#ops) {
      draw(ctx);
    }
    return out;
  }
}
