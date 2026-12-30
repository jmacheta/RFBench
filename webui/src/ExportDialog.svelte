<script lang="ts">
  import { onDestroy, tick, untrack } from "svelte";
  import { SvelteMap, SvelteSet } from "svelte/reactivity";
  import { downloadBlob } from "./lib/download";
  import { exportFileName } from "./lib/export";
  import { aspects, loadExportSettings, resolutions, saveExportSettings, width_limits, type ExportSettings } from "./lib/export_settings";
  import { byStream, drawPicture, streamKey, streamTitle, type TilePicture } from "./lib/picture";
  import { pngOf } from "./lib/png";

  let {
    tabs,
    server,
    read,
    onClose,
  }: {
    tabs: { title: string; tiles: { id: string; title: string }[] }[];
    server: string;
    read: (id: string) => TilePicture | null;
    onClose: () => void;
  } = $props();

  let dialog = $state<HTMLDialogElement | null>(null);
  let paper = $state<HTMLDivElement | null>(null);
  let shown = $state(false);
  let settings = $state<ExportSettings>(loadExportSettings());
  let title = $state("");
  let note = $state("");
  let message = $state("");
  let pixels = $state<{ width: number; height: number } | null>(null);
  const without = new SvelteSet<string>(); // tiles
  const leftOut = new SvelteMap<string, SvelteSet<string>>(); // trace keys by stream
  let streams = $state.raw<{ key: string; title: string; traces: { key: string; name: string; color: string }[] }[]>([]);
  let ready = $state.raw<string[]>([]);
  let names = $state.raw<Record<string, { title: string; device: string }>>({});
  let canvas: HTMLCanvasElement | null = null;
  let timer = 0;

  const ids = $derived(tabs.flatMap((tab) => tab.tiles.map((tile) => tile.id)));
  const chosen = $derived(ids.filter((id) => ready.includes(id) && !without.has(id)));
  const pixelWidth = $derived(Math.round((settings.width / 25.4) * settings.dpi));

  /** All plots, or only one tile's. */
  export function open(only?: string): void {
    without.clear();
    for (const id of only === undefined ? [] : ids.filter((other) => other !== only)) {
      without.add(id);
    }
    message = "";
    dialog?.showModal();
    shown = true;
    look();
    // A plot of another tab waits for its first sweep.
    timer = window.setInterval(look, 300);
  }

  onDestroy(() => window.clearInterval(timer));

  function closed(): void {
    window.clearInterval(timer);
    shown = false;
    canvas = null;
    paper?.replaceChildren();
    onClose();
  }

  function look(): void {
    const pictures = ids.flatMap((id) => read(id) ?? []);
    const found = pictures.map((picture) => picture.id);
    if (found.join() !== ready.join()) {
      ready = found;
      names = Object.fromEntries(pictures.map((picture) => [picture.id, { title: picture.title, device: picture.device }]));
    }
    const next = byStream(pictures.filter(({ id }) => !without.has(id))).map((group) => ({
      key: streamKey(group[0]),
      title: streamTitle(group[0]),
      traces: [...new Map(group.flatMap((tile) => tile.traces).map((trace) => [trace.key, { key: trace.key, name: trace.name, color: trace.color.startsWith("--") ? `var(${trace.color})` : trace.color }])).values()],
    }));
    if (JSON.stringify(next) !== JSON.stringify(streams)) {
      streams = next;
    }
  }

  // Those of the picture, which name the file.
  let kept: TilePicture[] = [];

  function draw(): void {
    const tiles = untrack(() => chosen);
    canvas = null;
    pixels = null;
    paper?.replaceChildren();
    if (tiles.length === 0) {
      return;
    }
    const hidden = new Map([...leftOut].map(([key, traces]) => [key, new Set(traces)]));
    const pictures = tiles.flatMap((id) => read(id) ?? []);
    const drawn = drawPicture(() => pictures, $state.snapshot(settings), { title, note, server }, hidden);
    kept = pictures;
    canvas = drawn;
    pixels = { width: drawn.width, height: drawn.height };
    paper?.replaceChildren(drawn);
  }

  // What is drawn is what is saved; a new sweep does not change it.
  $effect(() => {
    void [chosen.join(), JSON.stringify(settings), title, note, JSON.stringify([...leftOut].map(([key, traces]) => [key, ...traces]))];
    pixels = null; // nothing to save until it is drawn
    message = "";
    if (!shown) {
      return;
    }
    const later = window.setTimeout(draw, 60);
    return () => window.clearTimeout(later);
  });

  function put(patch: Partial<ExportSettings>): void {
    settings = { ...settings, ...patch };
    saveExportSettings(settings);
  }

  function putWidth(input: HTMLInputElement): void {
    const value = Number(input.value);
    const width = settings.unit === "mm" ? value : (value / settings.dpi) * 25.4;
    if (Number.isFinite(width) && width > 0) {
      put({ width: Math.min(width_limits.max, Math.max(width_limits.min, width)) });
    }
    void tick().then(() => (input.value = widthText()));
  }
  const widthText = (): string => (settings.unit === "mm" ? String(+settings.width.toFixed(1)) : String(pixelWidth));

  function toggle(set: SvelteSet<string>, key: string, on: boolean): void {
    if (on) {
      set.delete(key);
    } else {
      set.add(key);
    }
    look();
  }

  function toggleTrace(stream: string, trace: string, on: boolean): void {
    if (!leftOut.has(stream)) {
      leftOut.set(stream, new SvelteSet());
    }
    toggle(leftOut.get(stream)!, trace, on);
  }

  function toggleTab(tiles: { id: string }[], on: boolean): void {
    for (const tile of tiles) {
      toggle(without, tile.id, on);
    }
  }

  const too_large = "The picture is too large for this browser: choose a lower resolution.";

  async function save(): Promise<void> {
    const pictures = kept;
    const blob = canvas === null ? null : await pngOf(canvas, settings.dpi);
    if (blob === null) {
      message = too_large;
      return;
    }
    const devices = [...new Set(pictures.map((picture) => picture.device))];
    const streamIds = [...new Set(pictures.map((picture) => picture.stream.id))];
    const time = pictures.map((picture) => picture.frame.header.time).sort().at(-1) ?? "";
    downloadBlob(blob, exportFileName(devices.length === 1 ? devices[0] : "rfbench", streamIds.length === 1 ? streamIds[0] : "export", time, "png"));
    dialog?.close();
  }

  // Browsers offer it on this computer and over https only.
  const canCopy = typeof navigator.clipboard?.write === "function" && typeof ClipboardItem === "function";

  async function copy(): Promise<void> {
    try {
      const blob = canvas === null ? null : await pngOf(canvas, settings.dpi);
      if (blob === null) {
        message = too_large;
        return;
      }
      await navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]);
      message = "Copied.";
    } catch {
      message = "The browser did not allow copying.";
    }
  }

  const contents = [
    ["settings", "Settings"],
    ["traces", "Trace table"],
    ["markers", "Markers"],
    ["results", "Measurements and limits"],
  ] as const;
