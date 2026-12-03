<script lang="ts">
  // What each stage of a measurement did, for whoever wants to see the probes at work: a button
  // opens it, and the choice is remembered. Each stage that has ended lists how long it took and
  // what it found, rows the server words (`plan_stage` events); the UI reads no figure of its own.
  // The list stays after the measurement ends, until the next one starts.
  import type { PlanProgress, PlanStage } from '../../lib/types';
  import { formatNum } from '../../lib/format';
  import { t } from '../../lib/text';
  import { prefs } from '../../stores/prefs.svelte';

  let { stages, progress }: { stages: PlanStage[]; progress: PlanProgress | null } = $props();

  type Row = NonNullable<PlanStage['found']>[number];
  /** Consecutive rows of one group under one heading, in the server's order; rows without a group
   *  form a group with no heading. Detail rows are kept apart, for a fold. */
  function sections(rows: Row[]): { group: string; rows: Row[] }[] {
    const out: { group: string; rows: Row[] }[] = [];
    for (const r of rows.filter((x) => !x.detail)) {
      const g = r.group ?? '';
      if (out.length === 0 || out[out.length - 1].group !== g) out.push({ group: g, rows: [] });
      out[out.length - 1].rows.push(r);
    }
    return out;
  }
</script>

<div class="stages">
  <button type="button" class="link" aria-expanded={prefs.planDetails} onclick={() => prefs.setPlanDetails(!prefs.planDetails)}>
    {prefs.planDetails ? t('plan.stages.hide') : t('plan.stages.show')}
  </button>
  {#if prefs.planDetails}
    <div class="card">
      <p class="title">{t('plan.stages.title')}</p>
      {#if stages.length === 0}
        <p class="muted">{t('plan.stages.waiting')}</p>
      {/if}
      <ol>
        {#each stages as s, i (i)}
          <li>
            <p class="head">
              <span class="badge ok">{t('plan.progress.done')}</span>
              <strong>{s.label ?? s.step}</strong>
              {#if s.seconds !== undefined}<span class="figure muted">{t('plan.stages.took', { s: formatNum(s.seconds, 1) })}</span>{/if}
            </p>
            {#if s.found && s.found.length > 0}
              {#each sections(s.found) as sec, k (k)}
                {#if sec.group}<p class="group">{sec.group}</p>{/if}
                <dl>
                  {#each sec.rows as row, j (j)}
                    <dt>{row.label}</dt>
                    <dd class="figure">{row.value}</dd>
                  {/each}
                </dl>
              {/each}
              {@const details = s.found.filter((r) => r.detail)}
              {#if details.length > 0}
                <details>
                  <summary>{t('plan.stages.details', { n: details.length })}</summary>
                  <dl>
                    {#each details as row, j (j)}
                      <dt>{row.label}</dt>
                      <dd class="figure">{row.value}</dd>
                    {/each}
                  </dl>
                </details>
              {/if}
            {:else}
              <p class="muted">{t('plan.stages.nothing')}</p>
            {/if}
          </li>
        {/each}
        {#if progress}
          <li>
            <p class="head"><span class="badge info">{t('plan.progress.running')}</span> <strong>{progress.label ?? progress.step}</strong></p>
          </li>
        {/if}
      </ol>
    </div>
  {/if}
</div>

<style>
  .stages {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 0.6rem;
    margin-bottom: 1rem;
  }
  .card {
    align-self: stretch;
    display: flex;
    flex-direction: column;
    gap: 0.6rem;
  }
  .title {
    margin: 0;
    font-size: 1.15rem;
  }
  ol {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 0.9rem;
  }
  .head {
    margin: 0 0 0.35rem;
    display: flex;
    align-items: center;
    gap: 0.6rem;
  }
  .badge {
    min-width: 5.5rem;
    text-align: center;
  }
  dl {
    display: grid;
    grid-template-columns: minmax(10rem, max-content) 1fr;
    gap: 0.2rem 1rem;
    margin: 0 0 0 6.1rem;
  }
  dt {
    color: var(--muted);
  }
  .group {
    margin: 0.5rem 0 0.2rem 6.1rem;
    font-weight: 600;
  }
  details {
    margin: 0.4rem 0 0 6.1rem;
  }
  details > dl {
    margin: 0.3rem 0 0;
  }
  summary {
    cursor: pointer;
    color: var(--muted);
  }
  dd {
    margin: 0;
    overflow-wrap: anywhere;
  }
  p.muted {
    margin: 0 0 0 6.1rem;
  }
  .stages > .card > p.muted {
    margin: 0;
  }
  @media (max-width: 640px) {
    dl,
    .group,
    details,
    p.muted {
      margin-left: 0;
    }
    dl {
      grid-template-columns: 1fr;
    }
    dd {
      margin-bottom: 0.3rem;
    }
  }
</style>
