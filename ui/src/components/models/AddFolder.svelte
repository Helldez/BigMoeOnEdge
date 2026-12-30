<!--
  "Add a folder": a folder of models already on this computer, listed and loaded where it is (nothing
  is copied or written there). Said where the person asked, in a dialog: what it does, the folder
  (the system's picker in the desktop app, typed in a browser), and what was found in it.
-->
<script lang="ts">
  import Dialog from '../Dialog.svelte';
  import { api, errorText } from '../../lib/api';
  import { desktop, isDesktop } from '../../lib/desktop';
  import { isCompanion } from '../../lib/roles';
  import type { ModelsResponse } from '../../lib/types';
  import { t, tp } from '../../lib/text';

  let {
    open = $bindable(false),
    data,
    onChanged,
  }: { open?: boolean; data: ModelsResponse; onChanged: (next: ModelsResponse) => void } = $props();

  let typed = $state('');
  let busy = $state(false);
  let error = $state('');
  // What the last folder added held: its path and how many models the listing found in it.
  let found = $state<{ dir: string; n: number } | null>(null);

  $effect(() => {
    if (open) {
      typed = '';
      error = '';
      found = null;
    }
  });

  async function add(path: string) {
    busy = true;
    error = '';
    // The server keeps its own spelling of the folder: the one that is new is the folder added.
    // Read before the page takes the answer, which replaces `data`.
    const before = new Set(data.folders?.chosen_scan_dirs ?? []);
    try {
      const next = await api.setModelFolders({ scan_dirs: [...before, path] });
      onChanged(next);
      const dir = next.folders?.chosen_scan_dirs.find((d) => !before.has(d)) ?? path;
      found = { dir, n: next.local.filter((m) => m.dir === dir && !isCompanion(m.role)).length };
      typed = '';
    } catch (e) {
      error = errorText(e);
    } finally {
      busy = false;
    }
  }

  async function pick() {
    const path = await desktop.pickFolder();
    if (path) await add(path);
  }

  function submit(e: SubmitEvent) {
    e.preventDefault();
    if (typed.trim()) add(typed.trim());
  }
</script>

<Dialog bind:open title={t('addFolder.title')}>
  <p class="lead">{t('addFolder.what')}</p>
  {#if found}
    <p class="banner {found.n ? 'info' : 'warn'}" role="status">
      {found.n ? tp('addFolder.found', found.n, { dir: found.dir }) : t('addFolder.none', { dir: found.dir })}
    </p>
  {/if}
  {#if data.folders?.hf_cache}
    {@const cache = data.folders.hf_cache}
    <div class="cache">
      <p>{t('addFolder.hfCache')} <code>{cache}</code></p>
      <button type="button" disabled={busy} onclick={() => add(cache)}>{t('addFolder.hfCache.add')}</button>
    </div>
  {/if}
  {#if isDesktop()}
    <button type="button" class="primary" disabled={busy} onclick={pick}>{found ? t('addFolder.another') : t('addFolder.choose')}</button>
  {:else}
    <form class="row" onsubmit={submit}>
      <!-- svelte-ignore a11y_autofocus -->
      <input autofocus bind:value={typed} placeholder={t('folders.path.scan')} aria-label={t('folders.path.scan')} autocomplete="off" />
      <button type="submit" class="primary" disabled={!typed.trim() || busy}>{t('folders.addOne')}</button>
    </form>
  {/if}
  {#if error}<p class="banner error" role="alert">{error}</p>{/if}
  {#snippet actions()}
    <button type="button" onclick={() => (open = false)}>{found ? t('action.done') : t('action.cancel')}</button>
  {/snippet}
</Dialog>

<style>
  .lead {
    margin: 0 0 var(--s3);
  }
  .banner {
    margin: 0 0 var(--s3);
  }
  .cache {
    margin: 0 0 var(--s4);
  }
  .cache p {
    margin: 0 0 var(--s2);
    overflow-wrap: anywhere;
  }
  .row {
    display: flex;
    gap: var(--s2);
    flex-wrap: wrap;
  }
  .row input {
    flex: 1 1 16rem;
    min-width: 0;
  }
</style>
