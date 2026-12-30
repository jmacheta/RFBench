/** The state of a tile's export buttons: why one is off, and what its tooltip says. */

import { csvPlan, touchstonePlan, type CsvInput, type TouchstonePlan } from "./export";
import type { DecodedFrame } from "./protocol";

/** null before the first frame. */
export function csvState(input: CsvInput | null): { reason: string; title: string } {
  const reason = input === null ? "no frame yet" : (csvPlan(input).reason ?? "");
  return { reason, title: reason === "" ? "Export CSV" : `Export CSV — ${reason}` };
}

export function touchstoneState(frame: DecodedFrame | null): { plan: TouchstonePlan; reason: string; title: string } {
  const plan: TouchstonePlan = frame === null ? { kind: null, reason: "no frame yet", reflection: "", leftOut: [] } : touchstonePlan(frame);
  if (plan.kind === null) {
    const reason = plan.reason ?? "the frame fits no kind";
    return { plan, reason, title: `Export Touchstone — ${reason}` };
  }
  const left = plan.kind === "s1p" && plan.leftOut.length > 0 ? ` — ${plan.leftOut.join(" and ")} ${plan.leftOut.length === 1 ? "is" : "are"} left out` : "";
  return { plan, reason: "", title: `Export Touchstone (.${plan.kind})${left}` };
}
