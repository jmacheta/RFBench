import { base64Blob, decodeFile, downloadBlob, encodeFile } from "./download";
import { without } from "./measure";
import type { StreamSettings } from "./measure";
import type { MeasureState } from "./measure.svelte";
import type { Method } from "./protocol";
import { memoryName, memory_limit, traceName, type StoredMemory } from "./traces";

export function download(base64: string, name: string): void {
  downloadBlob(base64Blob(base64), name);
}

const slotKey = (stream: string, trace: number, slot: number): string => `${stream}/${trace}/${slot}`;

export class Memories {
  // the slots asked for and not yet answered; a cleared one drops its answer
  private readonly filling = new Map<string, { stream: string; trace: number; slot: number }>();
  all = $state.raw<Record<string, StoredMemory[]>>({}); // per stream, by trace and number

  constructor(private readonly measure: MeasureState) {}

  of(stream: string, trace?: number): StoredMemory[] {
    const all = this.all[stream] ?? [];
    return trace === undefined ? all : all.filter((memory) => memory.trace === trace);
  }

  /** With those still being filled. */
  held(stream: string): Pick<StoredMemory, "trace" | "slot">[] {
    return [...this.of(stream), ...[...this.filling.values()].filter((one) => one.stream === stream)];
  }

  forget(): void {
    this.all = {};
    this.filling.clear();
  }

  /** 0 when all are taken */
  freeSlot(stream: string, trace: number): number {
    const taken = this.of(stream, trace).map((memory) => memory.slot);
    return Array.from({ length: memory_limit }, (_, at) => at + 1).find((slot) => !taken.includes(slot) && !this.filling.has(slotKey(stream, trace, slot))) ?? 0;
  }

  patch(stream: string, { trace, slot }: StoredMemory, patch: Partial<Pick<StoredMemory, "name" | "shown">>): void {
    this.set(stream, this.of(stream).map((memory) => (memory.trace === trace && memory.slot === slot ? { ...memory, ...patch } : memory)));
  }

  /** A name another line has gets a number. */
  rename(stream: string, memory: StoredMemory, text: string): void {
    this.patch(stream, memory, { name: this.freeName(stream, memory, text.trim()) });
  }

  private freeName(stream: string, { trace, slot }: Pick<StoredMemory, "trace" | "slot">, wanted: string): string {
    const { traces } = this.measure.of(stream);
    const channels = this.measure.channels(stream);
    const others = this.of(stream).filter((memory) => memory.trace !== trace || memory.slot !== slot);
    const taken = [...others.map((memory) => memoryName(memory.trace, memory.slot, traces, channels, others)), ...traces.map((one) => traceName(one, channels))];
    let name = wanted;
    for (let number = 2; wanted !== "" && taken.includes(name); ++number) {
      name = `${wanted} ${number}`;
    }
    return name;
  }

  private set(stream: string, memories: StoredMemory[]): void {
    this.all = { ...this.all, [stream]: memories.sort((a, b) => a.trace - b.trace || a.slot - b.slot) };
  }

  async store(stream: string, id: number, slot?: number, name = ""): Promise<boolean> {
    if (!this.measure.accepts(stream)) {
      await this.measure.update(stream, {});
    }
    return this.fetchMemory(stream, id, slot ?? this.freeSlot(stream, id), name, "measure.store");
  }

  /** Also the math and the markers on them. */
  async clear(stream: string, memories: Pick<StoredMemory, "trace" | "slot">[]): Promise<void> {
    const held = $state.snapshot(this.measure.of(stream)) as StreamSettings;
    const left = without(held, (math) => memories.some((memory) => memory.trace === math.trace && memory.slot === math.slot));
    if (JSON.stringify(left) !== JSON.stringify({ traces: held.traces, markers: held.markers })) {
      await this.measure.update(stream, left);
    }
    for (const { trace, slot } of memories) {
      this.filling.delete(slotKey(stream, trace, slot));
      if ((await this.measure.ask("measure.clear", { stream, trace, memory: slot }, "traces")) === null) {
        return;
      }
      this.set(stream, this.of(stream).filter((memory) => memory.trace !== trace || memory.slot !== slot));
    }
  }

  async save(stream: string, { trace, slot }: StoredMemory, name: string): Promise<void> {
    const answer = await this.measure.ask<{ file?: { base64: string } }>("measure.save", { stream, trace, memory: slot });
    if (answer?.file !== undefined) {
      download(answer.file.base64, `${name}.rfb`);
    }
  }

  async load(stream: string, id: number, file: File): Promise<void> {
    const base64 = await encodeFile(file);
    await this.fetchMemory(stream, id, this.freeSlot(stream, id), file.name.replace(/\.rfb$/i, ""), "measure.load", { file: { base64 } });
  }

  private async fetchMemory(stream: string, trace: number, slot: number, name: string, method: Method, params: Record<string, unknown> = {}): Promise<boolean> {
    if (slot === 0) {
      this.measure.error = `All ${memory_limit} memories of the trace are taken`;
      return false;
    }
    const key = slotKey(stream, trace, slot);
    this.filling.set(key, { stream, trace, slot });
    const answer = await this.measure.ask<{ file?: { base64: string } }>(method, { stream, trace, memory: slot, ...params });
    if (!this.filling.delete(key)) {
      return false;
    }
    if (answer?.file !== undefined) {
      const others = this.of(stream).filter((memory) => memory.trace !== trace || memory.slot !== slot);
      this.set(stream, [...others, { trace, slot, name: this.freeName(stream, { trace, slot }, name), frame: decodeFile(answer.file.base64), shown: true }]);
    }
    return answer !== null;
  }
}
