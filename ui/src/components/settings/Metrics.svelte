<script lang="ts">
  // Metrics (docs/screens.md, "Metrics"), a section of Settings: what the engine measured about its
  // own work. A calm monitor first (four figures with their recent history, where the time of a
  // token goes, the last answer's account), then the per-token records the server keeps when asked
  // to, and the engine's log for a bug report.
  import EngineLog from '../metrics/EngineLog.svelte';
  import Records from '../metrics/Records.svelte';
  import MetricsPanel from '../MetricsPanel.svelte';
  import { href } from '../../lib/route';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';
</script>

<div>
  <p class="muted lead">{t('metrics.lead')}</p>
  {#if !server.info?.model}
    <div class="empty-state card">
      <h2>{t('metrics.noModel')}</h2>
      <p>{t('metrics.noModel.help')}</p>
      <a class="button primary" href={href('models')}>{t('nav.models')}</a>
    </div>
  {:else}
    {#if !server.info.model.streaming}
      <p class="banner info">{t('metrics.noStreaming')}</p>
    {/if}
    <MetricsPanel />
  {/if}
  <Records />
  <EngineLog />
</div>

<style>
  .lead {
    margin: 0 0 var(--s4);
  }
</style>
