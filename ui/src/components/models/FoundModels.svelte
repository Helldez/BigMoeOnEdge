<script lang="ts">
  // The models this computer is offered: the catalog and, after it, what the server found at its
  // sources (GET /api/discover), so nobody edits a list for a new model to be offered. A found model
  // is a row like the catalog's, with the same check; Get adds it at the commit it was found at,
  // then downloads it. Each row carries its one action, by the state the library gives it.
  import ModelAdvisor from '../advisor/ModelAdvisor.svelte';
  import { formatBytes, resumeLabel } from '../../lib/format';
  import type { LibraryRow } from '../../lib/library';
  import type { CatalogEntry, ModelsResponse } from '../../lib/types';
  import { advisor } from '../../stores/advisor.svelte';
  import type { LibraryActions } from '../../stores/library.svelte';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let { data, rows, loading, actions }: { data: ModelsResponse; rows: LibraryRow[]; loading: boolean; actions: LibraryActions } = $props();

  let pending = $derived(actions.pending);
  let found = $derived(
    new Map(
      (advisor.discovered?.models ?? [])
        .filter((m) => !data.catalog.some((c) => c.id === m.id || (m.variants ?? []).some((v) => v.id === c.id)))
        .map((m) => [m.id, m]),
    ),
  );
  let offered = $derived<CatalogEntry[]>([
    ...data.catalog,
    ...[...found.values()].map(
      (m): CatalogEntry => ({ id: m.id, title: m.title, quant: m.quant, file: m.name, bytes: m.bytes, blurb: m.blurb, status: 'available', note: t('advisor.foundAt', { publisher: m.publisher }) }),
    ),
  ]);
  // The catalog row the panel beside the table speaks of: the one picked, else the loaded one.
  let pickedId = $state('');
  let rowByEntry = $derived(new Map(rows.filter((r) => r.entry).map((r) => [r.entry!.id, r])));
  let loadedEntry = $derived(rows.find((r) => r.state === 'loaded' && r.entry)?.entry?.id ?? '');
</script>

{#snippet advAction(e: CatalogEntry)}
  <!-- The row's one action, by the state the library gives it: what the list below offers in full. -->
  {@const r = rowByEntry.get(e.id)}
  {@const st = r?.state ?? (e.status === 'on_disk' ? 'on_disk' : e.status === 'downloading' ? 'downloading' : 'available')}
  {#if st === 'loaded'}
    <span class="muted state-word">{t('advisor.loaded')}</span>
  {:else if st === 'on_disk' && r?.local}
    {@const path = r.local.path}
    <button type="button" class="small" disabled={loading || pending[`load:${path}`]} onclick={() => actions.load(path)}>{t('models.load')}<span class="visually-hidden"> {e.title}</span></button>
  {:else if st === 'on_disk'}
    <span class="muted state-word">{t('advisor.onDisk')}</span>
  {:else if st === 'downloading'}
    {@const dl = server.downloads[e.id]}
    {@const got = dl?.received ?? e.received ?? 0}
    {@const of = dl?.total || e.bytes}
    <span class="muted state-word figure">{of > 0 ? `${Math.floor((100 * got) / of)}%` : t('advisor.downloading')}</span>
  {:else if found.has(e.id)}
    {@const m = found.get(e.id)!}
    {@const fc = advisor.checks[e.id]}
    {@const size = fc?.state === 'done' && fc.check.picked ? fc.check.picked.bytes : e.bytes}
    <button type="button" class="small" disabled={pending[`dl:${e.id}`]} onclick={() => actions.getFound(m)} title={t('advisor.download', { size: formatBytes(size) })}>
      {t('advisor.get')}<span class="visually-hidden"> {fc?.state === 'done' && fc.check.picked ? fc.check.picked.name : e.title}, {formatBytes(size)}</span>
    </button>
  {:else}
    <button type="button" class="small" disabled={pending[`dl:${e.id}`]} onclick={() => actions.download(e)} title={e.partial ? resumeLabel(e.received ?? 0, e.bytes) : t('advisor.download', { size: formatBytes(e.bytes) })}>
      {e.partial ? t('advisor.resume') : t('advisor.get')}<span class="visually-hidden"> {e.title}, {formatBytes(e.bytes)}</span>
    </button>
  {/if}
{/snippet}

{#if offered.length}
  <section class="block" aria-labelledby="advisor-title">
    <h2 id="advisor-title">{t('advisor.title')}</h2>
    <p class="muted lead">{t('advisor.lead')}</p>
    <ModelAdvisor entries={offered} selected={pickedId || loadedEntry} onPick={(id) => (pickedId = id)} action={advAction} dominated="hide" />
  </section>
{/if}

<style>
  .lead {
    margin: 0 0 var(--s4);
    max-width: 44rem;
  }
  .state-word {
    font-size: var(--fs-sm);
  }
</style>
