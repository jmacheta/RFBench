<script lang="ts">
  import { getContext } from "svelte";
  import { assignmentProblem, detectedPorts, deviationLines, isModule, moduleOf, requestPorts, temperatureText, vnaPorts } from "./lib/calibration";
  import { downloadBlob } from "./lib/download";
  import { commaDecimals, errorMessage, commaQuantity } from "./lib/format";
  import { decodeBytes, encodeFile } from "./lib/measure";
  import { controllerName, displayName } from "./lib/name";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";
  import type { JsonValue } from "./lib/panel";
  import ManualCalibration from "./ManualCalibration.svelte";

  // The calibration of one VNA, with a calibration module or by hand with a mechanical kit. The server does the work; the
  // dialog holds the choices, and a run lives in the VNA's session, so closing the dialog leaves it running.
  let { session }: { session: DeviceSession } = $props();

  const pool = getContext<SessionPool>("pool");

  let dialog = $state<HTMLDialogElement | null>(null);
  let shown = $state(false);
  // The sessions of the other open devices while the dialog is open: the modules are those whose schema says so.
  let others = $state<DeviceSession[]>([]);
  let listed = $state(false);
  // Discovered calibration modules that are not open yet.
  let unopened = $state<{ address: string; label: string }[]>([]);
  let opening = $state(false);
  let discovered = $state(false);
  let picked = $state<string | null>(null);
  let method = $state<"module" | "manual">("module");
  let setChoice = $state<string | null>(null);
  let portChoices = $state<string[]>([]);
  let stimulus = $state("");
  let allowUnstable = $state(false);
  let error = $state<string | null>(null);
  // A load the server refused for another VNA's serial, kept until the user confirms it.
  let mismatch = $state<Record<string, unknown> | null>(null);
  let fileInput = $state<HTMLInputElement | null>(null);

  const modules = $derived(others.filter((other) => moduleOf(other.schema) !== null));
  const searching = $derived(!listed || !discovered || others.some((other) => other.schema === null));
  const module = $derived(modules.find((entry) => entry.deviceId === (picked ?? session.calibration?.ecal)) ?? modules[0] ?? null);
  const ecal = $derived(module === null ? null : moduleOf(module.schema));
  const choices = $derived(Array.from({ length: vnaPorts(session.schema) }, (_, index) => portChoices[index] ?? "auto"));
  const problem = $derived(assignmentProblem(choices));
  const stable = $derived(module === null || ecal?.stable == null ? undefined : module.values[ecal.stable.id]);
  const unstable = $derived(ecal?.stable != null && stable !== true);
  const running = $derived(session.calibration?.operation == null ? null : (session.running[session.calibration.operation] ?? null));
  const outcome = $derived(session.calibration?.done ?? null);
  const label = $derived.by(() => {
    const value = tagged("vna.calibration");
    return typeof value === "string" && value !== "None" ? commaDecimals(value) : "";
  });
  const stimulusProblem = $derived(stimulus.trim() !== "" && !Number.isFinite(Number(stimulus.replace(",", "."))) ? "The stimulus level is not a number." : null);
  // A manual calibration under way is shown whatever was chosen, and stays chosen once it is over.
  $effect(() => {
    if (session.manual !== null) {
      method = "manual";
    }
  });
  const byHand = $derived(method === "manual" || session.manual !== null);
  const controlled = $derived(module === null || byHand ? [session] : [session, module]);
  const held = $derived(controlled.every((entry) => entry.hasControl));
  const idle = $derived(!session.calibrating);

  function tagged(tag: string): JsonValue | undefined {
    const parameter = session.schema?.parameters?.find((entry) => entry.tag === tag);
    return parameter === undefined ? undefined : session.values[parameter.id];
  }

  function sweepText(tag: string): string {
    const value = tagged(tag);
    const unit = session.schema?.parameters?.find((entry) => entry.tag === tag)?.unit ?? "";
    return typeof value === "number" ? commaQuantity(value, unit) : "—";
  }

  export async function open(): Promise<void> {
    shown = true;
    error = null;
    mismatch = null;
    dialog?.showModal();
    try {
      await listOpen();
      const { devices } = await session.client.request<{ devices: { address: string; label: string; open: boolean; role?: string }[] }>("devices.discover");
      unopened = devices.filter((entry) => !entry.open && isModule(entry));
    } catch (reason) {
      error = errorMessage(reason);
    }
    discovered = true;
  }

  /** Holds a session of every other open device, so the modules among them are known by their schema. */
  async function listOpen(): Promise<void> {
    const { devices } = await session.client.request<{ devices: { device: string }[] }>("devices.list");
    if (!shown) {
      return;
    }
    const held = new Set(others.map((other) => other.deviceId));
    others = [...others, ...devices.filter((entry) => entry.device !== session.deviceId && !held.has(entry.device)).map((entry) => pool.acquire(entry.device))];
    listed = true;
  }

  /** Opens a discovered module and picks it. */
  async function openModule(address: string): Promise<void> {
    opening = true;
    await attempt(async () => {
      const { device } = await session.client.request<{ device: string }>("device.open", { address });
      unopened = unopened.filter((entry) => entry.address !== address);
      await listOpen();
      picked = device;
    });
    opening = false;
  }

  function hide(): void {
    shown = false;
    listed = false;
    discovered = false;
    unopened = [];
    others = [];
  }

  async function attempt(work: () => Promise<void>): Promise<void> {
    error = null;
    mismatch = null;
    try {
      await work();
    } catch (reason) {
      error = errorMessage(reason);
    }
  }

  function start(detect = false): void {
    if (module === null || ecal === null) {
      return;
    }
    // Detection measures no standard, so it takes no coefficient set.
    const set = detect ? undefined : (setChoice ?? module.values[ecal.set.id]);
    void attempt(() =>
      session.startCalibration(module.deviceId, {
        ports: requestPorts(choices),
        ...(typeof set === "string" ? { set } : {}),
        ...(stimulus.trim() === "" ? {} : { stimulus_dbm: Number(stimulus.replace(",", ".")) }),
        ...(unstable ? { allow_unstable: allowUnstable } : {}),
      }, detect),
    );
  }

  async function load(params: Record<string, unknown>): Promise<void> {
    await attempt(async () => {
      try {
        await session.client.request("calibration.load", { device: session.deviceId, ...params });
        session.calibration = null;
      } catch (reason) {
        // The one refusal the user can override.
        if (errorMessage(reason).includes("belongs to the VNA") && params.force !== true) {
          mismatch = { ...params, force: true };
        }
        throw reason;
      }
    });
  }

  function clear(): void {
    void attempt(async () => {
      await session.client.request("calibration.clear", { device: session.deviceId });
      session.calibration = null;
    });
  }

  function save(): void {
    void attempt(async () => {
      const { file } = await session.client.request<{ file: { base64: string } }>("calibration.save", { device: session.deviceId });
      downloadBlob(new Blob([decodeBytes(file.base64).buffer as ArrayBuffer], { type: "application/json" }), `calibration-${session.listed?.serial || session.deviceId}.json`);
    });
  }

  const nameOf = (entry: DeviceSession): string => (entry.listed === null ? entry.deviceName : displayName(entry.listed.label, entry.listed.serial, entry.listed.address));
