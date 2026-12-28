import { ScriptError } from '../script-error';
import { type Stage, TIERS, type Tier } from './kinds';

export type Plan = { readonly run: readonly Stage[]; readonly left: readonly Stage[] };

/** The stages of a tier, or exactly the named ones, and what that leaves out. */
export function planStages(
  stages: readonly Stage[],
  { tier, only }: { readonly tier: Tier; readonly only?: string },
): Plan {
  const names = only?.split(',').filter(Boolean);
  const unknown = names?.filter((name) => !stages.some((stage) => stage.name === name)) ?? [];
  if (unknown.length || names?.length === 0) {
    throw new ScriptError(
      'MPMC_UNKNOWN_STAGE',
      `no stage named ${unknown.join(', ') || '(empty)'}`,
      `use some of ${stages.map((stage) => stage.name).join(',')}`,
    );
  }
  const wanted = (stage: Stage) =>
    names ? names.includes(stage.name) : TIERS.indexOf(stage.tier) <= TIERS.indexOf(tier);
  return { run: stages.filter(wanted), left: stages.filter((stage) => !wanted(stage)) };
}
