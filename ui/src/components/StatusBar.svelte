<script lang="ts">
  // What the engine's state asks a person to know, over every screen: an unreachable server, a load
  // under way or one that did not open the model (with Stop while it runs, and what Stop ended once it has), a context too small for the clients the server serves, and an answer being
  // written that this screen does not show (a network client's, or one away from its conversation),
  // with Stop, the only way to end it from here. The everyday state (the model, ready, a download)
  // lives in the sidebar's model card; an answer the composer shows has its Stop there.
  import Icon from './Icon.svelte';
  import { api } from '../lib/api';
  import { visibleDesktopNotice } from '../lib/desktop';
  import { agent } from '../stores/agent.svelte';
  import { desktopState } from '../stores/desktop.svelte';
  import { router } from '../stores/router.svelte';
  import { contextAdvice, dismissContextWarning, dismissedContextWarning, warningText } from '../lib/context';
  import { lastLoadText } from '../lib/lastLoad';
  import { href } from '../lib/route';
  import { server } from '../stores/server.svelte';
  import { t } from '../lib/text';
  import { clock } from '../stores/clock.svelte';

  let info = $derived(server.info);
  let ctx = $derived(contextAdvice(info?.model, server.params));
  let dismissed = $state(dismissedContextWarning());
  let dismissedDesktopNotice = $state<string | null>(null);
  let desktopNotice = $derived(visibleDesktopNotice(desktopState.info?.notice, dismissedDesktopNotice));
  // A load's seconds, so a long one reads as progress rather than a hang: counted from what the
  // server reported and when (the store's), so leaving a screen does not restart the count. This
  // banner is the one place a load is announced; screens show only its stages.
  let loading = $derived(info?.state === 'planning' || info?.state === 'loading');
  // A measurement asked for on the Machine screen is announced here too, with or without a model,
  // so Stop is in one place for all three: it plans only, and loads nothing after.
  let measuringOnly = $derived(server.measuring && info?.state !== 'loading');
  let elapsed = $derived(server.loadBase ? Math.max(0, Math.round(server.loadBase.elapsed + (clock.now - server.loadBase.at) / 1000)) : 0);
  let unseen = $derived(!!info?.generating && !(router.route === 'chat' && (agent.running || agent.sending)));
  let stopping = $state(false);
  async function stop() {
    stopping = true;
    try {
      await api.cancel();
    } catch {
      // The engine's next state says whether it stopped; a failed request leaves the notice as it was.
    } finally {
      stopping = false;
    }
  }
  function dismissLastLoad() {
    // The next state the server publishes has it gone; a failed request leaves it to be dismissed again.
    api.dismissLastLoad().catch(() => {});
  }
  function dismiss(key: string) {
    dismissContextWarning(key);
    dismissed = key;
  }
</script>

<div class="notices" role="status" aria-live="polite">
  {#if !server.connected && server.everConnected}
    <p class="banner error"><Icon name="alert" size={16} />{t('status.unreachable.long')}</p>
  {:else if !server.connected && !info}
    <p class="banner info"><span class="skeleton spin"></span>{t('status.connecting')}</p>
  {/if}
  {#each info?.host?.backend_warnings ?? [] as warning}
    <p class="banner warn"><Icon name="alert" size={16} /><span class="grow">{warning}</span></p>
  {/each}
  {#if loading || measuringOnly}
    <p class="banner info">
      <span class="skeleton spin"></span><span class="grow"
        >{measuringOnly ? t('status.measuring.long') : info?.state === 'planning' ? t('status.planning.long') : t('status.loading.long')}</span
      >
      {#if elapsed > 0}<span class="figure">{t('status.elapsed', { s: elapsed })}</span>{/if}
      <button type="button" class="button small" disabled={server.stopping} onclick={() => server.stopLoad()}>
        {server.stopping ? t('status.stopping') : t('status.stop')}
      </button>
    </p>
  {:else if info?.last_load}
    <!-- What came of the last load that did not open the model, kept by the server until a load or a
         dismissal: a failure, or the engine stopping while it loaded, which the next start says. -->
    <p class="banner error">
      <Icon name="alert" size={16} /><span class="grow">{lastLoadText(info.last_load)}</span>
      <a class="button small" href={href('models')}>{t('status.error.next')}</a>
      <button type="button" class="ghost icon small" aria-label={t('action.dismiss')} title={t('action.dismiss')} onclick={dismissLastLoad}>
        <Icon name="close" size={16} />
      </button>
    </p>
  {:else if info?.state === 'error'}
    <!-- An older server, which keeps no record of the last load. -->
    <p class="banner error">
      <Icon name="alert" size={16} /><span>{t('status.error.long')}{info.error ? `: ${info.error}` : ''}</span>
      <a class="button small" href={href('models')}>{t('status.error.next')}</a>
    </p>
  {:else if server.stopped}
    <p class="banner info">
      <Icon name="info" size={16} /><span class="grow">{server.stopped === 'measure' ? t('status.stopped.measure') : t('status.stopped.load')}</span>
      <button type="button" class="ghost icon small" aria-label={t('action.dismiss')} title={t('action.dismiss')} onclick={() => server.dismissStopped()}>
        <Icon name="close" size={16} />
      </button>
    </p>
  {/if}
  {#if unseen}
    <p class="banner info">
      <span class="skeleton spin"></span><span class="grow">{t('status.generating')}</span>
      <button type="button" class="button small" disabled={stopping} onclick={stop}>{t('composer.stop')}</button>
    </p>
  {/if}
  {#if desktopNotice}
    <p class="banner warn">
      <Icon name="info" size={16} />
      <span class="grow">{desktopNotice}</span>
      <button type="button" class="ghost icon small" aria-label={t('action.dismiss')} title={t('action.dismiss')} onclick={() => (dismissedDesktopNotice = desktopNotice)}>
        <Icon name="close" size={16} />
      </button>
    </p>
  {/if}
  {#if ctx?.warn && ctx.dismissKey !== dismissed}
    <p class="banner warn ctx">
      <Icon name="info" size={16} />
      <span class="grow">{warningText(ctx)}</span>
      <a class="button small" href={ctx.href}>{t('context.raise', { label: ctx.label })}</a>
      <button type="button" class="ghost icon small" aria-label={t('context.dismiss')} title={t('action.dismiss')} onclick={() => ctx && dismiss(ctx.dismissKey)}>
        <Icon name="close" size={16} />
      </button>
    </p>
  {/if}
</div>

<style>
  .notices .banner {
    margin: var(--s3) var(--s4) 0;
    font-size: var(--fs-md);
    padding: var(--s2) var(--s3);
  }
  .grow {
    flex: 1;
    min-width: 12rem;
  }
  .spin {
    width: 1rem;
    height: 1rem;
    min-height: 1rem;
    border-radius: 50%;
  }
</style>
