<script lang="ts">
  import Parameter from "./Parameter.svelte";
  import { chips, chipSections } from "./lib/groups";
  import { inForce } from "./lib/rendered";
  import { buildPanel, type ActionModel, type JsonValue, type ParameterModel, type SchemaJson, type SectionModel } from "./lib/panel";
  import type { ProtocolClient } from "./lib/protocol";

  // The fields of one open chip of a device card: its parameters in the chip grid and its actions as buttons; the
  // Transducers parameters of the Amplitude chip carry their own sub-heading.
  let {
    client,
    deviceId,
    values,
    schema,
    hasControl,
    openGroup,
    onSettingsSequence,
    onRun,
    onWrite,
  }: {
    client: ProtocolClient;
    deviceId: string;
    values: Record<string, JsonValue>;
    schema: SchemaJson | null;
    hasControl: boolean;
    openGroup: string | null;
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
  const sections = $derived(schema === null || openGroup === null ? [] : chipSections(schema, openGroup, drawn));
  // The Transducers parameters sit in the Amplitude chip under their own sub-heading.
  const transducerSubhead = $derived(
    drawn.find((id) => (schemaParams.get(id)?.tag ?? "").startsWith("correction.transducer")) ?? null,
  );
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
    writable={hasControl}
    onSettingsSequence={onSettingsSequence}
    onWrite={onWrite}
  />
{/snippet}

{#if open !== null}
  <div class="chip-panel">
    {#each sections as section, at (at)}
      {#if section.label !== "" && !section.continued}
        <div class="subhead">{section.label}</div>
      {/if}
      {#if section.tables}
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
          {#if id === transducerSubhead}
            <div class="subhead">Transducers</div>
          {/if}
          {@render row(id)}
        {/each}
      {/if}
    {/each}
    {#each open.actionIds as id (id)}
      {@const action = models.actions.get(id)}
      {#if action !== undefined}
        <button class="action-key" title={action.description} disabled={!hasControl} onclick={() => startAction(action)}>
          {action.label}
        </button>
      {/if}
    {/each}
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
    padding: 0.1rem 0.3rem;
  }
  .subhead {
    font-size: 0.76em;
    letter-spacing: 0.06em;
    text-transform: uppercase;
    color: var(--text-dim);
    margin: 0.3rem 0 0;
  }
  .action-key {
    margin-top: 0.3rem;
    width: 100%;
    text-transform: uppercase;
    letter-spacing: 0.05em;
    font-size: 0.8em;
  }
  .dialog-buttons {
    display: flex;
    gap: var(--gap);
    justify-content: flex-end;
  }
</style>