</script>

<dialog bind:this={dialog} data-offline class="calibration export" aria-label="Export" onclose={closed}>
  {#if shown}
    <div class="sides">
      <div class="options">
        <h3>Export</h3>
        <fieldset>
          <legend>Plots</legend>
          {#each tabs as tab, at (at)}
            {@const usable = tab.tiles.filter((tile) => ready.includes(tile.id))}
            {@const several = new Set(usable.map((tile) => names[tile.id].device)).size > 1}
            {@const on = usable.filter((tile) => !without.has(tile.id)).length}
            {#if tabs.length > 1}
              <label class="head">
                <input type="checkbox" checked={on > 0} indeterminate={on > 0 && on < usable.length} disabled={usable.length === 0} onchange={(event) => toggleTab(tab.tiles, event.currentTarget.checked)} />
                {tab.title}
              </label>
            {/if}
            {#each tab.tiles as tile (tile.id)}
              {@const held = ready.includes(tile.id)}
              <label class:inner={tabs.length > 1}>
                <input type="checkbox" checked={held && !without.has(tile.id)} disabled={!held} onchange={(event) => toggle(without, tile.id, event.currentTarget.checked)} />
                <span>{!held ? `${tile.title} – no data yet` : several ? `${names[tile.id].title} · ${names[tile.id].device}` : names[tile.id].title}</span>
              </label>
            {/each}
          {/each}
        </fieldset>
        {#if streams.some((stream) => stream.traces.length > 0)}
          <fieldset>
            <legend>Traces</legend>
            {#each streams.filter((stream) => stream.traces.length > 0) as stream (stream.key)}
              <div class="stream" role="group" aria-label={stream.title}>
                {#if streams.length > 1}<span class="head">{stream.title}</span>{/if}
                <div class="traces">
                  {#each stream.traces as trace (trace.key)}
                    <label>
                      <input type="checkbox" checked={leftOut.get(stream.key)?.has(trace.key) !== true} onchange={(event) => toggleTrace(stream.key, trace.key, event.currentTarget.checked)} />
                      <span class="swatch" style:background={trace.color}></span>{trace.name}
                    </label>
                  {/each}
                </div>
              </div>
            {/each}
          </fieldset>
        {/if}
        <fieldset>
          <legend>Contents</legend>
          {#each contents as [id, label] (id)}
            <label><input type="checkbox" checked={settings[id]} onchange={(event) => put({ [id]: event.currentTarget.checked })} /> {label}</label>
          {/each}
          <div class="grid">
            <label for="export-title">Title</label>
            <input id="export-title" type="text" bind:value={title} placeholder="automatic" />
            <label for="export-note">Note</label>
            <textarea id="export-note" rows="2" bind:value={note}></textarea>
          </div>
        </fieldset>
        <fieldset>
          <legend>Page</legend>
          <div class="grid">
            <label for="export-width">Width</label>
            <span class="pair">
              <input id="export-width" type="number" min="0" step="any" value={widthText()} onchange={(event) => putWidth(event.currentTarget)} />
              <select aria-label="Unit of the width" value={settings.unit} onchange={(event) => put({ unit: event.currentTarget.value as "mm" | "px" })}>
                <option value="mm">mm</option>
                <option value="px">px</option>
              </select>
            </span>
            <label for="export-dpi">Resolution</label>
            <select id="export-dpi" value={settings.dpi} onchange={(event) => put({ dpi: Number(event.currentTarget.value) })}>
              {#each resolutions as dpi (dpi)}<option value={dpi}>{dpi} dpi</option>{/each}
            </select>
            <label for="export-aspect">Plot shape</label>
            <select id="export-aspect" value={settings.aspect} onchange={(event) => put({ aspect: event.currentTarget.value as ExportSettings["aspect"] })}>
              <option value="screen">As on screen</option>
              {#each Object.keys(aspects) as aspect (aspect)}<option value={aspect}>{aspect}</option>{/each}
            </select>
            <label for="export-columns">Plots in a row</label>
            <select id="export-columns" value={settings.columns} onchange={(event) => put({ columns: Number(event.currentTarget.value) })}>
              <option value={0}>Automatic</option>
              {#each [1, 2, 3] as count (count)}<option value={count}>{count}</option>{/each}
            </select>
            <label for="export-colors">Colours</label>
            <select id="export-colors" value={settings.colors} onchange={(event) => put({ colors: event.currentTarget.value as ExportSettings["colors"] })}>
              <option value="light">Light</option>
              <option value="dark">Dark</option>
            </select>
          </div>
        </fieldset>
      </div>
      <div class="preview" role="img" aria-label="Preview">
        <div class="paper" bind:this={paper}></div>
        {#if chosen.length === 0}<p>No plot is chosen.</p>{/if}
      </div>
    </div>
    <div class="bar">
      <span class="size" data-testid="export-size">{pixels === null ? "" : `${pixels.width} × ${pixels.height} px`}</span>
      {#if message !== ""}<span role="status">{message}</span>{/if}
      <span class="spacer"></span>
      <button title="Draw the newest sweeps" disabled={pixels === null} onclick={draw}>Update</button>
      {#if canCopy}<button disabled={pixels === null} onclick={() => void copy()}>Copy</button>{/if}
      <button class="primary" disabled={pixels === null} onclick={() => void save()}>Save PNG</button>
      <button onclick={() => dialog?.close()}>Close</button>
    </div>
  {/if}
</dialog>

<style>
  dialog.export {
    width: min(76rem, calc(100vw - 1rem));
    height: min(56rem, calc(100dvh - 1rem));
    overflow: hidden;
  }
  dialog.export[open] {
    display: flex;
    flex-direction: column;
  }
  .sides {
    flex: 1;
    min-height: 0;
    display: flex;
    gap: var(--pad);
  }
  .options {
    flex: none;
    width: 19rem;
    overflow: auto;
    scrollbar-gutter: stable;
  }
  .preview {
    flex: 1;
    min-width: 0;
    overflow: auto;
    padding: var(--pad);
    background: var(--surface-2);
    border-radius: var(--radius);
  }
  .paper :global(canvas) {
    display: block;
    width: 100%;
    box-shadow: var(--shadow);
  }
  fieldset {
    border: none;
    padding: 0;
    margin: 0 0 var(--pad);
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  legend {
    padding: 0;
    margin-bottom: 2px;
    font-weight: 600;
  }
  label:has(input[type="checkbox"]) {
    display: flex;
    align-items: center;
    gap: 6px;
  }
  .inner {
    padding-left: 1.2rem;
  }
  .stream {
    margin-bottom: var(--gap);
  }
  .stream .head {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .traces {
    display: flex;
    flex-wrap: wrap;
    gap: 2px 12px;
  }
  .swatch {
    width: 14px;
    height: 3px;
  }
  .grid input,
  .grid select,
  .grid textarea {
    box-sizing: border-box;
    width: 100%;
    min-width: 0;
  }
  .grid textarea {
    resize: vertical;
    padding: 4px 8px;
    font: inherit;
    color: inherit;
    background: var(--surface);
    border: var(--border-w) solid var(--border-control);
    border-radius: var(--radius);
  }
  .pair {
    display: flex;
    gap: var(--gap);
  }
  .pair select {
    flex: none;
    width: 4.5rem;
  }
  .bar {
    align-items: center;
  }
  .size {
    color: var(--text-dim);
  }
  @media (max-width: 45rem) {
    .sides {
      flex-direction: column;
      overflow: auto;
    }
    .options {
      width: auto;
      overflow: visible;
    }
    .preview {
      flex: none;
    }
  }
</style>
