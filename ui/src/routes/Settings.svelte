<script lang="ts">
  // Settings (docs/screens.md, "Settings"): the UI's own (appearance, the desktop app), the saved
  // providers, graphics backends and updates, every engine tunable a form offers, and Metrics. A link to one parameter (`#/settings/<key>`) opens the engine section on it.
  import AppSettings from '../components/settings/AppSettings.svelte';
  import Appearance from '../components/settings/Appearance.svelte';
  import Backends from '../components/settings/Backends.svelte';
  import EngineSettings from '../components/settings/EngineSettings.svelte';
  import Metrics from '../components/settings/Metrics.svelte';
  import Network from '../components/settings/Network.svelte';
  import Providers from '../components/settings/Providers.svelte';
  import Updates from '../components/settings/Updates.svelte';
  import { desktopState } from '../stores/desktop.svelte';
  import { t } from '../lib/text';
  import { router } from '../stores/router.svelte';
  import { server } from '../stores/server.svelte';
  import { onMachine } from '../lib/schema';
  import { keyHref } from '../lib/route';

  const ALL_SECTIONS = ['general', 'providers', 'system', 'engine', 'metrics'] as const;
  type Section = (typeof ALL_SECTIONS)[number];
  // Metrics is always a section, on every front-end: a switch elsewhere hid it (#465).
  const sections = ALL_SECTIONS;
  let picked = $state<Section | null>(null);
  // A named section in the address wins; any other name is a parameter, which lives under Engine.
  let fromLink = $derived<Section | null>(
    router.target ? ((sections as readonly string[]).includes(router.target) ? (router.target as Section) : 'engine') : null,
  );
  let wanted = $derived<Section>(picked ?? fromLink ?? 'general');
  let section = $derived<Section>(wanted);
  $effect(() => {
    void router.target;
    picked = null;
  });
  // A row about how this machine runs the model lives on the Machine screen: a link to one lands there.
  $effect(() => {
    const key = router.target;
    const spec = key ? server.params?.find((p) => p.key === key) : undefined;
    if (spec && onMachine(spec)) location.replace(keyHref('plan', key));
  });
</script>

<div class="page-col wide">
  <div class="page-head">
    <h1>{t('nav.settings')}</h1>
  </div>
  <!-- A side list of the sections beside the one open: on a phone it folds into a row above it. -->
  <div class="layout">
    <div class="sub" role="tablist" aria-orientation="vertical" aria-label={t('nav.settings')}>
      {#each sections as s (s)}
        <button type="button" role="tab" id="tab-{s}" aria-selected={section === s} aria-controls="panel-{s}" onclick={() => (picked = s)}>{t(`settings.section.${s}`)}</button>
      {/each}
    </div>
    <div class="panel" role="tabpanel" id="panel-{section}" aria-labelledby="tab-{section}">
      {#if section === 'general'}
        {#if desktopState.present}<Network />{/if}
        <Appearance />
        {#if desktopState.present}<AppSettings />{/if}
      {:else if section === 'providers'}
        <Providers />
      {:else if section === 'system'}
        <Backends />
        <Updates />
      {:else if section === 'engine'}
        <EngineSettings />
      {:else}
        <Metrics />
      {/if}
    </div>
  </div>
</div>

<style>
  .wide {
    max-width: 72rem;
  }
  .layout {
    display: grid;
    grid-template-columns: 12.5rem minmax(0, 1fr);
    gap: var(--s6);
    align-items: start;
  }
  .sub {
    position: sticky;
    top: var(--s4);
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .sub button {
    justify-content: flex-start;
    border: none;
    background: none;
    border-radius: var(--radius-sm);
    color: var(--muted);
    font-weight: 500;
    padding: 0 var(--s3);
  }
  .sub button:hover:not(:disabled) {
    color: var(--text);
    background: var(--hover);
  }
  .sub button[aria-selected='true'] {
    color: var(--text);
    background: var(--surface-2);
    font-weight: 600;
  }
  /* The open section's parts sit on the ground, each a heading over its rows, a gap between them. */
  .panel :global(.section) {
    margin-bottom: var(--s6);
  }
  .panel :global(.section > h2) {
    margin-bottom: var(--s1);
  }
  .panel :global(.section .setting:last-child) {
    padding-bottom: 0;
  }
  /* A narrow window: the sections become a row above the open one, wrapping so every one stays in
     sight, each a 44 px target. */
  @media (max-width: 760px) {
    .layout {
      grid-template-columns: minmax(0, 1fr);
      gap: var(--s4);
    }
    .sub {
      position: static;
      flex-direction: row;
      flex-wrap: wrap;
      gap: var(--s1);
    }
    .sub button {
      min-height: 44px;
      border-radius: var(--pill);
    }
  }
</style>
