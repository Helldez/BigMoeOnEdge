<!--
  Where models are kept: the folder downloads land in, and other folders whose models are listed and
  loaded in place. The server decides what it takes (docs/server-api.md, "Models"): an absolute path,
  a models folder it can write to, scan folders that exist; it refuses a change from another machine
  and while a download runs, and says why. Folders the server was started with stay as they are.
  In the desktop app a folder is picked with the system's dialog; in a browser it is typed.
-->
<script lang="ts">
  import { api, errorText } from '../../lib/api';
  import { desktop, isDesktop } from '../../lib/desktop';
  import type { ModelsResponse } from '../../lib/types';
  import { t } from '../../lib/text';

  // `onAdd`: adding a folder of models is the page's dialog (AddFolder), said in one place.
  let { data, onChanged, onAdd }: { data: ModelsResponse; onChanged: (next: ModelsResponse) => void; onAdd: () => void } = $props();

  let folders = $derived(data.folders);
  // In a browser the new models folder is typed: true while that form is open.
  let typing = $state(false);
  let typed = $state('');
  let busy = $state(false);
  let error = $state('');

  async function save(change: { models_dir?: string; scan_dirs?: string[] }) {
    busy = true;
    error = '';
    try {
      onChanged(await api.setModelFolders(change));
      typing = false;
      typed = '';
    } catch (e) {
      error = errorText(e);
    } finally {
      busy = false;
    }
  }

  async function chooseModelsDir() {
    if (!isDesktop()) {
      typing = true;
      typed = '';
      return;
    }
    const path = await desktop.pickFolder();
    if (path) await save({ models_dir: path });
  }

  function removeScan(path: string) {
    return save({ scan_dirs: (folders?.chosen_scan_dirs ?? []).filter((d) => d !== path) });
  }

  function submitTyped(e: SubmitEvent) {
    e.preventDefault();
    if (typing && typed.trim()) save({ models_dir: typed.trim() });
  }
</script>

<div class="folders">
  <p class="muted">
    {t('folders.land')} <code>{data.models_dir}</code>{t('folders.land.after')}
  </p>
  {#if folders && !folders.models_dir_at_launch}
    <div class="actions">
      <button type="button" disabled={busy} onclick={chooseModelsDir}>{t('folders.change')}</button>
      {#if folders.chosen_models_dir}
        <button type="button" disabled={busy} onclick={() => save({ models_dir: '' })}>{t('folders.default')}</button>
      {/if}
    </div>
    <p class="muted hint">
      {t('folders.moveHint')}
    </p>
  {:else if folders}
    <p class="muted hint">{t('folders.atLaunch')} (<code>{t('folders.atLaunch.flag')}</code>).</p>
  {/if}

  {#if folders}
    <h4>{t('folders.other')}</h4>
    <p class="muted hint">{t('folders.other.help')}</p>
    <ul class="list">
      {#each folders.launch_scan_dirs as d (d)}
        <li><code>{d}</code> <span class="muted">{t('folders.scanAtLaunch')}</span></li>
      {/each}
      {#each folders.chosen_scan_dirs as d (d)}
        <li>
          <code>{d}</code>
          <button type="button" class="link" disabled={busy} onclick={() => removeScan(d)} aria-label={t('folders.stopListing', { dir: d })}>{t('action.remove')}</button>
        </li>
      {/each}
    </ul>
    <button type="button" disabled={busy} onclick={onAdd}>{t('folders.add')}</button>

    {#if typing}
      <form class="row" onsubmit={submitTyped}>
        <!-- svelte-ignore a11y_autofocus -->
        <input
          autofocus
          bind:value={typed}
          placeholder={t('folders.path.models')}
          aria-label={t('folders.path.models')}
          autocomplete="off"
        />
        <button type="submit" class="primary" disabled={!typed.trim() || busy}>{t('folders.use')}</button>
        <button type="button" onclick={() => (typing = false)}>{t('action.cancel')}</button>
      </form>
    {/if}
  {:else if data.scan_dirs?.length}
    <p class="muted">
      {t('folders.alsoListed')} {#each data.scan_dirs as d, i (d)}{i ? ', ' : ''}<code>{d}</code>{/each}.
    </p>
  {/if}
  {#if error}<p class="banner error" role="alert">{error}</p>{/if}
</div>

<style>
  .folders {
    display: flex;
    flex-direction: column;
    gap: 0.5rem;
    align-items: flex-start;
  }
  .folders p {
    margin: 0;
    /* A path is one long word, and a paragraph here is as wide as its longest. */
    overflow-wrap: anywhere;
  }
  .actions,
  .row {
    display: flex;
    gap: 0.5rem;
    flex-wrap: wrap;
    align-items: center;
  }
  .row {
    align-self: stretch;
  }
  .row input {
    flex: 1 1 16rem;
    min-width: 0;
  }
  .hint {
    font-size: var(--fs-md);
  }
  h4 {
    margin: 0.5rem 0 0;
  }
  .list {
    list-style: none;
    padding: 0;
    margin: 0;
    display: flex;
    flex-direction: column;
    gap: 0.25rem;
  }
  .list li {
    display: flex;
    gap: 0.5rem;
    flex-wrap: wrap;
    align-items: baseline;
    overflow-wrap: anywhere;
  }
</style>
