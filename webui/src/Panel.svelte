<script lang="ts">
  import Parameter from "./Parameter.svelte";
  import { chips, chipSections, underMore, type Section } from "./lib/groups";
  import { inForce } from "./lib/rendered";
  import { isFault } from "./lib/rail";
  import { statusOf } from "./lib/summary";
  import { buildPanel, type ActionModel, type JsonValue, type ParameterModel, type SchemaJson, type SectionModel } from "./lib/panel";
  import { loadMore, saveMore } from "./lib/panel_prefs";
  import type { ProtocolClient } from "./lib/protocol";

  // The fields of one open chip of a device card: its parameters in the chip grid and its actions as buttons; the
  // Transducers parameters of the Amplitude chip carry their own sub-heading.
  let {
    client,
    deviceId,
    values,
    schema,
    levelOffset = null,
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
    levelOffset?: number | null; // dBm − dBFS of a calibrated receiver, whose reference level the fields show in dBm
    onSettingsSequence?: (sequence: number) => void;
    onRun: (action: ActionModel) => void;
    onWrite?: (label: string) => (refused?: string) => void;
  } = $props();

  const model = $derived(schema === null ? null : buildPanel(schema));

  // The open chip and the id → model lookups of the panel model; a closed chip renders nothing, so the DOM holds one
  // set of controls.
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

  // The schema parameter of one id, for the transducer sub-heading.
  const schemaParams = $derived(new Map((schema?.parameters ?? []).map((parameter) => [parameter.id, parameter])));
  // An auto switch has no model of its own: its target draws it.
  const drawn = $derived(
    (open?.parameterIds ?? []).filter((id) => models.parameters.has(id) && inForce(schemaParams.get(id), values, schema?.parameters ?? [])),
  );
  // Everyday parameters first; the expert ones under "More", which stays as the user left it.
  const expert = $derived(schema === null || open === null ? [] : underMore(schema, open, drawn));
  const everyday = $derived(drawn.filter((id) => !expert.includes(id)));
  const sectionsOf = (ids: string[]) => (schema === null || openGroup === null ? [] : chipSections(schema, openGroup, ids));
  const sections = $derived(sectionsOf(everyday));
  const moreSections = $derived(sectionsOf(expert));
  let opened = $state(loadMore());
  const moreOpen = $derived(openGroup !== null && opened.includes(openGroup));
  // The expert settings that are not as the plugin says they start: the closed More names them.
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

  // The Transducers parameters sit in the Amplitude chip under their own sub-heading.
  const transducerSubhead = $derived(
    drawn.find((id) => (schemaParams.get(id)?.tag ?? "").startsWith("correction.transducer")) ?? null,
  );
  // A lone sub-heading says nothing the section's name does not.
  const headed = $derived(sections.filter((section) => section.label !== "" && !section.continued).length + (transducerSubhead === null ? 0 : 1) > 1);
  // The status sections the user has opened; closed, each is one line.
  let statusOpen = $state<Record<string, boolean>>({});
  // The table a group of many tables shows.
  let pickedTable = $state("");

  let dialogEl = $state<HTMLDialogElement | null>(null);
  let pendingAction = $state<ActionModel | null>(null);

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
    onRun(action);
  }
</script>

{#snippet row(id: string)}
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
      <!-- drawn above -->
    {:else if section.tables}
      {@const picked = section.ids.includes(pickedTable) ? pickedTable : section.ids[0]}
      <select class="pick" aria-label="{section.label || "Table"} shown" value={picked} onchange={(event) => (pickedTable = event.currentTarget.value)}>
        {#each section.ids as id (id)}
          <option value={id}>{models.parameters.get(id)?.label}</option>
        {/each}
      </select>
      {#key picked}
        {@render row(picked)}
      {/key}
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

{#if open !== null}
  <div class="chip-panel">
    {@render list(sections, headed)}
    {#each open.actionIds as id (id)}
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
  /* The size of the fields' boxes. */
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