<script lang="ts">
  import { onMount } from "svelte";
  import Panel from "./Panel.svelte";
  import Plot from "./Plot.svelte";
  import { errorMessage, formatQuantity, formatValue } from "./lib/format";
  import type { JsonValue, SchemaJson } from "./lib/panel";
  import type { ProtocolClient } from "./lib/protocol";

  let { client, deviceId, clientId }: { client: ProtocolClient; deviceId: string; clientId: string } = $props();

  interface SchemaEvent {
    device: string;
    schema: SchemaJson;
  }

  interface ValuesEvent {
    device: string;
    values: Record<string, JsonValue>;
  }

  /** The params of the `device.busy` event (doc/protocol.md). */
  interface BusyEvent {
    device: string;
    busy: boolean;
    until: string | null;
  }

  let values = $state<Record<string, JsonValue>>({});
  let schema = $state<SchemaJson | null>(null);
  let units = $state<Record<string, string>>({});
  let error = $state<string | null>(null);
  let refreshing = $state(false);
  // The settings sequence of the last write; frames older than it are drawn greyed (doc/webui.md#screens).
  let lastWriteSequence = $state(0);
  let busy = $state<{ until: string | null } | null>(null);
  let now = $state(Date.now());

  const traceStreams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace"));

  // The countdown ticks every second while the busy state has an end in sight.
  $effect(() => {
    if (busy === null || busy.until === null) {
      return;
    }
    // Refresh now so the first render of a new countdown is not computed from a stale tick.
    now = Date.now();
    const timer = setInterval(() => {
      now = Date.now();
    }, 1000);
    return () => clearInterval(timer);
  });

  const busyText = $derived.by(() => {
    if (busy === null) {
      return "";
    }
    if (busy.until === null) {
      return "busy";
    }
    const end = Date.parse(busy.until);
    const left = Math.max(0, Math.ceil((end - now) / 1000));
    const clock = new Date(end).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
    return `busy until ${clock} (${left} s)`;
  });

  /** Records the settings sequence of a write so the plots can grey older frames. */
  const onSettingsSequence = (sequence: number): void => {
    lastWriteSequence = sequence;
  };

  onMount(() => {
    // Watching sends the cached schema and all values (doc/server.md#threads); the events keep the panel current.
    const unsubscribe = [
      client.on("device.schema", (params) => {
        const event = params as SchemaEvent;
        if (event.device !== deviceId) {
          return;
        }
        schema = event.schema;
        const next: Record<string, string> = {};
        for (const parameter of event.schema.parameters ?? []) {
          next[parameter.id] = parameter.unit ?? "";
        }
        units = next;
        values = Object.fromEntries(Object.entries(values).filter(([valueId]) => valueId in next));
        // Every trace stream gets its frames ("latest"), every other stream none (doc/protocol.md#delivery).
        const streams: Record<string, string> = {};
        for (const stream of event.schema.streams ?? []) {
          streams[stream.id] = (stream.kind ?? "trace") === "trace" ? "latest" : "none";
        }
        client
          .request("device.watch", { device: deviceId, streams })
          .catch((reason: unknown) => {
            console.error("device.watch failed", reason);
          });
      }),
      client.on("device.values", (params) => {
        const event = params as ValuesEvent;
        if (event.device !== deviceId) {
          return;
        }
        values = { ...values, ...event.values };
      }),
      client.on("device.busy", (params) => {
        const event = params as BusyEvent;
        if (event.device === deviceId) {
          busy = event.busy ? { until: event.until ?? null } : null;
        }
      }),
    ];
    client
      .request("device.watch", { device: deviceId })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
      });
    return () => {
      for (const off of unsubscribe) {
        off();
      }
      // The screen stops watching when it goes away; an error here means the device closed already.
      void client
        .request("device.unwatch", { device: deviceId })
        .catch((reason: unknown) => {
          console.error("device.unwatch failed", reason);
        });
    };
  });

  // Refresh reads every value from the device (doc/webui.md#screens).
  const refresh = async (): Promise<void> => {
    refreshing = true;
    error = null;
    try {
      const result = await client.request<{ values: Record<string, JsonValue> }>("device.read", {
        device: deviceId,
        ids: [],
        refresh: true,
      });
      values = { ...values, ...result.values };
    } catch (reason) {
      error = errorMessage(reason);
    }
    refreshing = false;
  };

  const ids = $derived(Object.keys(values).sort());
</script>

<h2>Device {deviceId}</h2>
<p><a href="#/">All devices</a></p>
{#if error !== null}
  <p role="alert">{error}</p>
{/if}
<div class="device-bar">
  <button onclick={refresh} disabled={refreshing}>Refresh</button>
  {#if busy !== null}
    <span class="busy" role="status">{busyText}</span>
  {/if}
</div>
<div class="device-layout">
  <div class="panel-column">
    <Panel {client} deviceId={deviceId} {clientId} {values} {schema} onSettingsSequence={onSettingsSequence} />
  </div>
  <div class="plots-column">
    {#if schema !== null}
      {#if traceStreams.length === 0}
        <p>No trace streams.</p>
      {:else}
        {#each traceStreams as stream (stream.id)}
          <Plot {client} deviceId={deviceId} {stream} {schema} {lastWriteSequence} {values} />
        {/each}
      {/if}
    {/if}
  </div>
</div>
{#if ids.length === 0}
  <p>No values yet.</p>
{:else}
  <ul aria-label="Device values">
    {#each ids as id (id)}
      <li>
        {id} = {typeof values[id] === "number" ? formatQuantity(values[id], units[id] ?? "") : formatValue(values[id])}
      </li>
    {/each}
  </ul>
{/if}

<style>
  .device-bar {
    display: flex;
    gap: 0.5rem;
    align-items: center;
  }
  .device-layout {
    display: flex;
    gap: 1rem;
    align-items: flex-start;
  }
  .panel-column,
  .plots-column {
    flex: 1 1 0;
    min-width: 0;
  }
</style>
