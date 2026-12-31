import { startParams, underWay, type Profile, type RunEstimate, type RunFields, type RunPlan, type RunStatus } from "./run";
import { browserStorage } from "./storage";
import type { ProtocolClient } from "./protocol";
import { plan_prefix } from "./workspace_store";

/** A missing or broken entry gives none. */
function keptPlan(address: string): RunPlan | null {
  try {
    const kept = JSON.parse(browserStorage("sessionStorage").getItem(plan_prefix + address) ?? "null") as RunPlan | null;
    return kept !== null && Array.isArray(kept.profile?.steps) && Array.isArray(kept.off) ? kept : null;
  } catch {
    return null;
  }
}

/** The standards the server ships: the same for every device, so asked once. */
export class Profiles {
  list = $state.raw<Profile[]>([]);
  fields = $state.raw<RunFields | null>(null); // the form of a profile
  private asked = false;
  private readonly client: ProtocolClient;

  constructor(client: ProtocolClient) {
    this.client = client;
  }

  ask(): void {
    if (this.asked) {
      return;
    }
    this.asked = true;
    this.client
      .request<{ profiles?: Profile[]; fields?: RunFields }>("run.profiles")
      .then((answer) => {
        this.list = answer.profiles ?? [];
        this.fields = answer.fields ?? null;
      })
      .catch(() => {
        this.asked = false;
      });
  }
}

/** The measurement run of one device: the one of the server, the plan of the next and its time. */
export class RunState {
  status = $state.raw<RunStatus | null>(null);
  plan = $state.raw<RunPlan | null>(null);
  estimate = $state.raw<RunEstimate | null>(null); // of the next start
  private timer: ReturnType<typeof setTimeout> | undefined;
  private estimates = 0;
  private readonly client: ProtocolClient;
  private readonly deviceId: string;
  private readonly shared: Profiles;
  private readonly address: () => string | undefined;

  constructor(client: ProtocolClient, deviceId: string, shared: Profiles, address: () => string | undefined) {
    this.client = client;
    this.deviceId = deviceId;
    this.shared = shared;
    this.address = address;
  }

  get profiles(): Profile[] {
    return this.shared.list;
  }

  get fields(): RunFields | null {
    return this.shared.fields;
  }

  /** A page that did not start the run takes its profile for the next start. */
  took(run: RunStatus | null): void {
    this.status = run;
    if (run !== null && this.plan === null) {
      const off = run.steps.filter((step) => step.state === "off").map((step) => step.id);
      this.setPlan({ profile: run.profile, inputs: run.inputs, off, rbw: run.rbw });
    }
  }

  /** Once the device's address is known: the plan kept for it, else the one already made. */
  restore(address: string): void {
    const plan = keptPlan(address) ?? this.plan;
    if (plan !== null) {
      this.setPlan(plan);
    }
  }

  setPlan(plan: RunPlan | null): void {
    if (plan?.profile !== this.plan?.profile) {
      ++this.estimates; // an answer on its way is the old profile's
      this.estimate = null;
    }
    this.plan = plan;
    const address = this.address();
    if (address === undefined) {
      return; // stored by `restore`
    }
    try {
      if (plan === null) {
        browserStorage("sessionStorage").removeItem(plan_prefix + address);
      } else {
        browserStorage("sessionStorage").setItem(plan_prefix + address, JSON.stringify(plan));
      }
    } catch {
      // without storage it goes with the page
    }
  }

  /** The time of the next start, asked 300 ms after the last change. */
  askEstimate(stream: string): void {
    clearTimeout(this.timer);
    this.timer = setTimeout(() => void this.ask(stream), 300);
  }

  private async ask(stream: string): Promise<void> {
    const plan = this.plan;
    if (plan === null || (this.status !== null && underWay(this.status))) {
      return;
    }
    const asked = ++this.estimates;
    // A refusal is Start's to say: there is just no time then.
    const answer = await this.client.request<RunEstimate>("run.estimate", { ...startParams(stream, plan), device: this.deviceId }).catch(() => null);
    if (asked === this.estimates) {
      this.estimate = answer;
    }
  }
}
