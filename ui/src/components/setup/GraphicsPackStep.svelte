<script lang="ts">
  // The graphics pack on the first run's path: what it is, what it needs, what happens next; or the
  // processor instead. Setup owns the install (its state is the step's): this only draws it.
  import Icon from '../Icon.svelte';
  import ProgressBar from '../ProgressBar.svelte';
  import type { BackendPack } from '../../lib/agent';
  import { isDesktop } from '../../lib/desktop';
  import { formatBytes } from '../../lib/format';
  import type { Progress } from '../../lib/progressEvent';
  import { t } from '../../lib/text';

  let {
    pack,
    installing,
    progress,
    error,
    oninstall,
    onskip,
  }: { pack: BackendPack; installing: boolean; progress: Progress | null; error: string; oninstall: () => void; onskip: () => void } = $props();
</script>

<div class="gfx">
  <h2>{t('setup.graphics.title')}</h2>
  <p>{t('setup.graphics.lead', { name: pack.title })}</p>
  <p class="muted small">{isDesktop() ? t('setup.graphics.after.app') : t('setup.graphics.after.browser')}</p>
  {#if installing}
    {#if progress && progress.total > 0}
      <ProgressBar received={progress.received} total={progress.total} label={t('backends.installing', { name: pack.title })} />
    {:else}
      <p class="muted" role="status">{t('backends.installing', { name: pack.title })}</p>
    {/if}
  {:else}
    <div class="actions">
      <button type="button" class="primary" onclick={oninstall}>
        <Icon name="download" size={16} />{pack.size ? t('setup.graphics.install.size', { name: pack.title, size: formatBytes(pack.size) }) : t('setup.graphics.install', { name: pack.title })}
      </button>
      <button type="button" onclick={onskip}>{t('setup.graphics.skip')}</button>
    </div>
  {/if}
  {#if error}<p class="banner error" role="alert">{t('backends.installFailed')} {error}</p>{/if}
</div>

<style>
  .gfx {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    padding: var(--s4) var(--s5);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    max-width: 44rem;
  }
  .gfx h2 {
    margin: 0;
    font-size: var(--fs-xl);
  }
  .gfx p {
    margin: 0;
  }
</style>
