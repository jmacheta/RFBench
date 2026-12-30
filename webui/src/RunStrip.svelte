<script lang="ts">
  import { errorMessage } from "./lib/format";
  import type { MenuItem } from "./lib/menu";
  import { continueSteps, durationText, headline, plannedRun, rbwOf, repeatSteps, startParams, stepProgress, stepSpan, stepText, underWay, type RunStep } from "./lib/run";
  import type { DeviceSession } from "./lib/session.svelte";
  import { baseStream } from "./lib/views";
  import Menu from "./Menu.svelte";

  let { session, stream, onResult }: { session: DeviceSession; stream: string; onResult: () => void } = $props();

  const run = $derived(session.runs.status ?? (session.runs.plan === null ? null : plannedRun(session.runs.plan, session.runs.fields?.steps)));
  const planned = $derived(run?.state === "planned");
  const busy = $derived(run !== null && underWay(run));
  const off = $derived(session.runs.plan?.off ?? []);
  const time = (id: string): string => (busy ? "" : durationText(session.runs.estimate?.steps.find((step) => step.id === id)?.seconds));
  $effect(() => {
    void [session.runs.plan, busy];
    session.runs.askEstimate(baseStream(session.schema, stream));
  });
  const source = (id: string): string => run?.profile.steps.find((step) => step.id === id)?.source ?? "";
  const remaining = $derived(run === null ? [] : (continueSteps(run, off) ?? run.steps.filter((step) => step.state !== "measured" && step.state !== "off").map((step) => step.id)));
  const action = $derived(planned ? "Start" : busy ? "Stop" : remaining.length > 0 ? "Continue" : "");

  // A narrow tile scrolls the fields: the running one is kept in sight.
  let list = $state<HTMLOListElement>();
  const running = $derived(run?.steps.find((step) => step.state === "running")?.id);
  $effect(() => {
    const field = running === undefined ? null : list?.querySelector<HTMLElement>(`[data-step="${CSS.escape(running)}"]`);
    if (list !== undefined && field != null && (field.offsetLeft < list.scrollLeft || field.offsetLeft + field.offsetWidth > list.scrollLeft + list.clientWidth)) {
      list.scrollLeft = field.offsetLeft - list.clientWidth + field.offsetWidth;
    }
  });

  let menu = $state<ReturnType<typeof Menu> | undefined>(undefined);

  async function send(method: () => Promise<void>): Promise<void> {
    session.commandError = null;
    try {
      await method();
    } catch (reason) {
      session.commandError = errorMessage(reason);
    }
  }

  function act(): void {
    const plan = session.runs.plan;
    if (planned && plan !== null) {
      void send(() => session.run("start", startParams(baseStream(session.schema, stream), { ...plan, rbw: rbwOf(plan, session.runs.estimate) })));
    } else if (busy) {
      void send(() => session.run("stop"));
    } else if (run !== null) {
      void send(() => session.run("continue", { steps: continueSteps(run, off), rbw: session.runs.plan?.rbw }));
    }
  }

  function toggle(id: string): void {
    const plan = session.runs.plan;
    if (plan !== null) {
      session.runs.setPlan({ ...plan, off: plan.off.includes(id) ? plan.off.filter((other) => other !== id) : [...plan.off, id] });
    }
  }

  function zoom(step: RunStep): void {
    const span = stepSpan(step);
    if (span !== null) {
      onResult();
      session.runZoom = span;
    }
  }

  function open(event: MouseEvent, step: RunStep): void {
    event.preventDefault();
    const running = busy ? "a run is under way" : undefined;
    const items: MenuItem[] = [
      ...(planned ? [] : [{ label: "Zoom", reason: stepSpan(step) === null ? "no window" : undefined, run: () => zoom(step) }]),
      ...(planned ? [] : [{ label: "Measure again", reason: running, run: () => void send(() => session.run("continue", { steps: repeatSteps(run!, step.id) })) }]),
      { label: off.includes(step.id) ? "Switch on" : "Switch off", reason: session.runs.plan === null ? "no profile" : running, run: () => toggle(step.id) },
    ];
    const target = event.currentTarget as HTMLElement;
    const box = target.getBoundingClientRect();
    // The menu key has no pointer position.
    void menu?.show({ x: event.clientX || box.left, y: event.clientY || box.bottom }, items, target);
  }
</script>

