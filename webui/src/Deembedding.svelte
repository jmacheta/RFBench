<script lang="ts">
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { measureOf } from "./lib/measure.svelte";
  import { distanceOfSeconds, measureOfFrame, moveFixtureUp, secondsOfDistance, type ExtensionSetting, type FixtureSetting, type PortExtensionSetting } from "./lib/measure";
  import { fieldParts, formatSI, numberText, parseQuantity } from "./lib/format";
  import type { DataKind } from "./lib/data_kind";
  import FileButton from "./FileButton.svelte";

  let { session, stream, frame, kind }: { session: DeviceSession; stream: string; frame: DecodedFrame | null; kind: DataKind } = $props();

  const measure = $derived(measureOf(session));
  const settings = $derived(measure.of(stream));
  const header = $derived(frame === null ? null : measureOfFrame(frame));
  const extension = $derived<ExtensionSetting>(settings.port_extension ?? { on: false, ports: [{}, {}] });
  const fixtures = $derived(settings.fixtures ?? []);
  let fieldError = $state("");
  let openDeembed = $state(false);
  let maxDelay = $state<number | null>(null);
  const port_numbers = [1, 2] as const;
  const extension_fields = [
    { key: "delay", label: "delay", unit: "s" },
    { key: "loss", label: "loss", unit: "dB" },
    { key: "loss_hz", label: "loss at", unit: "Hz" },
    { key: "dc_loss", label: "DC loss", unit: "dB" },
  ] as const;

  function patchPort(port: 1 | 2, patch: Partial<PortExtensionSetting>): void {
    const ports: ExtensionSetting["ports"] = [...extension.ports];
    ports[port - 1] = { ...ports[port - 1], ...patch };
    void measure.update(stream, { port_extension: { ...extension, ports } });
  }

  function extensionText(port: 1 | 2, key: (typeof extension_fields)[number]["key"], unit: string): string {
    const value = extension.ports[port - 1][key] ?? (key === "loss_hz" ? 1e9 : 0);
    if (unit === "dB") {
      return `${numberText(value)} dB`;
    }
    const parts = formatSI(value, unit);
    return `${parts.mantissa} ${parts.unit}`;
  }

  function commitExtension(port: 1 | 2, key: (typeof extension_fields)[number]["key"], unit: string, input: HTMLInputElement): void {
    fieldError = "";
    const held = extension.ports[port - 1][key] ?? (key === "loss_hz" ? 1e9 : 0);
    const parsed = parseQuantity(input.value, unit, unit === "dB" ? unit : fieldParts(held, unit).unit);
    if (!parsed.ok) {
      fieldError = parsed.reason;
      return;
    }
    patchPort(port, { [key]: parsed.value });
  }

  /** The length and the velocity factor are another way to enter the delay; a length is one way. */
  function commitLength(port: 1 | 2, length: string, factor: string): void {
    fieldError = "";
    const parsedLength = parseQuantity(length, "m");
    const parsedFactor = parseQuantity(factor, "");
    const metres = parsedLength.ok ? parsedLength.value : NaN;
    const vf = parsedFactor.ok ? parsedFactor.value : NaN;
    if (!Number.isFinite(metres) || !(vf > 0 && vf <= 1)) {
      fieldError = "a length is a number in m and a velocity factor above 0 and at most 1";
      return;
    }
    patchPort(port, { velocity_factor: vf, delay: secondsOfDistance(metres, vf, false) });
  }

  function setFixtures(next: FixtureSetting[]): void {
    void measure.update(stream, { fixtures: next });
  }

  function patchFixture(index: number, patch: Partial<FixtureSetting>): void {
    setFixtures(fixtures.map((fixture, at) => (at === index ? { ...fixture, ...patch } : fixture)));
  }

</script>

