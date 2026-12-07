<script lang="ts">
  // The plan's decisions as steps, in the order the planner took them: each says what it decided
  // and why, and may be changed with the plan's answer beside it before anything is kept. The ones a
  // settings form offers come first; the deeper ones are folded. The plan's notes - the facts it
  // stood on - close the list.
  import DecisionStep from './DecisionStep.svelte';
  import { planNotes, planSteps } from '../../lib/machine';
  import type { PlanAvailable } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();

  const userKeys = $derived(new Set(server.config?.user_keys ?? []));
  const steps = $derived(planSteps(plan.decisions, server.params ?? [], userKeys));
  const notes = $derived(planNotes(plan.decisions));
  let message = $state('');
</script>

{#if message}
  <p class="banner ok" role="status">{message} {server.ready ? t('machine.nextLoad') : ''}</p>
{/if}
{#if steps.main.length || steps.more.length}
  <div class="head" aria-hidden="true">
    <span>{t('machine.col.decision')}</span><span>{t('machine.col.value')}</span><span>{t('machine.col.source')}</span><span></span>
  </div>
{:else}
  <p class="muted">{t('plan.decisions.none')}</p>
{/if}
<ol class="steps">
  {#each steps.main as s (s.spec.key)}
    <DecisionStep step={s} onKept={(m) => (message = m)} />
  {/each}
</ol>
{#if steps.more.length}
  <details class="more">
    <summary>{t('machine.moreSteps', { n: steps.more.length })}</summary>
    <ol class="steps">
      {#each steps.more as s (s.spec.key)}
        <DecisionStep step={s} onKept={(m) => (message = m)} />
      {/each}
    </ol>
  </details>
{/if}
{#if notes.length}
  <details class="more">
    <summary>{t('machine.notes', { n: notes.length })}</summary>
    <dl class="notes">
      {#each notes as n (n.knob)}
        <dt>{n.label ?? n.knob}{#if n.value_text}<span class="figure nv">{n.value_text}</span>{/if}</dt>
        <dd>{n.brief}</dd>
      {/each}
    </dl>
  </details>
{/if}

<style>
  .head {
    display: grid;
    grid-template-columns: minmax(0, 1fr) minmax(7rem, 13rem) 8.5rem 6rem;
    gap: var(--s4);
    padding-bottom: var(--s2);
    border-bottom: var(--edge) solid var(--line);
    color: var(--muted);
    font-size: 0.8125rem;
    font-weight: 600;
  }
  .nv {
    margin-left: var(--s2);
    color: var(--muted);
    font-weight: 500;
  }
  @media (max-width: 720px) {
    .head {
      display: none;
    }
  }
  .steps {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .more {
    margin-top: var(--s4);
  }
  .more summary {
    cursor: pointer;
    color: var(--accent-ink);
    font-size: 0.9375rem;
    font-weight: 550;
  }
  .notes {
    margin: var(--s3) 0 0;
    display: grid;
    grid-template-columns: minmax(10rem, 16rem) minmax(0, 1fr);
    gap: var(--s2) var(--s4);
    font-size: 0.88rem;
  }
  .notes dt {
    font-weight: 600;
  }
  .notes dd {
    margin: 0;
    color: var(--muted);
  }
  @media (max-width: 640px) {
    .notes {
      grid-template-columns: minmax(0, 1fr);
    }
    .notes dd {
      margin-bottom: var(--s2);
    }
  }
</style>