{#if run !== null}
  <section class="run-strip" aria-label="Run" data-state={run.state}>
    <div class="head">
      <!-- A long title is cut, where the run stands is not. -->
      <span class="title" data-testid="run-headline" title={headline(run)}><span class="of">{run.title}</span><span class="where">{headline(run).slice(run.title.length)}</span></span>
      <button class="action" class:primary={action === "Start"} class:gone={action === ""} disabled={run.state === "stopping" || action === ""} onclick={act}>{action || "Stop"}</button>
    </div>
    <ol class="steps" bind:this={list}>
      {#each run.steps as step (step.id)}
        {@const skipped = off.includes(step.id) && !busy}
        {@const said = skipped && step.state !== "measured" ? { text: "off", tone: "wait" } : stepText(run, step)}
        <li>
          <button
            class="step {said.tone}"
            class:running={step.state === "running"}
            class:off={skipped || step.state === "off"}
            data-step={step.id}
            data-state={step.state}
            aria-label={`${step.name}: ${said.text}${step.warnings.length > 0 ? ", warning" : ""}`}
            aria-pressed={planned ? !skipped : undefined}
            aria-current={step.state === "running" ? "step" : undefined}
            title={[step.name, time(step.id), source(step.id), ...step.warnings].filter((line) => line !== "").join("\n")}
            onclick={() => (planned ? toggle(step.id) : zoom(step))}
            oncontextmenu={(event) => open(event, step)}>
            <span class="name">{step.name}</span>
            <span class="said">
              <span class="text">{said.text}</span>
              {#if step.warnings.length > 0}<span class="warn" aria-hidden="true">⚠</span>{/if}
            </span>
            <span class="bar" style:width={`${100 * stepProgress(step)}%`}></span>
          </button>
        </li>
      {/each}
    </ol>
  </section>
  <Menu bind:this={menu} label="Step actions" />
{/if}

<style>
  .run-strip {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    padding: var(--gap) var(--pad);
    border-bottom: var(--border-w) solid var(--border);
    min-width: 0;
    flex: none;
  }
  .head {
    display: flex;
    align-items: center;
    gap: var(--pad);
    height: var(--control-h);
  }
  .title {
    display: flex;
    flex: 1;
    min-width: 0;
    white-space: pre;
    font-weight: 600;
  }
  .of {
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .where {
    flex: none;
    overflow: hidden;
    max-width: 100%;
    text-overflow: ellipsis;
  }
  .action {
    width: 6.5rem;
    flex: none;
  }
  .gone {
    visibility: hidden;
  }
  /* Equal fields; a narrow tile scrolls them inside itself. */
  .steps {
    position: relative;
    display: grid;
    grid-auto-flow: column;
    grid-auto-columns: minmax(9rem, 18rem);
    gap: var(--gap);
    margin: 0;
    padding: 2px;
    list-style: none;
    overflow-x: auto;
    scrollbar-width: thin;
  }
  li {
    min-width: 0;
  }
  .step {
    position: relative;
    display: flex;
    flex-direction: column;
    align-items: stretch;
    width: 100%;
    height: 3.4rem;
    padding: 0.2rem 0.5rem 0.35rem;
    overflow: hidden;
    text-align: left;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-left-width: 3px;
    box-shadow: none;
    line-height: 1.25;
  }
  .name,
  .text {
    overflow: hidden;
    white-space: nowrap;
    text-overflow: ellipsis;
  }
  /* a button's text box would squeeze them */
  .name,
  .said {
    flex: none;
  }
  .name {
    color: var(--text-dim);
    font-size: var(--t-s);
  }
  .said {
    display: flex;
    justify-content: space-between;
    gap: var(--gap);
    font-weight: 600;
  }
  .warn {
    color: var(--warn);
  }
  .wait .said {
    color: var(--text-dim);
    font-weight: 400;
  }
  .pass {
    border-left-color: var(--ok);
  }
  .pass .text {
    color: var(--ok);
  }
  .fail {
    border-left-color: var(--danger);
  }
  .fail .text {
    color: var(--danger);
  }
  /* a switch's pressed look would hide the field's words */
  .step[aria-pressed]:hover:not(:disabled) {
    background: var(--surface-2);
  }
  .step.running {
    border-color: var(--accent);
    background: var(--surface);
  }
  .off {
    border-style: dashed;
    opacity: 0.7;
  }
  .bar {
    position: absolute;
    left: 0;
    bottom: 0;
    height: 3px;
    background: var(--accent);
  }
</style>
