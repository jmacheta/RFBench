<script lang="ts">
  import type { Snippet } from "svelte";
  import Parameter from "./Parameter.svelte";
  import { chips, chipSections, device_level_offset, underMore, type Section } from "./lib/groups";
  import { inForce } from "./lib/rendered";
  import { isFault } from "./lib/rail";
  import { statusOf } from "./lib/summary";
  import { buildPanel, type ActionModel, type JsonValue, type ParameterModel, type SchemaJson, type SectionModel } from "./lib/panel";
  import { loadMore, saveMore } from "./lib/panel_prefs";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    values,
    schema,
    levelOffset = null,
    footer = undefined,
    openGroup,
    onSettingsSequence,
    onRun,
    onWrite,
  }: {
    client: ProtocolClient;
    deviceId: string;
    values: Record<string, JsonValue>;
    schema: SchemaJson | null;
    openGroup: string | null;
    footer?: Snippet; // after the everyday rows, before More
    levelOffset?: number | null; // dBm − dBFS of a calibrated receiver
    onSettingsSequence?: (sequence: number) => void;
    onRun: (action: ActionModel) => void;
    onWrite?: (label: string) => (refused?: string) => void;
  } = $props();

  const model = $derived(schema === null ? null : buildPanel(schema));

  const chipList = $derived(schema === null ? [] : chips(schema));
  const open = $derived(openGroup === null ? null : (chipList.find((chip) => chip.id === openGroup) ?? null));

  const models = $derived.by(() => {
    const parameters = new Map<string, ParameterModel>();
    const actions = new Map<string, ActionModel>();
    const collect = (section: SectionModel): void => {
      for (const parameter of section.parameters) {
        parameters.set(parameter.id, parameter);
      }
      for (const action of section.actions) {
        actions.set(action.id, action);
      }
      for (const child of section.children) {
        collect(child);
      }
    };
    if (model !== null) {
      for (const section of model.sections) {
        collect(section);
      }
    }
    return { parameters, actions };
  });

  const frequency = $derived.by(() => {
    const tuned = (schema?.parameters ?? []).find((parameter) => parameter.tag === "receiver.frequency");
    return Number(values[tuned?.id ?? ""] ?? 0);
  });
  const schemaParams = $derived(new Map((schema?.parameters ?? []).map((parameter) => [parameter.id, parameter])));
  // An auto switch is drawn by its target.
  const drawn = $derived(
    (open?.parameterIds ?? []).filter((id) => models.parameters.has(id) && inForce(schemaParams.get(id), values, schema?.parameters ?? [])),
  );
  const expert = $derived(schema === null || open === null ? [] : underMore(schema, open, drawn));
  // The device's level offset stands where layer 2's would.
  const everyday = $derived(drawn.filter((id) => !expert.includes(id)).sort((a, b) => Number(a === device_level_offset) - Number(b === device_level_offset)));
  const sectionsOf = (ids: string[]) => (schema === null || openGroup === null ? [] : chipSections(schema, openGroup, ids));
  const sections = $derived(sectionsOf(everyday));
  const moreSections = $derived(sectionsOf(expert));
  let opened = $state(loadMore());
  const moreOpen = $derived(openGroup !== null && opened.includes(openGroup));
  const changed = $derived(
    expert.flatMap((id) => {
      const parameter = schemaParams.get(id);
      const value = values[id];
      return parameter?.default_value !== undefined && value !== undefined && value !== null && value !== parameter.default_value ? [parameter.label || id] : [];
    }),
  );

  function toggleMore(): void {
    if (openGroup !== null) {
      saveMore(openGroup, !moreOpen);
      opened = loadMore();
    }
  }

  const transducerSubhead = $derived(
    drawn.find((id) => (schemaParams.get(id)?.tag ?? "").startsWith("correction.transducer")) ?? null,
  );
  // A lone sub-heading says nothing the section's name does not.
  const headed = $derived(sections.filter((section) => section.label !== "" && !section.continued).length + (transducerSubhead === null ? 0 : 1) > 1);
  let statusOpen = $state<Record<string, boolean>>({});
  let pickedTable = $state("");

  let dialogEl = $state<HTMLDialogElement | null>(null);
  let pendingAction = $state<ActionModel | null>(null);

  function startAction(action: ActionModel): void {
    if (action.prompt !== "") {
      pendingAction = action;
      dialogEl?.showModal();
      return;
    }
    onRun(action);
  }
</script>

