<script lang="ts">
  import { onMount } from "svelte";
  import Parameter from "./Parameter.svelte";
  import {
    buildPanel,
    type ActionModel,
    type JsonValue,
    type SchemaJson,
    type SectionModel,
  } from "./lib/panel";
  import { errorMessage, formatValue } from "./lib/format";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    clientId,
    values,
    schema,
  }: {
    client: ProtocolClient;
    deviceId: string;
    clientId: string;
    values: Record<string, JsonValue>;
    schema: SchemaJson | null;
  } = $props();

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

  /** One operation that runs; the panel shows its progress and its Cancel button. */
  interface Running {
    label: string;
    fraction: number | null;
    note: string;
    cancellable: boolean;
  }

  const model = $derived(schema === null ? null : buildPanel(schema));

  let busy = $state<{ until: string | null } | null>(null);
  let now = $state(Date.now());
  // undefined: no `device.control` event heard yet, which reads as "no control" until one arrives.
  let controller = $state<string | null | undefined>(undefined);
  // A `device.control` event is authoritative; the devices.list bootstrap yields to it.
  let sawControlEvent = false;
  let takeError = $state<string | null>(null);
  let running = $state<Record<string, Running>>({});
  let operationStatus = $state<{ label: string; text: string; error: boolean } | null>(null);
  let dialogEl = $state<HTMLDialogElement | null>(null);
  let pendingAction = $state<ActionModel | null>(null);

  const hasControl = $derived(controller !== undefined && controller === clientId);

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
    const total = Math.max(0, Math.floor((Date.parse(busy.until) - now) / 1000));
    const hh = String(Math.floor(total / 3600)).padStart(2, "0");
    const mm = String(Math.floor((total % 3600) / 60)).padStart(2, "0");
    const ss = String(total % 60).padStart(2, "0");
    return `busy until ${hh}:${mm}:${ss}`;
  });

  onMount(() => {
    const unsubscribe = [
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
        const held = running[event.operation];
        if (held === undefined) {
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
    // The server does not replay the control holder on watch, so the panel asks devices.list once on entry; a
    // device.control event that already arrived wins over the answer.
    client
      .request<{ devices: { device: string; controller: string | null }[] }>("devices.list")
      .then((result) => {
        if (sawControlEvent) {
          return;
        }
        const entry = result.devices.find((device) => device.device === deviceId);
        if (entry !== undefined) {
          controller = entry.controller ?? null;
        }
      })
      .catch(() => {
        // The bootstrap is best-effort; the device.control events keep the panel correct.
      });
    return () => {
      for (const off of unsubscribe) {
        off();
      }
    };
  });

  /**
   * The result of a finished operation as text: every entry as `id = value`.
   *
   * @param result the `operation.done` result
   *
   * @return the text shown beside the action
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
      running[result.operation] = { label: action.label, fraction: null, note: "", cancellable: action.cancellable };
    } catch (reason) {
      operationStatus = { label: action.label, text: errorMessage(reason), error: true };
    }
  }

  /**
   * Starts one action: its prompt goes into the confirmation dialog first when it is not empty.
   *
   * @param action the action whose button was pressed
   */
  function startAction(action: ActionModel): void {
    if (action.prompt !== "") {
      pendingAction = action;
      dialogEl?.showModal();
      return;
    }
    void runAction(action);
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
</script>

{#if model === null}
  <p>Waiting for the device schema…</p>
{:else}
  <div class="panel-bar">
    {#if hasControl}
      <button onclick={releaseControl}>Release control</button>
    {:else}
      <button onclick={takeControl}>Take control</button>
    {/if}
    {#if takeError !== null}
      <span role="alert">{takeError}</span>
    {/if}
    {#if busy !== null}
      <span class="busy" role="status">{busyText}</span>
    {/if}
  </div>
  {#each model.sections as section (section.id)}
    {@render sectionView(section)}
  {/each}
  {#each Object.entries(running) as [operationId, op] (operationId)}
    <div class="operation">
      <span>{op.label}</span>
      {#if op.fraction !== null}
        <progress value={op.fraction} max={1}></progress>
      {:else}
        <progress></progress>
      {/if}
      {#if op.note !== ""}
        <span>{op.note}</span>
      {/if}
      {#if op.cancellable}
        <button onclick={() => cancelOperation(operationId)}>Cancel</button>
      {/if}
    </div>
  {/each}
  {#if operationStatus !== null}
    <p class={operationStatus.error ? "operation-error" : "operation-result"}>
      {operationStatus.label}: {operationStatus.text}
    </p>
  {/if}
  <dialog bind:this={dialogEl} onclose={() => (pendingAction = null)}>
    <h3>{pendingAction?.label ?? ""}</h3>
    <p>{pendingAction?.prompt ?? ""}</p>
    <div class="dialog-buttons">
      <button onclick={() => dialogEl?.close()}>Cancel</button>
      <button
        onclick={() => {
          const action = pendingAction;
          pendingAction = null;
          dialogEl?.close();
          if (action !== null) {
            void runAction(action);
          }
        }}>Run</button
      >
    </div>
  </dialog>
{/if}

{#snippet sectionView(section: SectionModel)}
  <section class="panel-section">
    {#if section.id !== ""}
      <h3>{section.label}</h3>
    {/if}
    {#each section.parameters as parameter (parameter.id)}
      <Parameter
        {client}
        deviceId={deviceId}
        {parameter}
        value={values[parameter.id]}
        autoValue={parameter.auto === null ? undefined : values[parameter.auto.id]}
        writable={hasControl}
      />
    {/each}
    {#each section.actions as action (action.id)}
      <button title={action.description} disabled={!hasControl} onclick={() => startAction(action)}>
        {action.label}
      </button>
    {/each}
    {#each section.children as child (child.id)}
      {@render sectionView(child)}
    {/each}
  </section>
{/snippet}