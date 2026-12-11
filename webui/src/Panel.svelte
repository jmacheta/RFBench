<script lang="ts">
  import Parameter from "./Parameter.svelte";
  import { softkeyGroups } from "./lib/groups";
  import { buildPanel, type ActionModel, type JsonValue, type ParameterModel, type SchemaJson, type SectionModel } from "./lib/panel";
  import type { ProtocolClient } from "./lib/protocol";

  let {
    client,
    deviceId,
    values,
    schema,
    hasControl,
    openGroup,
    onSettingsSequence,
    onRun,
  }: {
    client: ProtocolClient;
    deviceId: string;
    values: Record<string, JsonValue>;
    schema: SchemaJson | null;
    hasControl: boolean;
    openGroup: string | null;
    onSettingsSequence?: (sequence: number) => void;
    onRun: (action: ActionModel) => void;
  } = $props();

  const model = $derived(schema === null ? null : buildPanel(schema));

  // The open softkey group and the id → model lookups of the panel model; a closed group renders nothing, so the DOM
  // holds one set of controls (doc/plan.md#p5l).
  const groups = $derived(schema === null ? [] : softkeyGroups(schema));
  const open = $derived(openGroup === null ? null : (groups.find((group) => group.id === openGroup) ?? null));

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

{#if open !== null}
  <div class="group-panel">
    <h3>{open.label}</h3>
    {#each open.parameterIds as id (id)}
      <!-- An auto switch has no model of its own: its target draws it (doc/webui.md#screens). -->
      {@const parameter = models.parameters.get(id)}
      {#if parameter !== undefined}
        <Parameter
          {client}
          deviceId={deviceId}
          {parameter}
          value={values[parameter.id]}
          autoValue={parameter.auto === null ? undefined : values[parameter.auto.id]}
          writable={hasControl}
          onSettingsSequence={onSettingsSequence}
        />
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
  .group-panel h3 {
    margin: 0 0 0.3rem;
    text-transform: uppercase;
    letter-spacing: 0.05em;
    font-size: 0.8em;
    color: var(--text-dim);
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