{#snippet row(id: string, readAtOnce = false)}
  {@const parameter = models.parameters.get(id)!}
  <Parameter
    {client}
    deviceId={deviceId}
    {parameter}
    value={values[parameter.id]}
    autoValue={parameter.auto === null ? undefined : values[parameter.auto.id]}
    offset={schemaParams.get(parameter.id)?.tag === "spectrum.ref_level" ? (levelOffset ?? 0) : 0}
    onSettingsSequence={onSettingsSequence}
    onWrite={onWrite}
    {readAtOnce}
    {frequency}
  />
{/snippet}

{#snippet list(shown: Section[], headings: boolean)}
  {#each shown as section, at (at)}
    {@const status = schema === null ? null : statusOf(section.ids, schema, values)}
    {#if status !== null}
      {@const name = section.label || "Status"}
      <button class="quiet status" aria-expanded={statusOpen[name] === true} onclick={() => (statusOpen[name] = !statusOpen[name])}>
        <span aria-hidden="true">{statusOpen[name] ? "▾" : "▸"}</span>
        {name}
        <span class:changed={status.some((id) => isFault(values[id]))}>{status.map((id) => models.parameters.get(id)?.label).join(", ") || "ok"}</span>
      </button>
      {#if statusOpen[name]}
        {#each section.ids as id (id)}
          {@render row(id)}
        {/each}
      {/if}
    {:else if headings && section.label !== "" && !section.continued}
      <div class="subhead">{section.label}</div>
    {/if}
    {#if status !== null}
    {:else if section.tables}
      {@const picked = section.ids.includes(pickedTable) ? pickedTable : ""}
      <select class="pick" aria-label="{section.label || "Table"} shown" value={picked} onchange={(event) => (pickedTable = event.currentTarget.value)}>
          <option value="">Show a table…</option>
        {#each section.ids as id (id)}
          <option value={id}>{models.parameters.get(id)?.label}</option>
        {/each}
      </select>
      {#if picked !== ""}
        {#key picked}
          {@render row(picked, true)}
        {/key}
      {/if}
    {:else}
      {#each section.ids as id (id)}
        {#if headings && id === transducerSubhead}
          <div class="subhead">Transducers</div>
        {/if}
        {@render row(id)}
      {/each}
    {/if}
  {/each}
{/snippet}

{#if open !== null || footer !== undefined}
  <div class="chip-panel">
    {@render list(sections, headed)}
    {@render footer?.()}
    {#each open?.actionIds ?? [] as id (id)}
      {@const action = models.actions.get(id)}
      {#if action !== undefined}
        <button class="action-key" title={action.description} onclick={() => startAction(action)}>
          {action.label}
        </button>
      {/if}
    {/each}
    {#if expert.length > 0}
      <button class="quiet more" aria-expanded={moreOpen} onclick={toggleMore}>
        <span aria-hidden="true">{moreOpen ? "▾" : "▸"}</span>
        More ({expert.length})
        {#if changed.length > 0}<span class="changed">· {changed.join(", ")}</span>{/if}
      </button>
      {#if moreOpen}
        {@render list(moreSections, false)}
      {/if}
    {/if}
  </div>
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
          onRun(action);
        }
      }}>Run</button
    >
  </div>
</dialog>

<style>
  .chip-panel {
    display: flex;
    flex-direction: column;
    gap: 0.1rem;
  }
  .pick {
    align-self: start;
    font-size: 0.85em;
    padding: 0.1rem 22px 0.1rem 0.3rem;
  }
  .subhead {
    font-size: var(--t-s);
    font-weight: 600;
    color: var(--text-dim);
    margin: var(--gap) 0 0;
  }
  .action-key {
    margin-top: var(--gap);
    width: 100%;
  }
  .more {
    display: flex;
    gap: var(--gap);
    align-items: baseline;
    align-self: stretch;
    margin-top: var(--gap);
    padding-inline: 0;
    color: var(--text-dim);
    text-align: left;
    white-space: normal;
  }
  .status {
    display: flex;
    gap: var(--gap);
    align-items: baseline;
    padding-inline: 0;
    margin-top: var(--gap);
    text-align: left;
    white-space: normal;
    font-size: var(--t-s);
    font-weight: 600;
    color: var(--text-dim);
  }
  .changed {
    color: var(--warn);
  }
  .dialog-buttons {
    display: flex;
    gap: var(--gap);
    justify-content: flex-end;
  }
</style>