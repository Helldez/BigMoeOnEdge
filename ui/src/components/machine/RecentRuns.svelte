<script lang="ts">
  // The runs this server made, newest first: the model, whether the plan set it up or the person
  // changed something, and the speed it was expected at against the speed it wrote at.
  import { onMount } from 'svelte';
  import { api } from '../../lib/api';
  import { pace } from '../../lib/machine';
  import { rateText } from '../../lib/plan';
  import type { RunEntry } from '../../lib/types';
  import { t } from '../../lib/text';

  let runs = $state<RunEntry[] | null>(null);
  onMount(() => {
    api.runs().then(
      (r) => (runs = r.runs),
      () => (runs = []),
    );
  });
  const when = (s: number) => new Date(s * 1000).toLocaleString(undefined, { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
</script>

{#if runs === null}
  <div class="skeleton" style:height="4rem"></div>
{:else if runs.length === 0}
  <p class="muted">{t('machine.runs.none')}</p>
{:else}
  <table class="runs">
    <thead>
      <tr><th>{t('machine.runs.model')}</th><th>{t('machine.runs.setup')}</th><th class="r">{t('machine.runs.expected')}</th><th class="r">{t('machine.runs.measured')}</th></tr>
    </thead>
    <tbody>
      {#each runs as r, i (i)}
        {@const p = pace(r.measured_tok_s, r.predicted_tok_s)}
        <tr>
          <td><strong>{r.model}</strong><br /><span class="muted small">{when(r.started)}</span></td>
          <td>
            <span class="badge {r.auto ? 'ok' : ''}">{r.auto ? t('machine.runs.auto') : t('machine.runs.manual')}</span>
            {#each r.changed as c (c.key)}<span class="chip">{c.label}: {c.value_text}</span>{/each}
          </td>
          <td class="r figure">{r.predicted_tok_s ? rateText(r.predicted_tok_s) : '-'}</td>
          <td class="r figure">
            {r.measured_tok_s > 0 ? rateText(r.measured_tok_s) : '-'}
            {#if p !== null}<span class="badge {p >= 1 ? 'ok' : 'warn'}">{p >= 1 ? '+' : ''}{Math.round((p - 1) * 100)}%</span>{/if}
          </td>
        </tr>
      {/each}
    </tbody>
  </table>
  <p class="muted small">{t('machine.runs.note')}</p>
{/if}

<style>
  .runs {
    width: 100%;
    border-collapse: collapse;
    font-size: 0.9rem;
  }
  th {
    text-align: left;
    font-weight: 500;
    color: var(--muted);
    font-size: 0.78rem;
    padding: 0 var(--s2) var(--s2);
    border-bottom: var(--edge) solid var(--line);
  }
  td {
    padding: var(--s3) var(--s2);
    border-bottom: var(--edge) solid var(--line);
    vertical-align: top;
  }
  .r {
    text-align: right;
    white-space: nowrap;
  }
  .chip {
    display: inline-block;
    margin: 0.15rem 0.25rem 0 0;
    font-size: 0.78rem;
    padding: 0.05rem 0.45rem;
    border-radius: var(--pill);
    background: var(--accent-tint);
    color: var(--accent-ink);
  }
  .small {
    font-size: 0.8rem;
  }
</style>
