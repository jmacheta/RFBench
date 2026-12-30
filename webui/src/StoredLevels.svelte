<script lang="ts">
  import { base64Blob, downloadBlob } from "./lib/download";
  import { rangeText, type levelInput, type LevelSummary } from "./lib/level";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, list, active, input, attempt, refresh }: {
    session: DeviceSession;
    list: LevelSummary[];
    active: string | null;
    input: ReturnType<typeof levelInput>;
    attempt: (work: () => Promise<unknown>) => Promise<void>;
    refresh: () => Promise<void>;
  } = $props();

  let editing = $state<{ name: string; to: string } | null>(null);
  let deleting = $state<string | null>(null);

  function manage(method: "calibration.level.load" | "calibration.level.clear" | "calibration.level.rename" | "calibration.level.delete", params: Record<string, unknown> = {}): void {
    editing = null;
    deleting = null;
    void attempt(async () => {
      await session.client.request(method, { device: session.deviceId, ...params });
      await refresh();
    });
  }

  function exportFile(wanted: string): void {
    void attempt(async () => {
      const { file } = await session.client.request<{ file: { base64: string } }>("calibration.level.export", { device: session.deviceId, name: wanted });
      downloadBlob(base64Blob(file.base64, "application/json"), `level-${wanted}.json`);
    });
  }
</script>

<h4>Stored calibrations</h4>
{#if list.length === 0}
  <p class="dim">None yet.</p>
{:else}
  <ul class="stored" aria-label="Stored calibrations">
    {#each list as entry (entry.name)}
      <li>
        <div>
          <strong>{entry.name}</strong>{entry.name === active ? " (in use)" : ""}
          <span class="dim">{entry.problem ?? [entry.time?.slice(0, 10), entry.source, rangeText(entry, input)].filter((part) => part).join(", ")}</span>
        </div>
        <div class="bar">
          {#if editing?.name === entry.name}
            <input aria-label="New name of {entry.name}" bind:value={editing.to} onkeydown={(event) => { if (event.key === "Enter") { manage("calibration.level.rename", { name: entry.name, to: editing!.to }); } }} />
            <button onclick={() => manage("calibration.level.rename", { name: entry.name, to: editing!.to })}>Apply</button>
            <button onclick={() => (editing = null)}>Keep</button>
          {:else if deleting === entry.name}
            <span>Delete {entry.name}?</span>
            <button onclick={() => manage("calibration.level.delete", { name: entry.name })}>Delete</button>
            <button onclick={() => (deleting = null)}>Keep</button>
          {:else}
            <button aria-label="Use {entry.name}" disabled={entry.name === active || entry.problem !== undefined} onclick={() => manage("calibration.level.load", { name: entry.name })}>Use</button>
            <button aria-label="Rename {entry.name}" disabled={entry.problem !== undefined} onclick={() => (editing = { name: entry.name, to: entry.name })}>Rename</button>
            <button aria-label="Delete {entry.name}" onclick={() => (deleting = entry.name)}>Delete…</button>
            <button aria-label="Export {entry.name}" disabled={entry.problem !== undefined} onclick={() => exportFile(entry.name)}>Export</button>
          {/if}
        </div>
      </li>
    {/each}
  </ul>
  <div class="bar">
    <button disabled={active === null} onclick={() => manage("calibration.level.clear")}>Do not use any</button>
  </div>
{/if}

<style>
  .dim {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .stored {
    list-style: none;
    padding: 0;
  }
  .stored li {
    border-top: var(--border-w) solid var(--border);
    padding: var(--gap) 0;
  }
</style>
