<script lang="ts">
  import { onMount } from "svelte";
  import { scheduleDiscovery } from "./lib/discovery";
  import { formatQuantity, errorMessage } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let { client, onOpen, opening }: { client: ProtocolClient; onOpen: (address: string) => void; opening: boolean } = $props();

  /** One whose metadata is unreadable has `error` and no facts. */
  interface Recording {
    name: string;
    address: string;
    recording: boolean;
    error?: string;
    device?: string;
    datetime?: string;
    center?: number;
    sample_rate?: number;
    channels?: number;
    seconds?: number;
    bytes?: number;
    gaps?: number;
  }

  interface Log {
    name: string;
    device?: string;
    started?: string;
    entries: number;
    bytes: number;
    active: boolean;
  }

  let recordings = $state<Recording[] | null>(null);
  let logs = $state<Log[]>([]);
  let failure = $state("");
  let readFailure = $state("");

  const load = async (): Promise<void> => {
    recordings = (await client.request<{ recordings: Recording[] }>("recordings.list")).recordings;
    logs = (await client.request<{ logs: Log[] }>("monitor.logs")).logs;
  };

  async function remove(name: string): Promise<void> {
    if (!window.confirm(`Delete the recording ${name}? Both of its files are removed.`)) {
      return;
    }
    failure = "";
    try {
      await client.request("recordings.delete", { name });
      await load();
    } catch (reason) {
      failure = errorMessage(reason);
    }
  }

  async function removeLog(name: string): Promise<void> {
    if (!window.confirm(`Delete the monitor log ${name}?`)) {
      return;
    }
    failure = "";
    try {
      await client.request("monitor.delete", { name });
      await load();
    } catch (reason) {
      failure = errorMessage(reason);
    }
  }

  const quantity = (value: number | undefined, unit: string): string => (value === undefined ? "" : formatQuantity(value, unit, 6));
  const date = (datetime: string | undefined): string => (datetime ? new Date(datetime).toLocaleString() : "");
  const file = (name: string, extension: string): string => `/recordings/${encodeURIComponent(name)}.${extension}`;

  // A recording starts and ends without this page hearing of it.
  onMount(() => {
    const stop = scheduleDiscovery(
      async () => {
        await load();
        readFailure = "";
      },
      (reason) => {
        readFailure = errorMessage(reason);
      },
    );
    const offLost = client.on("connection.lost", () => {
      stop();
      readFailure = "";
    });
    return () => {
      stop();
      offLost();
    };
  });
</script>

{#each [failure, readFailure].filter((text) => text !== "") as text, at (at)}
  <p role="alert">{text}</p>
{/each}
{#if recordings !== null && recordings.length > 0}
  <h2>Recordings</h2>
  <div class="scroll">
    <table>
      <caption class="sr-only">Recordings</caption>
      <thead>
        <tr>
          <th>Recording</th>
          <th>Center</th>
          <th>Channels</th>
          <th>Sample rate</th>
          <th>Length</th>
          <th>Size</th>
          <th>Actions</th>
        </tr>
      </thead>
      <tbody>
        {#each recordings as entry (entry.name)}
          <tr>
            <td>
              <span class="name">{entry.name}</span>
              {#if entry.error !== undefined}
                <span class="detail">{entry.error}</span>
              {:else}
                <span class="detail">{entry.device}</span>
                <span class="detail">{date(entry.datetime)}{entry.gaps ? `, gaps: ${entry.gaps}` : ""}{entry.recording ? ", recording" : ""}</span>
              {/if}
            </td>
            <td>{quantity(entry.center, "Hz")}</td>
            <td>{entry.channels}</td>
            <td>{quantity(entry.sample_rate, "S/s")}</td>
            <td>{quantity(entry.seconds, "s")}</td>
            <td>{quantity(entry.bytes, "B")}</td>
            <td class="actions">
              <button aria-label={`Open ${entry.name}`} disabled={opening || entry.recording || entry.error !== undefined} onclick={() => onOpen(entry.address)}>Open</button>
              <a href={file(entry.name, "sigmf-data")} download aria-label={`Download the data of ${entry.name}`}>Data</a>
              <a href={file(entry.name, "sigmf-meta")} download aria-label={`Download the metadata of ${entry.name}`}>Meta</a>
              <button aria-label={`Delete ${entry.name}`} disabled={entry.recording} onclick={() => remove(entry.name)}>Delete</button>
            </td>
          </tr>
        {/each}
      </tbody>
    </table>
  </div>
{/if}
{#if logs.length > 0}
  <h2>Monitor logs</h2>
  <div class="scroll">
    <table>
      <caption class="sr-only">Monitor logs</caption>
      <thead>
        <tr><th>Log</th><th>Entries</th><th>Size</th><th>Actions</th></tr>
      </thead>
      <tbody>
        {#each logs as entry (entry.name)}
          <tr>
            <td>
              <span class="name">{entry.name}</span>
              <span class="detail">{entry.device}</span>
              <span class="detail">{date(entry.started)}{entry.active ? ", running" : ""}</span>
            </td>
            <td>{entry.entries}</td>
            <td>{quantity(entry.bytes, "B")}</td>
            <td class="actions">
              <a href={`/monitors/${encodeURIComponent(entry.name)}.jsonl`} download aria-label={`Download the log ${entry.name}`}>Download</a>
              <button aria-label={`Delete ${entry.name}`} disabled={entry.active} onclick={() => removeLog(entry.name)}>Delete</button>
            </td>
          </tr>
        {/each}
      </tbody>
    </table>
  </div>
{/if}

<style>
  h2 {
    margin: 28px 0 10px;
    font-size: 16px;
  }
  .scroll {
    overflow-x: auto;
  }
  .name {
    display: block;
    font-weight: 600;
    overflow-wrap: anywhere;
  }
  .detail {
    display: block;
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .actions {
    white-space: nowrap;
  }
  .actions > * {
    margin-right: 0.4rem;
  }
</style>
