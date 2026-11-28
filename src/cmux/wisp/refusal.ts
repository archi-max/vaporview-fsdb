// vscode-port: the open-refusal text a failed-open tab shows. Pure (no vscode import) so a unit test can run it.
// A plan-size refusal is a size limit (the file itself is fine) and names vaporview.wisp.planBudgetMB; other refusals
// give the reader's reason. Never "corrupted": the helper cannot tell a damaged file from one it does not support.
// From snapshot 15.15 the helper appends "; on this helper <hint>" naming its own environment variable
// (RUN_PLAN_BUDGET_MB=N, or FPLAN_MAX_PLAN_BYTES / RUN_PLAN_MAX_PLAN_BYTES when the plan is over the largest budget).
// Users set vaporview.wisp.planBudgetMB, not that variable, so the hint is turned into the setting and its value.
export const PLAN_SETTING = 'vaporview.wisp.planBudgetMB';
export const ENV_SETTING = 'vaporview.wisp.env';
export const PLAN_LIMIT = /plan:? (byte|text size) limit/i;  // 15.11 "plan byte limit", older "plan: text size limit"
const HELPER_HINT = '; on this helper ';
export function refusalMessage(name: string, error: string, budgetMB: string | undefined): string {
  if (PLAN_LIMIT.test(error)) {
    const cut = error.indexOf(HELPER_HINT);
    const base = cut >= 0 ? error.slice(0, cut) : error, hint = cut >= 0 ? error.slice(cut + HELPER_HINT.length) : '';
    const now = budgetMB ? `now ${budgetMB} MiB` : 'now the helper default';
    const head = `${name} was not opened: its read plan is larger than wisp-helper's plan budget. This is a size limit, not a damaged file. `;
    const byteCaps = /with FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES unset/.test(hint)
      ? ` Remove FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES from "${ENV_SETTING}" first: a byte cap there replaces the budget.` : '';
    const over = /over the largest RUN_PLAN_BUDGET_MB \((\d+)\).*at least (\d+)/.exec(hint);
    if (over) {
      return head + `The plan needs more than the largest "${PLAN_SETTING}" (${over[1]} MiB), so raising the setting does not ` +
        `open it. FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES in "${ENV_SETTING}", both at least ${over[2]}, raise the two caps. Helper: ${base}`;
    }
    const need = /RUN_PLAN_BUDGET_MB=(\d+)/.exec(hint);
    const to = need ? `to at least ${need[1]}` : '(up to 32768)';
    return head + `Set "${PLAN_SETTING}" ${to} (${now}) and open the file again.${byteCaps} Helper: ${base}`;
  }
  return `${name} could not be read: wisp-helper refused it (${error}).`;
}
