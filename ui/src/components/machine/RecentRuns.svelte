<script lang="ts">
  // The runs this server made, newest first: the model, whether the plan set it up or the person
  // changed something, the speed it was expected at against the speed it wrote at, and Load again,
  // which opens the run as it was (its settings and its plan) without measuring anything.
  import { api, errorText, isStopped } from '../../lib/api';
  import { pace, runSettings, shortValue } from '../../lib/machine';
  import { rateText } from '../../lib/plan';
  import type { RunEntry } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let runs = $state<RunEntry[] | null>(null);
  let asked = $state('');
  let error = $state('');
  let openId = $state('');
  function refresh() {
    api.runs().then(
      (r) => (runs = r.runs),
      () => (runs ??= []),
    );
  }
  // Again whenever the engine's state changes: a load begins a run, and a turn adds to what it measured.
  let engineState = $derived(`${server.info?.state ?? ''}:${server.turnsDone}`);
  $effect(() => {
    void engineState;
    refresh();
  });
  let busy = $derived(asked !== '' || server.info?.state === 'planning' || server.info?.state === 'loading');
  async function loadAgain(r: RunEntry) {
    if (!r.id || busy) return;
    asked = r.id;
    error = '';
    try {
      await api.loadRun(r.id);
    } catch (e) {
      // A load the person stopped is said by the status bar, not as this action's error.
      if (!isStopped(e)) error = errorText(e);
    } finally {
      asked = '';
      refresh();
    }
  }
  const when = (s: number) => new Date(s * 1000).toLocaleString(undefined, { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
  const rowKey = (r: RunEntry, i: number) => r.id || `${r.started}:${i}`;
  const toggleDetails = (key: string) => (openId = openId === key ? '' : key);
  const sourceLabel = (src?: string) => (src ? t(`machine.runs.source.${src}`) : '');
</script>

{#if runs === null}
  <div class="skeleton" style:height="4rem"></div>
{:else if runs.length === 0}
  <p class="muted">{t('machine.runs.none')}</p>
{:else}
  {#snippet action(r: RunEntry, key: string)}
    {@const open = openId === key}
    <span class="row-actions">
      <button type="button" class="button small ghost" aria-expanded={open} onclick={() => toggleDetails(key)}>
        {open ? t('machine.runs.hideDetails') : t('machine.runs.details')}
      </button>
      {#if r.current}
        <span class="badge ok">{t('machine.runs.current')}</span>
      {:else if r.id && r.loadable}
        <button type="button" class="button small" disabled={busy} onclick={() => loadAgain(r)}>
          {asked === r.id ? t('machine.runs.loading') : t('machine.runs.loadAgain')}
        </button>
      {:else if r.id}
        <span class="muted small">{t('machine.runs.gone')}</span>
      {/if}
    </span>
  {/snippet}
  {#if error}<p class="banner error" role="alert">{error}</p>{/if}
  <div class="wrap">
  <table class="runs">
    <thead>
      <tr><th>{t('machine.runs.model')}</th><th>{t('machine.runs.setup')}</th><th class="r">{t('machine.runs.expected')}</th><th class="r">{t('machine.runs.measured')}</th><th class="act-col"><span class="visually-hidden">{t('machine.runs.loadAgain')}</span></th></tr>
    </thead>
    <tbody>
      {#each runs as r, i (rowKey(r, i))}
        {@const key = rowKey(r, i)}
        {@const open = openId === key}
        {@const p = pace(r.measured_tok_s, r.predicted_tok_s)}
        {@const details = runSettings(r)}
        <tr>
          <td class="name">
            <strong>{r.model}</strong><br /><span class="muted small">{when(r.started)}</span>
            <!-- Narrow, the action goes under the name: the table's last column would leave the screen. -->
            <span class="act-inline">{@render action(r, key)}</span>
          </td>
          <td>
            <span class="badge {r.auto ? 'ok' : ''}">{r.auto ? t('machine.runs.auto') : t('machine.runs.manual')}</span>
            {#each r.changed as c (c.key)}<span class="chip" title={c.value_text}>{c.label}: <span class="c-value">{shortValue(c.value_text)}</span></span>{/each}
          </td>
          <td class="r figure">{r.predicted_tok_s ? rateText(r.predicted_tok_s) : '-'}</td>
          <td class="r figure">
            {r.measured_tok_s > 0 ? rateText(r.measured_tok_s) : '-'}
            {#if p !== null}<span class="badge {p >= 1 ? 'ok' : 'warn'}">{p >= 1 ? '+' : ''}{Math.round((p - 1) * 100)}%</span>{/if}
          </td>
          <td class="r act-col">{@render action(r, key)}</td>
        </tr>
        {#if open}
          <tr class="details-row">
            <td colspan="5">
              <div class="details">
                {#if r.sentence}<p class="sentence">{r.sentence}</p>{/if}
                {#if r.tokens > 0 || (r.cache_hit_pct !== undefined && r.cache_hit_pct >= 0)}
                  <p class="muted small figure meta">
                    {#if r.tokens > 0}<span>{t('machine.runs.tokens', { n: r.tokens })}</span>{/if}
                    {#if r.cache_hit_pct !== undefined && r.cache_hit_pct >= 0}<span>{t('machine.runs.cacheHit', { pct: Math.round(r.cache_hit_pct) })}</span>{/if}
                  </p>
                {/if}
                {#if details.length === 0}
                  <p class="muted small">{t('machine.runs.allDefault')}</p>
                {:else}
                  <ul class="settings-list">
                    {#each details as s (`${s.source ?? ''}:${s.key}`)}
                      <li>
                        <span class="s-label">{s.label}</span>
                        <span class="s-value figure" title={s.value_text}>{shortValue(s.value_text)}</span>
                        {#if s.default_text}<span class="muted small">({t('machine.runs.defaultWas', { value: s.default_text })})</span>{/if}
                        {#if s.source}<span class="badge small">{sourceLabel(s.source)}</span>{/if}
                      </li>
                    {/each}
                  </ul>
                {/if}
              </div>
            </td>
          </tr>
        {/if}
      {/each}
    </tbody>
  </table>
  </div>
  <p class="muted small">{t('machine.runs.note')}</p>
{/if}

<style>
  .wrap {
    container-type: inline-size;
  }
  .act-inline {
    display: none;
  }
  .runs {
    width: 100%;
    border-collapse: collapse;
    font-size: var(--fs-md);
  }
  th {
    text-align: left;
    font-weight: 500;
    color: var(--muted);
    font-size: var(--fs-sm);
    padding: 0 var(--s2) var(--s2);
    border-bottom: var(--edge) solid var(--line);
  }
  td {
    padding: var(--s3) var(--s2);
    border-bottom: var(--edge) solid var(--line);
    vertical-align: top;
  }
  .name {
    overflow-wrap: anywhere;
  }
  .r {
    text-align: right;
    white-space: nowrap;
  }
  .chip {
    display: inline-block;
    margin: 0.15rem 0.25rem 0 0;
    font-size: var(--fs-sm);
    padding: 0.05rem 0.45rem;
    border-radius: var(--pill);
    background: var(--accent-tint);
    color: var(--accent-ink);
  }
  .row-actions {
    display: inline-flex;
    flex-wrap: wrap;
    gap: var(--s2);
    align-items: center;
    justify-content: flex-end;
  }
  .details-row td {
    background: var(--surface-2);
    padding: var(--s3) var(--s4);
  }
  .details {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    font-size: var(--fs-sm);
  }
  .sentence,
  .meta {
    margin: 0;
    display: flex;
    flex-wrap: wrap;
    gap: var(--s3);
  }
  .settings-list {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .settings-list li {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    gap: var(--s2);
  }
  .s-label {
    font-weight: 550;
  }
  .s-value {
    color: var(--accent-ink);
  }
  /* A value may be one long word (a path, a list of tensors): unbroken, it would widen the whole table. */
  .c-value,
  .s-value {
    min-width: 0;
    overflow-wrap: anywhere;
  }
  @container (max-width: 560px) {
    .act-col {
      display: none;
    }
    .act-inline {
      display: block;
      margin-top: var(--s2);
    }
    /* Details lists these too; beside the speeds they would push them off a phone's screen. */
    .chip {
      display: none;
    }
    .r {
      white-space: normal;
    }
    .row-actions {
      justify-content: flex-start;
    }
  }
</style>