</script>

<dialog bind:this={dialog} class="calibration" aria-labelledby="cal-title-{session.deviceId}" onclose={hide}>
  {#if shown}
    <h3 id="cal-title-{session.deviceId}">Calibration of {session.deviceName}</h3>
    <p class="current">{label === "" ? "No calibration." : label}</p>

    <fieldset class="method" disabled={session.manual !== null || !idle}>
      <legend>Calibrate with</legend>
      <label><input type="radio" name="cal-method-{session.deviceId}" checked={!byHand} onchange={() => (method = "module")} /> Calibration module</label>
      <label><input type="radio" name="cal-method-{session.deviceId}" checked={byHand} onchange={() => (method = "manual")} /> Manual kit</label>
    </fieldset>

    {#if byHand}
      <!-- the manual steps follow the control of the VNA -->
    {:else if module === null}
      <p>
        {#if searching}
          Looking for calibration modules…
        {:else if unopened.length > 0}
          No calibration module is open yet. Connect one to the VNA's ports and open it here.
        {:else}
          No calibration module is open or found. Connect one, or open it on the <a href="#/">All devices</a> screen.
        {/if}
      </p>
      {#each unopened as entry (entry.address)}
        <button class="primary open-module" disabled={opening} onclick={() => void openModule(entry.address)}>Open {entry.label || entry.address} and use it</button>
      {/each}
    {:else if ecal !== null}
      <div class="grid">
        <label for="cal-module">Module</label>
        <select id="cal-module" value={module.deviceId} disabled={!idle} onchange={(event) => { picked = event.currentTarget.value; setChoice = null; }}>
          {#each modules as entry (entry.deviceId)}
            <option value={entry.deviceId}>{nameOf(entry)}</option>
          {/each}
        </select>
        <label for="cal-set">Coefficient set</label>
        <select id="cal-set" value={setChoice ?? module.values[ecal.set.id]} disabled={!idle} onchange={(event) => (setChoice = event.currentTarget.value)}>
          {#each ecal.set.choices ?? [] as choice (choice.id)}
            <option value={choice.id}>{choice.label || choice.id}</option>
          {/each}
        </select>
        {#each choices as choice, index (index)}
          <label for="cal-port-{index}">VNA port {index + 1}</label>
          <select id="cal-port-{index}" value={choice} disabled={!idle} onchange={(event) => { portChoices = choices.map((held, at) => (at === index ? event.currentTarget.value : held)); }}>
            <option value="unused">Unused</option>
            <option value="auto">Auto</option>
            {#each { length: ecal.ports } as _, port (port)}
              <option value={String(port + 1)}>Port {port + 1}</option>
            {/each}
          </select>
        {/each}
        <label for="cal-stimulus">Stimulus (dBm)</label>
        <input id="cal-stimulus" type="text" inputmode="decimal" placeholder="server default" bind:value={stimulus} disabled={!idle} />
        <span>Temperature</span>
        <span data-testid="cal-temperature">{temperatureText(stable, ecal.temperature === null ? undefined : module.values[ecal.temperature.id])}</span>
        <span>Sweep</span>
        <span data-testid="cal-sweep">{sweepText("spectrum.start")} – {sweepText("spectrum.stop")}, {sweepText("spectrum.points")} points, IF {sweepText("vna.if_bandwidth")}, {sweepText("generator.level")}</span>
      </div>
      {#if unstable}
        <label class="override"><input type="checkbox" bind:checked={allowUnstable} disabled={!idle} /> Calibrate although the temperature is not stable</label>
      {/if}
    {/if}

    {#each controlled as entry (entry.deviceId)}
      {#if !entry.hasControl}
        <p class="control">
          {#if entry.controller}
            {nameOf(entry)} is controlled by {controllerName(entry.controller, "")}.
          {:else}
            You do not control {nameOf(entry)}.
          {/if}
        </p>
      {/if}
      {#if entry.takeError !== null}
        <p role="alert">{nameOf(entry)}: {entry.takeError}</p>
      {/if}
    {/each}
    {#if !held}
      <button onclick={() => controlled.filter((entry) => !entry.hasControl).forEach((entry) => void entry.takeControl())}>Take control</button>
    {/if}

    {#if byHand}
      <ManualCalibration {session} />
    {:else if running !== null}
      <div class="progress" role="status">
        <progress value={running.fraction ?? undefined} max={1} aria-label="Calibration progress"></progress>
        <span>{running.note === "" ? "starting" : running.note}</span>
      </div>
    {:else if outcome !== null}
      {#if outcome.error !== undefined}
        <p role="alert">
          {outcome.error.code === "cancelled" ? "Aborted. The previous calibration stays." : outcome.error.message || outcome.error.code}
        </p>
      {:else if outcome.restore_problem === undefined}
        <p role="status">{outcome.result?.calibration === undefined ? "Ports detected." : "Calibration done."}</p>
      {/if}
      {#if outcome.restore_problem !== undefined}
        <p role="alert">{outcome.error === undefined ? "The calibration is done, but the" : "The"} devices were not put back: {outcome.restore_problem}</p>
      {/if}
      {#if outcome.error === undefined}
        <ul>
          {#each detectedPorts(outcome.result) as line (line)}
            <li>{line}</li>
          {/each}
        </ul>
        {#each deviationLines(outcome.result) as line (line)}
          <p class="deviation">{line}</p>
        {/each}
        {#if typeof outcome.result?.problem === "string"}
          <p role="alert">{outcome.result.problem}</p>
        {/if}
      {/if}
    {/if}
    {#if problem !== null && module !== null && !byHand}
      <p role="alert">{problem}</p>
    {/if}
    {#if stimulusProblem !== null}
      <p role="alert">{stimulusProblem}</p>
    {/if}
    {#if error !== null}
      <p role="alert">{error}</p>
    {/if}
    {#if mismatch !== null}
      <button onclick={() => void load(mismatch!)}>Load anyway</button>
    {/if}

    <div class="bar" hidden={byHand}>
      {#if running !== null}
        <button onclick={() => session.cancelOperation(session.calibration!.operation!)}>Abort</button>
      {:else}
        <button class="primary" disabled={module === null || !held || !idle || problem !== null || stimulusProblem !== null || (unstable && !allowUnstable)} onclick={() => start()}>Start</button>
        <button title="Only find which module port each Auto VNA port is on" disabled={module === null || !held || !idle || problem !== null || stimulusProblem !== null || (unstable && !allowUnstable)} onclick={() => start(true)}>Detect ports</button>
      {/if}
    </div>
    <div class="bar">
      <button disabled={label === ""} onclick={save}>Save</button>
      <button disabled={!session.hasControl || !idle} onclick={() => fileInput?.click()}>Load file…</button>
      <button disabled={!session.hasControl || !idle} title="The copy the server kept at the last save for this VNA" onclick={() => void load({})}>Load saved copy</button>
      <button disabled={!session.hasControl || !idle || label === ""} onclick={clear}>Clear</button>
      <span class="spacer"></span>
      <button onclick={() => dialog?.close()}>Close</button>
      <input
        hidden
        bind:this={fileInput}
        type="file"
        accept="application/json,.json"
        aria-label="Calibration file"
        onchange={(event) => {
          const file = event.currentTarget.files?.[0];
          event.currentTarget.value = "";
          if (file !== undefined) {
            void encodeFile(file).then((base64) => load({ file: { base64 } }));
          }
        }}
      />
    </div>
  {/if}
</dialog>

<style>
  .calibration {
    width: min(30rem, calc(100vw - 1rem));
    max-height: calc(100dvh - 1rem);
    box-sizing: border-box;
    overflow: auto;
    background: var(--surface);
    color: var(--text);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
  }
  .calibration::backdrop {
    background: rgb(0 0 0 / 0.4);
  }
  h3,
  p,
  ul {
    margin: 0.3rem 0;
  }
  .method {
    display: flex;
    flex-wrap: wrap;
    gap: 0.8rem;
    border: none;
    padding: 0;
    margin: 0.4rem 0;
  }
  .method legend {
    float: left;
    padding: 0;
    margin-right: 0.8rem;
  }
  .bar[hidden] {
    display: none;
  }
  .current,
  .control {
    color: var(--text-dim);
  }
  .grid {
    display: grid;
    grid-template-columns: auto minmax(0, 1fr);
    gap: 0.25rem 0.6rem;
    align-items: center;
    margin: 0.4rem 0;
  }
  .deviation {
    color: var(--text-dim);
    font-size: 0.85em;
  }
  .override {
    display: block;
  }
  .progress {
    display: flex;
    gap: 0.5rem;
    align-items: center;
    margin: 0.4rem 0;
  }
  .bar {
    display: flex;
    flex-wrap: wrap;
    gap: var(--gap);
    margin-top: 0.4rem;
  }
  .primary {
    background: var(--key-active-bg);
    color: var(--key-active-text);
  }
  .spacer {
    margin-left: auto;
  }
</style>
