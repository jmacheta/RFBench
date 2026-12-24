<script lang="ts">
  import { stepInstruction, stepTitle, vnaPorts } from "./lib/calibration";
  import { errorMessage } from "./lib/format";
  import type { Kit } from "./lib/kit";
  import type { DeviceSession } from "./lib/session.svelte";
  import KitEditor from "./KitEditor.svelte";

  // The calibration with a mechanical kit: the choice of ports and kit, then one step per standard the user connects.
  // The session is the server's and the VNA's, so it is found again after the dialog or the page was closed.
  let { session }: { session: DeviceSession } = $props();

  let kits = $state<Kit[]>([]);
  let picked = $state<Record<number, string>>({}); // by port; none or "" is the ideal kit
  let unused = $state<number[]>([]);
  let editing = $state(false);
  let error = $state<string | null>(null);

  const ports = $derived(Array.from({ length: vnaPorts(session.schema) }, (_, index) => index + 1));
  const chosen = $derived(ports.filter((port) => !unused.includes(port)));
  const manual = $derived(session.manual);
  const measuring = $derived(session.manualStep !== null && session.manualStep.done === null ? session.manualStep : null);
  const running = $derived(measuring?.operation == null ? null : (session.running[measuring.operation] ?? null));
  const failure = $derived(session.manualStep?.done?.error ?? null);
  const restore = $derived(session.manualStep?.done?.restore_problem ?? null);

  async function attempt(work: () => Promise<unknown>): Promise<void> {
    error = null;
    try {
      await work();
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  const request = (method: "calibration.manual.start" | "calibration.manual.solve" | "calibration.manual.abandon", params: Record<string, unknown> = {}) => session.client.request(method, { device: session.deviceId, ...params });

  async function listKits(): Promise<void> {
    await attempt(async () => {
      kits = (await session.client.request<{ kits: Kit[] }>("calibration.kit.list", {})).kits;
      picked = Object.fromEntries(Object.entries(picked).filter(([, name]) => kits.some((kit) => kit.name === name)));
    });
  }
  void listKits();

  /** A kit just saved goes to the ports that have none yet. */
  const saved = (name: string): void => void listKits().then(() => (picked = Object.fromEntries(ports.map((port) => [port, picked[port] || name]))));
</script>

{#if manual === null}
  {#if session.manualEnded !== null}
    <p role="alert">The manual calibration ended: {session.manualEnded}.</p>
  {/if}
  <fieldset>
    <legend>VNA ports</legend>
    {#each ports as port (port)}
      <span class="port">
        <label><input type="checkbox" checked={!unused.includes(port)} onchange={(event) => (unused = event.currentTarget.checked ? unused.filter((held) => held !== port) : [...unused, port])} /> Port {port}</label>
        <select aria-label="Kit on port {port}" title="The kit of this port's standards" disabled={unused.includes(port)} value={picked[port] ?? ""} onchange={(event) => (picked = { ...picked, [port]: event.currentTarget.value })}>
          <option value="">Ideal kit</option>
          {#each kits as kit (kit.name)}
            <option value={kit.name}>{kit.name}</option>
          {/each}
        </select>
      </span>
    {/each}
  </fieldset>
  <div class="row">
    <button aria-expanded={editing} onclick={() => (editing = !editing)}>Edit kits…</button>
  </div>
  {#if editing}
    <KitEditor {session} {kits} start={picked[chosen[0]] ?? ""} {saved} />
  {/if}
  <div class="row">
    <button class="primary" disabled={!session.hasControl || session.calibrating || chosen.length === 0} onclick={() => void attempt(() => request("calibration.manual.start", { ports: chosen, kits: chosen.map((port) => picked[port] ?? "") }))}>Start manual calibration</button>
  </div>
{:else}
  <p>{manual.ports.map((port, index) => `Port ${port}: ${manual.kits[index] || "ideal kit"}`).join(", ")}. Connect each standard, then measure it.</p>
  <ol aria-label="Calibration steps">
    {#each manual.steps as step (step.step)}
      <li>
        <span class="what"><strong>{stepTitle(step)}</strong><span class="how">{stepInstruction(step)}</span></span>
        <span class="mark" class:done={step.done}>{step.done ? "✓ done" : ""}</span>
        <button aria-label="{step.done ? 'Repeat' : 'Measure'} {stepTitle(step)}" disabled={!session.hasControl || session.calibrating} onclick={() => void attempt(() => session.measureStep(step.step, stepTitle(step)))}>{step.done ? "Repeat" : "Measure"}</button>
      </li>
    {/each}
  </ol>
  {#if running !== null}
    <div class="row" role="status">
      <progress aria-label="Calibration progress"></progress>
      <span>{running.note === "" ? "starting" : running.note}</span>
      <button onclick={() => session.cancelOperation(measuring!.operation!)}>Abort</button>
    </div>
  {:else if failure !== null}
    <p role="alert">{failure.code === "cancelled" ? "Aborted." : failure.message || failure.code}</p>
  {/if}
  {#if restore !== null}
    <p role="alert">The VNA was not put back: {restore}</p>
  {/if}
  <div class="row">
    <button class="primary" disabled={!session.hasControl || session.calibrating || manual.steps.some((step) => !step.done)} onclick={() => void attempt(() => request("calibration.manual.solve"))}>Solve</button>
    <button disabled={!session.hasControl} onclick={() => void attempt(() => request("calibration.manual.abandon"))}>Cancel calibration</button>
  </div>
{/if}
{#if error !== null}
  <p role="alert">{error}</p>
{/if}

<style>
  fieldset {
    display: flex;
    flex-wrap: wrap;
    gap: 0.8rem;
    border: none;
    padding: 0;
    margin: 0.4rem 0;
  }
  legend {
    float: left;
    padding: 0;
    margin-right: 0.8rem;
  }
  .port {
    display: flex;
    gap: 0.4rem;
    align-items: center;
  }
  .row {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--gap);
    margin: 0.4rem 0;
  }
  ol {
    padding: 0;
    margin: 0.4rem 0;
    list-style: none;
  }
  li {
    display: flex;
    gap: 0.5rem;
    align-items: center;
    padding: 0.2rem 0;
    border-bottom: var(--border-w) solid var(--border);
  }
  li button {
    min-width: 5.5rem;
  }
  .what {
    display: flex;
    flex: 1;
    flex-direction: column;
  }
  .how {
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .mark {
    white-space: nowrap;
  }
  .primary {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
</style>