{#if kind === "sparam" || kind === "sparam_power"}
  <div class="sect" data-testid="deembed">
    <div class="shead">
      <button class="shexpand" aria-expanded={openDeembed} onclick={() => (openDeembed = !openDeembed)}>
        <span class="nm">De-embedding</span>
        <span class="st">{(settings.reference_ohm ?? 50) === 50 ? "" : `Z0 ${numberText(settings.reference_ohm!)} Ω · `}{extension.on ? "extension on" : "extension off"} · {fixtures.filter((fixture) => fixture.enabled !== false).length} fixtures on</span>
      </button>
    </div>
    {#if openDeembed}
      <div class="sbody">
        <div class="pgrid">
          <div class="lab"><label for={`${session.deviceId}-reference-ohm`}>Ref. impedance</label></div>
          <input
            class="box wide"
            type="text"
            inputmode="decimal"
            id={`${session.deviceId}-reference-ohm`}
            value={`${numberText(settings.reference_ohm ?? 50)} Ω`}
            onchange={(event) => {
              const parsed = parseQuantity(event.currentTarget.value, "Ω");
              if (parsed.ok && parsed.value > 0) {
                void measure.update(stream, { reference_ohm: parsed.value });
              }
              event.currentTarget.value = `${numberText(settings.reference_ohm ?? 50)} Ω`;
            }}
          />
        </div>
        <label class="opt">
          <input type="checkbox" class="switch" checked={extension.on} onchange={(event) => void measure.update(stream, { port_extension: { ...extension, on: event.currentTarget.checked } })} />
          Port extension
        </label>
        {#each port_numbers as port (port)}
          {@const delay = extension.ports[port - 1].delay ?? 0}
          {@const vf = extension.ports[port - 1].velocity_factor ?? 1}
          <div class="pgrid" data-port={port}>
            {#each extension_fields as field (field.key)}
              <div class="lab"><label for={`${session.deviceId}-ext-${port}-${field.key}`}>P{port} {field.label}</label></div>
              <input
                class="box wide"
                type="text"
                id={`${session.deviceId}-ext-${port}-${field.key}`}
                aria-label={`Port ${port} ${field.label}`}
                value={extensionText(port, field.key, field.unit)}
                onchange={(event) => commitExtension(port, field.key, field.unit, event.currentTarget)}
              />
            {/each}
            <div class="lab"><label for={`${session.deviceId}-ext-${port}-length`}>P{port} length (m)</label></div>
            <input
              class="box wide"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-ext-${port}-length`}
              aria-label={`Port ${port} length`}
              value={numberText(Number(distanceOfSeconds(delay, vf, false).toPrecision(6)))}
              onchange={(event) => commitLength(port, event.currentTarget.value, String(vf))}
            />
            <div class="lab"><label for={`${session.deviceId}-ext-${port}-vf`}>P{port} vel. factor</label></div>
            <input
              class="box wide"
              type="text"
              inputmode="decimal"
              id={`${session.deviceId}-ext-${port}-vf`}
              aria-label={`Port ${port} velocity factor`}
              value={numberText(vf)}
              onchange={(event) => {
                const next = Number(event.currentTarget.value.replace(",", "."));
                if (next > 0 && next <= 1) {
                  patchPort(port, { velocity_factor: next });
                }
              }}
            />
          </div>
          <div class="bar two">
            <button title="Connect an open or short first" onclick={() => void measure.autoExtension(stream, port).then((limit) => (maxDelay = limit ?? maxDelay))}>
              Auto port {port} (open or short)
            </button>
          </div>
        {/each}
        {#if maxDelay !== null}
          <p class="twarn" data-testid="max-delay">Max. delay at this point spacing: {formatSI(maxDelay, "s").mantissa} {formatSI(maxDelay, "s").unit}</p>
        {/if}
        {#each port_numbers as port (port)}
          {#each fixtures as fixture, index (index)}
            {#if fixture.port === port}
              <div class="sect" data-fixture={fixture.name}>
                <div class="shead">
                  <span class="nm">P{port} {fixture.name}</span>
                  <span class="sp">
                    <input type="checkbox" class="switch" aria-label={`Apply ${fixture.name} on port ${port}`} checked={fixture.enabled !== false} onchange={(event) => patchFixture(index, { enabled: event.currentTarget.checked })} />
                    <button class="quiet" aria-label={`Move ${fixture.name} on port ${port} earlier`} title="Apply earlier" onclick={() => setFixtures(moveFixtureUp(fixtures, index))}>↑</button>
                    <button class="trash" aria-label={`Delete ${fixture.name} on port ${port}`} title="Delete the fixture" onclick={() => setFixtures(fixtures.filter((_fixture, at) => at !== index))}></button>
                  </span>
                </div>
                <div class="pgrid">
                  <div class="lab"><label for={`${session.deviceId}-fixture-${index}-mode`}>Action</label></div>
                  <select class="box wide" id={`${session.deviceId}-fixture-${index}-mode`} aria-label={`Action of ${fixture.name} on port ${port}`} value={fixture.mode} onchange={(event) => patchFixture(index, { mode: event.currentTarget.value === "embed" ? "embed" : "deembed" })}>
                    <option value="deembed">De-embed (remove)</option>
                    <option value="embed">Embed (add)</option>
                  </select>
                  <div class="lab"><label for={`${session.deviceId}-fixture-${index}-side`}>Faces VNA</label></div>
                  <select class="box wide" id={`${session.deviceId}-fixture-${index}-side`} aria-label={`VNA side of ${fixture.name} on port ${port}`} value={String(fixture.vna_side)} onchange={(event) => patchFixture(index, { vna_side: event.currentTarget.value === "2" ? 2 : 1 })}>
                    <option value="1">File port 1</option>
                    <option value="2">File port 2</option>
                  </select>
                </div>
              </div>
            {/if}
          {/each}
          <div class="bar two">
            <FileButton testid={`import-fixture-${port}`} label={`Import a fixture of port ${port}`} accept=".s2p" onFile={(file) => measure.importFixture(stream, port, file)}>
              Import .s2p to port {port}…
            </FileButton>
          </div>
        {/each}
        {#each header?.deembed?.warnings ?? [] as warning, at (at)}
          <p class="twarn" data-testid="deembed-warning">{warning}</p>
        {/each}
      </div>
    {/if}
  </div>
{/if}
{#if fieldError !== ""}
  <p class="message">{fieldError}</p>
{/if}

<style>
  .bar.two {
    display: grid;
    grid-template-columns: 1fr 1fr;
  }
  .message {
    margin: 0;
    font-size: 0.8em;
    color: var(--danger);
  }
  .opt {
    display: flex;
    gap: 0.4rem;
    align-items: center;
  }
  .twarn {
    margin: 0;
    color: var(--text-dim);
    font-size: 0.9em;
  }
</style>
