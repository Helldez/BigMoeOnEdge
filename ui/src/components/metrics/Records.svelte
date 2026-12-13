<script lang="ts">
  // The per-token records the server keeps (docs/screens.md, "Metrics"): the switch that writes one
  // for each model loaded, the list, newest first, and one record opened, or two compared. The same
  // views on every UI; the files are the server's, so Download and Delete go through it.
  import { onMount } from 'svelte';
  import Glossary from './Glossary.svelte';
  import RecordCompare from './RecordCompare.svelte';
  import RecordView from './RecordView.svelte';
  import { api, errorText } from '../../lib/api';
  import { formatBytes } from '../../lib/format';
  import { saveText } from '../../lib/save';
  import type { MetricsRecords } from '../../lib/types';
  import { LOCALE, t } from '../../lib/text';

  let data = $state<MetricsRecords | null>(null);
  let error = $state('');
  let busy = $state(false);
  /** Ticked for a comparison: at most two, the earlier ticked first. */
  let ticked = $state<string[]>([]);
  let view = $state<{ kind: 'list' } | { kind: 'open'; name: string } | { kind: 'compare'; a: string; b: string }>({ kind: 'list' });

  async function refresh() {
    try {
      data = await api.metricsRecords();
      ticked = ticked.filter((n) => data?.records.some((r) => r.name === n));
    } catch (e) {
      error = errorText(e);
    }
  }
  onMount(refresh);

  async function setRecording(on: boolean) {
    busy = true;
    error = '';
    try {
      const r = await api.setRecording(on);
      if (data) data.recording = r.recording;
    } catch (e) {
      error = errorText(e);
    } finally {
      busy = false;
    }
  }

  async function download(name: string) {
    error = '';
    try {
      saveText(name, await api.metricsRecord(name), 'text/csv');
    } catch (e) {
      error = errorText(e);
    }
  }

  async function remove(name: string) {
    error = '';
    try {
      await api.deleteMetricsRecord(name);
      if (view.kind !== 'list') view = { kind: 'list' };
      await refresh();
    } catch (e) {
      error = errorText(e);
    }
  }

  function tick(name: string, on: boolean) {
    ticked = on ? [...ticked.filter((n) => n !== name), name].slice(-2) : ticked.filter((n) => n !== name);
  }

  const when = (s: number) => new Date(s * 1000).toLocaleString(LOCALE, { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
</script>

<section class="records" aria-labelledby="records-title">
  <h2 id="records-title">{t('metrics.records.title')}</h2>
  <div class="setting">
    <label class="what" for="recording">
      <span class="label">{t('metrics.records.recording')}</span>
      <span class="muted small">{t('metrics.records.recording.help')}</span>
    </label>
    <input
      id="recording"
      type="checkbox"
      class="switch"
      role="switch"
      checked={data?.recording === true}
      disabled={!data || busy}
      onchange={(e) => setRecording(e.currentTarget.checked)}
    />
  </div>
  {#if error}<p class="banner error" role="alert">{t('metrics.records.failed')} {error}</p>{/if}

  {#if view.kind === 'open'}
    <RecordView name={view.name} onback={() => (view = { kind: 'list' })} ondownload={download} ondelete={remove} />
  {:else if view.kind === 'compare'}
    <RecordCompare a={view.a} b={view.b} onback={() => (view = { kind: 'list' })} />
  {:else if data === null}
    {#if !error}<div class="skeleton" style:height="3rem"></div>{/if}
  {:else if data.records.length === 0}
    <p class="muted">{data.recording ? t('metrics.records.none.on') : t('metrics.records.none')}</p>
  {:else}
    <p class="muted small">{t('metrics.records.tickTwo')}</p>
    <ul class="list">
      {#each data.records as r (r.name)}
        <li>
          <input type="checkbox" checked={ticked.includes(r.name)} aria-label={t('metrics.records.tick', { name: r.name })} onchange={(e) => tick(r.name, e.currentTarget.checked)} />
          <button type="button" class="name" onclick={() => (view = { kind: 'open', name: r.name })}>
            <span>{when(r.modified)}</span>
            <span class="muted small figure">{r.name}, {formatBytes(r.bytes)}</span>
          </button>
          {#if r.current}<span class="badge ok">{t('metrics.records.current')}</span>{/if}
          <button type="button" class="ghost small" onclick={() => download(r.name)}>{t('metrics.records.download')}</button>
          <button type="button" class="ghost small" disabled={r.current} title={r.current ? t('metrics.records.current.help') : ''} onclick={() => remove(r.name)}>{t('action.delete')}</button>
        </li>
      {/each}
    </ul>
    <button type="button" disabled={ticked.length !== 2} onclick={() => (view = { kind: 'compare', a: ticked[0], b: ticked[1] })}>{t('metrics.records.compare')}</button>
  {/if}
  <Glossary />
</section>

<style>
  .records {
    margin-top: var(--s6);
  }
  .records > h2 {
    font-size: var(--fs-lg);
    margin: 0 0 var(--s1);
  }
  .list {
    list-style: none;
    padding: 0;
    margin: var(--s2) 0 var(--s3);
  }
  .list li {
    display: flex;
    align-items: center;
    gap: var(--s2);
    padding: var(--s2) 0;
    border-top: var(--edge) solid var(--line);
  }
  .name {
    flex: 1;
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    text-align: left;
    border: none;
    background: none;
    box-shadow: none;
    padding: 0;
    min-height: 0;
    color: var(--text);
    font-weight: inherit;
    min-width: 0;
    overflow-wrap: anywhere;
  }
  .name:hover:not(:disabled) {
    background: none;
  }
  .name:hover span:first-child {
    color: var(--accent-ink);
  }
</style>
