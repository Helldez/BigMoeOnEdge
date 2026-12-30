<script lang="ts">
  // For developers, folded under the plan: the command line the plan runs as, with Copy, and the
  // diagnostic copy (the command and the planner's whole account, for a bug report). The one place
  // a command is copied from, with the same words on every UI.
  import { copier, type CopyState } from '../../lib/clipboard';
  import { commandLine } from '../../lib/format';
  import { diagnosticText } from '../../lib/plan';
  import type { PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();
  const PLANNING_DOC = 'https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/hardware-planning.md';

  let command = $derived(plan.args?.length ? commandLine(plan.args) : '');
  let copied = $state<CopyState>('idle');
  const copyCommand = copier((_, state) => (copied = state), { failureStays: false });
  let diag = $state<CopyState>('idle');
  const copyDiag = copier((_, state) => (diag = state));
</script>

<details class="dev">
  <summary>{t('machine.dev')}</summary>
  {#if plan.not_applicable?.length}
    <p class="warn-text">{t('plan.notApplicable')} {plan.not_applicable.join(', ')}</p>
  {/if}
  {#if command}
    <details class="command">
      <summary>{t('plan.section.command')}</summary>
      <pre class="cmd">{command}</pre>
      <button type="button" class="small" onclick={() => copyCommand(command)}>
        {copied === 'ok' ? t('action.copied') : copied === 'failed' ? t('action.copyFailed') : t('action.copy')}
      </button>
    </details>
  {/if}
  <div class="row">
    <button type="button" onclick={() => copyDiag(diagnosticText(plan.args ?? [], plan.explain ?? ''))}>{t('plan.diagnostic')}</button>
    <span class="muted">{t('plan.diagnostic.help')}</span>
    {#if diag === 'ok'}<span class="ok-text" role="status">{t('plan.diagnostic.copied')}</span>{/if}
    <a class="doc" href={PLANNING_DOC} target="_blank" rel="noopener noreferrer">{t('plan.howItDecides')}</a>
  </div>
  {#if diag === 'failed'}
    <div class="banner warn">
      <span>{t('plan.clipboard')}</span>
      <pre class="cmd">{diagnosticText(plan.args ?? [], plan.explain ?? '')}</pre>
    </div>
  {/if}
</details>

<style>
  .dev {
    margin-top: var(--s6);
  }
  .dev > summary {
    cursor: pointer;
    color: var(--muted);
  }
  .command {
    margin-top: var(--s3);
  }
  .command > summary {
    cursor: pointer;
    font-weight: 600;
  }
  .command .cmd {
    margin: var(--s2) 0;
  }
  .row {
    display: flex;
    align-items: center;
    gap: 0.75rem;
    flex-wrap: wrap;
    margin-top: 0.75rem;
  }
  .doc {
    font-size: var(--fs-md);
  }
  .cmd {
    width: 100%;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    user-select: all;
    margin: 0;
    max-height: 16rem;
    overflow: auto;
  }
  .warn-text {
    color: var(--warn);
    margin: 0;
  }
  .ok-text {
    color: var(--ok);
    margin: 0;
  }
</style>
