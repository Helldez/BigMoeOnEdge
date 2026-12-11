<script lang="ts">
  // The first run's last step: the downloaded model loads by itself, and the conversation opens once
  // it can answer. Here only what the person sees meanwhile: a failure with Try again, or a Stop
  // with Start again. Setup starts the load.
  import { t } from '../../lib/text';

  let {
    title,
    error,
    stopped,
    onretry,
    onstartAgain,
  }: { title: string; error: string; stopped: boolean; onretry: () => void; onstartAgain: () => void } = $props();
</script>

<h1 class="title">{t('setup.starting', { name: title })}</h1>
<p class="muted">{t('setup.starting.help')}</p>
{#if error}
  <p class="banner error" role="alert">{error}</p>
  <div class="actions"><button type="button" class="primary" onclick={onretry}>{t('action.retry')}</button></div>
{:else if stopped}
  <p class="banner info" role="status">{t('status.stopped.load')}</p>
  <div class="actions"><button type="button" class="primary" onclick={onstartAgain}>{t('setup.startAgain')}</button></div>
{:else}
  <span class="skeleton line"></span>
{/if}
