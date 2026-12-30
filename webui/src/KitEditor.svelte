<script lang="ts">
  import { downloadBlob } from "./lib/download";
  import { errorMessage } from "./lib/format";
  import { fields, formOf, kitOf, standard_names, type Kit, type StandardName } from "./lib/kit";
  import type { DeviceSession } from "./lib/session.svelte";

  let { session, kits, start, saved }: { session: DeviceSession; kits: Kit[]; start: string; saved: (name: string) => void } = $props();

  const named = (name: string): Kit => kits.find((kit) => kit.name === name) ?? { name: "" };

  // The kit the form was filled from; empty for a new one.
  // svelte-ignore state_referenced_locally
  let edited = $state(start);
  // svelte-ignore state_referenced_locally
  let form = $state(formOf(named(start)));
  let message = $state<string | null>(null);
  let fileInput = $state<HTMLInputElement | null>(null);

  function pick(name: string): void {
    edited = name;
    form = formOf(named(name));
    message = null;
  }

  async function attempt(work: () => Promise<void>): Promise<void> {
    message = null;
    try {
      await work();
    } catch (reason) {
      message = errorMessage(reason);
    }
  }

  async function store(kit: unknown): Promise<void> {
    await session.client.request("calibration.kit.save", { kit });
    const { name } = kit as Kit;
    saved(name);
    edited = name;
  }

  function save(): void {
    const made = kitOf(form);
    if ("problem" in made) {
      message = made.problem;
      return;
    }
    void attempt(() => store(made.kit));
  }

  // The kit asked about: a kit holds a bought kit's coefficients.
  let deleting = $state("");

  function remove(): void {
    deleting = "";
    void attempt(async () => {
      await session.client.request("calibration.kit.delete", { name: edited });
      saved("");
      edited = "";
      form = formOf({ name: "" });
    });
  }

  function exportKit(): void {
    const kit = named(edited);
    downloadBlob(new Blob([JSON.stringify(kit, null, 2)], { type: "application/json" }), `calibration-kit-${kit.name}.json`);
  }

  function importKit(file: File): void {
    void attempt(async () => {
      const kit: unknown = JSON.parse(await file.text());
      await store(kit);
      form = formOf(kit as Kit);
    });
  }

  function takeFile(standard: StandardName, input: HTMLInputElement): void {
    const file = input.files?.[0];
    input.value = "";
    if (file !== undefined) {
      void file.text().then((text) => (form.standards[standard].touchstone = text));
    }
  }
</script>

<section aria-label="Calibration kits">
  <label>Edit
    <select aria-label="Kit to edit" value={edited} onchange={(event) => pick(event.currentTarget.value)}>
      <option value="">New kit</option>
      {#each kits as kit (kit.name)}
        <option value={kit.name}>{kit.name}</option>
      {/each}
    </select>
  </label>
  <label>Name <input type="text" bind:value={form.name} maxlength="100" /></label>
  {#each standard_names as standard (standard)}
    <fieldset>
      <legend>{standard[0].toUpperCase() + standard.slice(1)}</legend>
      {#if form.standards[standard].touchstone === null}
        {#each fields[standard] as [key, label] (key)}
          <label>{label} <input type="text" inputmode="decimal" placeholder="ideal" bind:value={form.standards[standard].values[key]} /></label>
        {/each}
        <label>Touchstone file instead <input type="file" accept={standard === "through" ? ".s2p" : ".s1p"} onchange={(event) => takeFile(standard, event.currentTarget)} /></label>
      {:else}
        <span>From a Touchstone file.</span>
        <button onclick={() => (form.standards[standard].touchstone = null)}>Use the model</button>
      {/if}
    </fieldset>
  {/each}
  {#if message !== null}
    <p role="alert">{message}</p>
  {/if}
  <div class="row">
    <button onclick={save}>Save kit</button>
    {#if deleting !== "" && deleting === edited}
      <span>Delete {edited}?</span>
      <button onclick={remove}>Delete</button>
      <button onclick={() => (deleting = "")}>Keep</button>
    {:else}
      <button disabled={edited === ""} onclick={() => (deleting = edited)}>Delete kit</button>
    {/if}
    <button disabled={edited === ""} title="The saved kit as one file" onclick={exportKit}>Export</button>
    <button onclick={() => fileInput?.click()}>Import…</button>
    <input
      hidden
      bind:this={fileInput}
      type="file"
      accept="application/json,.json"
      aria-label="Kit file"
      onchange={(event) => {
        const file = event.currentTarget.files?.[0];
        event.currentTarget.value = "";
        if (file !== undefined) {
          importKit(file);
        }
      }}
    />
  </div>
</section>

<style>
  section {
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: 0.4rem;
  }
  fieldset {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(12rem, 1fr));
    gap: 0.25rem 0.6rem;
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
  }
  fieldset label {
    display: flex;
    flex-direction: column;
    font-size: 0.85em;
  }
  input[type="text"] {
    min-width: 0;
  }
  .row {
    display: flex;
    flex-wrap: wrap;
    gap: var(--gap);
  }
</style>
