<script lang="ts">
  import { onMount } from "svelte";
  import { errorMessage, formatValue } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let { client, deviceId }: { client: ProtocolClient; deviceId: string } = $props();

  /** One parameter of the `device.schema` event; only the fields the plain list needs. */
  interface SchemaParameter {
    id: string;
    unit?: string;
  }

  interface SchemaEvent {
    device: string;
    schema: { parameters?: SchemaParameter[] };
  }

  interface ValuesEvent {
    device: string;
    values: Record<string, unknown>;
  }

  let values = $state<Record<string, unknown>>({});
  let units = $state<Record<string, string>>({});
  let error = $state<string | null>(null);
  let refreshing = $state(false);

  onMount(() => {
    // Watching sends the cached schema and all values (doc/server.md#threads); the events keep the list current.
    const unsubscribe = [
      client.on("device.schema", (params) => {
        const event = params as SchemaEvent;
        if (event.device !== deviceId) {
          return;
        }
        const next: Record<string, string> = {};
        for (const parameter of event.schema.parameters ?? []) {
          next[parameter.id] = parameter.unit ?? "";
        }
        units = next;
      }),
      client.on("device.values", (params) => {
        const event = params as ValuesEvent;
        if (event.device !== deviceId) {
          return;
        }
        values = { ...values, ...event.values };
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
      const result = await client.request<{ values: Record<string, unknown> }>("device.read", {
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
<button onclick={refresh} disabled={refreshing}>Refresh</button>
{#if ids.length === 0}
  <p>No values yet.</p>
{:else}
  <ul aria-label="Device values">
    {#each ids as id (id)}
      <li>
        {id} = {formatValue(values[id])}{units[id] === undefined || units[id] === "" ? "" : ` ${units[id]}`}
      </li>
    {/each}
  </ul>
{/if}