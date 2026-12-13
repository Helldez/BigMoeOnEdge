<script lang="ts">
  // The engine's recent log lines, for a bug report: Copy puts them on the clipboard, Download
  // saves them as the server writes them. Read when opened, and again on Refresh.
  import { api, errorText } from '../../lib/api';
  import { copier, type CopyState } from '../../lib/clipboard';
  import { saveText } from '../../lib/save';
  import { t } from '../../lib/text';

  let open = $state(false);
  let lines = $state<string[] | null>(null);
  let error = $state('');
  let copied = $state<CopyState>('idle');
  const copy = copier((_, s) => (copied = s), { failureStays: false });

  async function read() {
    error = '';
    try {
      lines = (await api.log()).lines;
    } catch (e) {
      error = errorText(e);
    }
  }

  async function download() {
    error = '';
    try {
      saveText('bmoe-engine.log', await api.logText());
    } catch (e) {
      error = errorText(e);
    }
  }

  $effect(() => {
    if (open && lines === null) void read();
  });
</script>

<details class="log" bind:open>
  <summary>{t('log.title')}</summary>
  <p class="muted small">{t('log.help')}</p>
  <div class="actions">
    <button type="button" class="small" onclick={read}>{t('log.refresh')}</button>
    <button type="button" class="small" onclick={() => copy((lines ?? []).join('\n'))} disabled={!lines?.length}>
      {copied === 'ok' ? t('action.copied') : copied === 'failed' ? t('action.copyFailed') : t('action.copy')}
    </button>
    <button type="button" class="small" onclick={download}>{t('log.download')}</button>
  </div>
  {#if error}<p class="banner error" role="alert">{t('log.failed')} {error}</p>{/if}
  {#if lines !== null}
    {#if lines.length === 0}
      <p class="muted">{t('log.empty')}</p>
    {:else}
      <pre class="lines">{lines.join('\n')}</pre>
    {/if}
  {/if}
</details>

<style>
  .log {
    margin-top: var(--s5);
  }
  .log > summary {
    font-weight: 600;
  }
  .actions {
    display: flex;
    gap: var(--s2);
    flex-wrap: wrap;
    margin: var(--s2) 0;
  }
  .lines {
    max-height: 24rem;
    overflow: auto;
    margin: 0;
    padding: var(--s3);
    background: var(--surface-2);
    border-radius: var(--radius-sm);
    font-size: var(--fs-sm);
    white-space: pre;
  }
</style>
