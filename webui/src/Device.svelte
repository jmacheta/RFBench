<script lang="ts">
  import { onMount } from "svelte";
  import Panel from "./Panel.svelte";
  import Plot from "./Plot.svelte";
  import SoftkeyBar from "./SoftkeyBar.svelte";
  import { recallDiscovered, type DiscoveredDevice } from "./lib/discovered";
  import { errorMessage, formatQuantity, formatValue } from "./lib/format";
  import { displayName } from "./lib/name";
  import { settingsEntries } from "./lib/settings";
  import type { ActionModel, JsonValue, SchemaJson } from "./lib/panel";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    clientId,
    scheme,
  }: { client: ProtocolClient; deviceId: string; clientId: string; scheme: "light" | "dark" } = $props();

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

  /** The params of the `device.control` event (doc/protocol.md). */
  interface ControlEvent {
    device: string;
    controller: string | null;
  }

  /** The params of the `operation.progress` event (doc/protocol.md). */
  interface ProgressEvent {
    operation: string;
    fraction: number | null;
    note?: string;
  }

  /** The params of the `operation.done` event (doc/protocol.md). */
  interface DoneEvent {
    operation: string;
    result?: Record<string, JsonValue>;
    error?: { code: string; message: string; target?: string };
  }

  /** The result entries of one `device.run` response. */
  interface RunResult {
    operation: string;
  }

  /** One operation that runs; the status strip shows its progress and its Cancel button. */
  interface Running {
    label: string;
    fraction: number | null;
    note: string;
    cancellable: boolean;
  }

  let values = $state<Record<string, JsonValue>>({});
  let schema = $state<SchemaJson | null>(null);
  let units = $state<Record<string, string>>({});
  let error = $state<string | null>(null);
  let refreshing = $state(false);
  // The address `devices.list` gave this device and what the last discovery found at it; together they name the device
  // by the display name of doc/plan.md#p5n, because `devices.list` carries no serial.
  let address = $state<string | null>(null);
  let discovered = $state<DiscoveredDevice | null>(null);
  // The settings sequence of the last write; frames older than it are drawn greyed (doc/webui.md#screens).
  let lastWriteSequence = $state(0);
  let busy = $state<{ until: string | null } | null>(null);
  let now = $state(Date.now());
  // The control holder; the panel and the softkey bar write only while this client holds the device.
  // undefined: no `device.control` event heard yet, which reads as "no control" until one arrives.
  let controller = $state<string | null | undefined>(undefined);
  let sawControlEvent = false;
  let takeError = $state<string | null>(null);
  // The open softkey group and the Details pane, both closed by default: a key opens only its group's fields, as on
  // an analyzer's menu (doc/plan.md#p5l).
  let openGroup = $state<string | null>(null);
  let detailsOpen = $state(false);
  // The operations this client runs and the outcome of the last one; the status strip shows them whichever group
  // is open or closed (doc/plan.md#p5l).
  let running = $state<Record<string, Running>>({});
  let operationStatus = $state<{ label: string; text: string; error: boolean } | null>(null);
  // The server queues an operation's `done` event before its `device.run` answer (device_manager.cpp), so a fast
  // operation can finish before its answer arrives; the ids seen done must not register afterwards.
  const finished = new Set<string>();

  const traceStreams = $derived((schema?.streams ?? []).filter((stream) => (stream.kind ?? "trace") === "trace"));
  const hasControl = $derived(controller !== undefined && controller === clientId);
  // The heading names the device by its display name, the session id only as a tooltip on it (doc/plan.md#p5n).
  const deviceName = $derived(
    discovered !== null
      ? displayName(discovered.label, discovered.serial, address ?? deviceId)
      : (schema?.device_label ?? deviceId),
  );

  // The settings line above the plot (doc/plan.md#p5l): the current settings, values in the SI-prefix form.
  const settings = $derived(schema === null ? [] : settingsEntries(schema, values));

  // The device state on the settings line: whether the device sweeps on its own or only when armed (doc/plan.md#p5l).
  const deviceState = $derived.by(() => {
    if (schema === null) {
      return null;
    }
    const parameter = (schema.parameters ?? []).find((candidate) => candidate.tag === "spectrum.continuous");
    if (parameter === undefined) {
      return null;
    }
    const value = values[parameter.id];
    return typeof value === "boolean" ? (value ? "continuous" : "armed") : null;
  });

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

  // The status strip shows itself while the device is busy, an operation runs or an outcome waits to be seen.
  const stripVisible = $derived(busy !== null || Object.keys(running).length > 0 || operationStatus !== null);

  /**
   * Opens or closes a softkey group: the pressed key toggles it, another key replaces it, Esc closes it.
   *
   * @param id the id of the pressed key
   */
  function toggleGroup(id: string): void {
    openGroup = openGroup === id ? null : id;
  }

  /** Closes the open group on Escape, as an analyzer's menu does. */
  function onKeydown(event: KeyboardEvent): void {
    if (event.key === "Escape" && openGroup !== null) {
      openGroup = null;
    }
  }

  /** Records the settings sequence of a write so the plots can grey older frames. */
  const onSettingsSequence = (sequence: number): void => {
    lastWriteSequence = sequence;
  };

  /**
   * The result of a finished operation as text: every entry as `id = value`.
   *
   * @param result the `operation.done` result
   *
   * @return the text shown in the status strip
   */
  function formatResult(result: Record<string, JsonValue>): string {
    const entries = Object.entries(result);
    return entries.length === 0 ? "done" : entries.map(([id, value]) => `${id} = ${formatValue(value)}`).join(", ");
  }

  /**
   * Sends `device.run` and records the operation, so that its progress and its done find it.
   *
   * @param action the action to run
   */
  async function runAction(action: ActionModel): Promise<void> {
    try {
      const result = await client.request<RunResult>("device.run", {
        device: deviceId,
        action: action.id,
        arguments: {},
      });
      if (finished.has(result.operation)) {
        return; // the done event arrived before the answer; the status strip already shows the outcome
      }
      running[result.operation] = { label: action.label, fraction: null, note: "", cancellable: action.cancellable };
    } catch (reason) {
      operationStatus = { label: action.label, text: errorMessage(reason), error: true };
    }
  }

  /**
   * Asks the server to cancel a running operation; its done event then reports it as cancelled.
   *
   * @param operation the operation id
   */
  function cancelOperation(operation: string): void {
    client
      .request("operation.cancel", { operation })
      .catch((reason: unknown) => {
        operationStatus = { label: running[operation]?.label ?? operation, text: errorMessage(reason), error: true };
      });
  }

  /** Takes control of the device; a `busy` error names the holder and is shown. */
  async function takeControl(): Promise<void> {
    takeError = null;
    try {
      await client.request("device.take_control", { device: deviceId });
    } catch (reason) {
      takeError = errorMessage(reason);
    }
  }

  /** Releases control; the `device.control` events of the watchers show the change. */
  async function releaseControl(): Promise<void> {
    takeError = null;
    try {
      await client.request("device.release_control", { device: deviceId });
    } catch (reason) {
      takeError = errorMessage(reason);
    }
  }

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
      client.on("device.control", (params) => {
        const event = params as ControlEvent;
        if (event.device === deviceId) {
          sawControlEvent = true;
          controller = event.controller ?? null;
        }
      }),
      client.on("operation.progress", (params) => {
        const event = params as ProgressEvent;
        const held = running[event.operation];
        if (held !== undefined) {
          held.fraction = event.fraction ?? null;
          held.note = event.note ?? "";
        }
      }),
      client.on("operation.done", (params) => {
        const event = params as DoneEvent;
        finished.add(event.operation);
        const held = running[event.operation];
        if (held === undefined) {
          // The done event outran the answer of an instant operation: name it by its id, the label never arrived.
          operationStatus =
            event.error !== undefined
              ? { label: event.operation, text: event.error.message === "" ? event.error.code : event.error.message, error: true }
              : { label: event.operation, text: formatResult(event.result ?? {}), error: false };
          return;
        }
        delete running[event.operation];
        operationStatus =
          event.error !== undefined
            ? {
                label: held.label,
                text: event.error.message === "" ? event.error.code : event.error.message,
                error: true,
              }
            : { label: held.label, text: formatResult(event.result ?? {}), error: false };
      }),
    ];
    client
      .request("device.watch", { device: deviceId })
      .catch((reason: unknown) => {
        error = errorMessage(reason);
      });
    // The server does not replay the control holder on watch, so the screen asks devices.list once on entry; a
    // device.control event that already arrived wins over the answer. The answer also gives the address, which names
    // the device together with what the last discovery cached at it.
    client
      .request<{ devices: { device: string; address: string; controller: string | null }[] }>("devices.list")
      .then((result) => {
        const entry = result.devices.find((device) => device.device === deviceId);
        if (entry === undefined) {
          return;
        }
        address = entry.address;
        discovered = recallDiscovered(entry.address);
        if (!sawControlEvent) {
          controller = entry.controller ?? null;
        }
      })
      .catch(() => {
        // The bootstrap is best-effort; the device.control events keep the screen correct.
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

<svelte:window onkeydown={onKeydown} />

<div class="device-screen">
  <div class="device-topbar">
    <h2 title={deviceId}>{deviceName}</h2>
    <a href="#/">All devices</a>
    <span class="spacer"></span>
    {#if hasControl}
      <button onclick={releaseControl}>Release control</button>
    {:else}
      <button onclick={takeControl}>Take control</button>
    {/if}
    <button onclick={refresh} disabled={refreshing}>Refresh</button>
  </div>
  {#if error !== null}
    <p role="alert">{error}</p>
  {/if}
  {#if takeError !== null}
    <p role="alert">{takeError}</p>
  {/if}
  {#if settings.length > 0 || deviceState !== null}
    <p class="settings-line" aria-label="Current settings">
      {#each settings as setting (setting.label)}
        <span class="setting">
          <span class="setting-label">{setting.label}</span>
          <span class="setting-value">{setting.text}</span>
        </span>
      {/each}
      {#if deviceState !== null}
        <span class="setting">
          <span class="setting-label">State</span>
          <span class="setting-value">{deviceState}</span>
        </span>
      {/if}
    </p>
  {/if}
  <!-- The status strip under the settings line: the busy countdown, the running operations with their Cancel keys
       and the outcome of the last one, visible whichever group is open or closed (doc/plan.md#p5l). -->
  {#if stripVisible}
    <div class="status-strip" role="status" aria-label="Operation status">
      {#if busy !== null}
        <span class="busy">{busyText}</span>
      {/if}
      {#each Object.entries(running) as [operationId, op] (operationId)}
        <span class="operation">
          <span>{op.label}</span>
          {#if op.fraction !== null}
            <progress value={op.fraction} max={1}></progress>
          {:else}
            <progress></progress>
          {/if}
          {#if op.note !== ""}
            <span class="note">{op.note}</span>
          {/if}
          {#if op.cancellable}
            <button onclick={() => cancelOperation(operationId)}>Cancel</button>
          {/if}
        </span>
      {/each}
      {#if operationStatus !== null}
        <span class={operationStatus.error ? "operation-error" : "operation-result"}>
          {operationStatus.label}: {operationStatus.text}
        </span>
      {/if}
    </div>
  {/if}
  <!-- The analyzer view (doc/plan.md#p5l): the sidebar holds the group keys and the open group's fields, the plot
       takes the rest; the sidebar scrolls on its own when a group has more fields than fit. -->
  <div class="work-area">
    <div class="key-zone">
      {#if schema !== null}
        <SoftkeyBar {schema} {openGroup} onToggle={toggleGroup} {detailsOpen} onToggleDetails={() => (detailsOpen = !detailsOpen)} />
      {/if}
    </div>
    <div class="fields-zone">
      {#if schema !== null && openGroup !== null}
        <Panel {client} deviceId={deviceId} {values} {schema} {hasControl} {openGroup} onSettingsSequence={onSettingsSequence} onRun={runAction} />
      {/if}
    </div>
    <div class="plot-zone">
      {#if schema === null}
        <p>Waiting for the device schema…</p>
      {:else if traceStreams.length === 0}
        <p>No trace streams.</p>
      {:else}
        {#each traceStreams as stream (stream.id)}
          <Plot {client} deviceId={deviceId} {stream} {schema} {lastWriteSequence} {values} {scheme} showProvenance={detailsOpen} />
        {/each}
      {/if}
      <!-- Room for the traces, markers and measurements of the later steps (doc/plan.md#p6, P5m). -->
      <div class="future-area" aria-label="Room for traces, markers and measurements">Traces, markers and measurements appear here</div>
    </div>
  </div>
  {#if detailsOpen}
    <div class="details-zone">
      {#if ids.length === 0}
        <p>No values yet.</p>
      {:else}
        <ul class="values-list" aria-label="Device values">
          {#each ids as id (id)}
            <li>
              {id} = {typeof values[id] === "number" ? formatQuantity(values[id], units[id] ?? "") : formatValue(values[id])}
            </li>
          {/each}
        </ul>
      {/if}
    </div>
  {/if}
</div>

<style>
  .device-screen {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    overflow: hidden;
  }
  .device-topbar {
    display: flex;
    align-items: center;
    gap: var(--gap);
    flex-wrap: wrap;
    flex: none;
  }
  .device-topbar h2 {
    margin: 0;
  }
  .spacer {
    margin-left: auto;
  }
  .settings-line {
    display: flex;
    flex-wrap: wrap;
    gap: 0.25rem 1.25rem;
    background: var(--readout-bg);
    color: var(--readout-text);
    font-family: var(--font-readout);
    border-radius: var(--radius);
    padding: 0.4rem 0.8rem;
    margin: 0;
    flex: none;
  }
  .setting {
    white-space: nowrap;
  }
  .setting-label {
    opacity: 0.7;
    margin-right: 0.4em;
    font-size: 0.85em;
  }
  .setting-value {
    font-weight: 600;
  }
  .status-strip {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.5rem 1.25rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.25rem 0.8rem;
    margin: 0;
    flex: none;
  }
  .operation {
    display: flex;
    gap: 0.5rem;
    align-items: center;
  }
  .note {
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .operation-error {
    color: #d13c1e;
  }
  .operation-result {
    color: var(--text-dim);
  }
  /* The device view's three zones (doc/plan.md#p5l): the sidebar of keys and fields left, the plot right; the
     sidebar's fields scroll on their own so the page never does. */
  .work-area {
    flex: 1;
    min-height: 0;
    display: grid;
    gap: var(--gap);
    grid-template-areas:
      "keys plot"
      "fields plot";
    grid-template-columns: 12.5rem minmax(0, 1fr);
    grid-template-rows: auto minmax(0, 1fr);
  }
  .key-zone {
    grid-area: keys;
    min-height: 0;
    overflow-y: auto;
  }
  .fields-zone {
    grid-area: fields;
    min-height: 0;
    overflow-y: auto;
  }
  .plot-zone {
    grid-area: plot;
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    min-height: 0;
    overflow: hidden;
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    padding: var(--pad);
  }
  .details-zone {
    flex: none;
    max-height: 11rem;
    overflow-y: auto;
  }
  .future-area {
    border: 1px dashed var(--border);
    border-radius: var(--radius);
    color: var(--text-dim);
    font-size: 0.8em;
    padding: 0.3rem 0.8rem;
    text-align: center;
    flex: none;
  }
  .busy {
    color: var(--text-dim);
    font-size: 0.9em;
  }
  .values-list {
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: var(--pad);
    font-family: var(--font-readout);
    font-size: 0.8em;
    list-style: none;
    margin: 0;
  }
  .values-list li {
    overflow-wrap: anywhere;
  }
</style>