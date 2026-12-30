<script lang="ts">
  // Who answers, on an empty conversation's welcome (docs/design.md, "The mascot"): Moe in the
  // engine's mood, the model's name and a few plain words on what the engine is doing, so a person never needs a figure to know whether it is ready,
  // loading or stuck, and the promise that nothing leaves once a model can answer. The same rules as
  // the phone apps' welcome; the figures stay behind "How it ran".
  import { modelTitle } from '../lib/modelName';
  import { server } from '../stores/server.svelte';
  import { t } from '../lib/text';
  import { engineMood } from '../lib/mood';
  import Moe from './Moe.svelte';

  let mood = $derived(engineMood(server.connected, server.info?.state));
  let text = $derived.by(() => {
    const info = server.info;
    if (!server.connected) return t('buddy.unreachable');
    if (!info) return t('buddy.waking');
    if (info.state === 'planning') return t('buddy.measuring');
    if (info.state === 'loading') return t('buddy.loading');
    if (info.state === 'error') return t('buddy.error');
    if (info.state === 'empty') return t('buddy.noModel');
    return t('buddy.hello');
  });
  let name = $derived(server.info?.state === 'ready' ? (server.info.model?.name ? modelTitle(server.info.model.name) : '') : '');
</script>

<div class="buddy {mood}" role="status" aria-live="polite">
  <Moe {mood} size={40} />
  <p class="said">
    {#if name}<strong class="name">{name}</strong>{/if}
    <span class="text">{text}</span>
  </p>
</div>

<style>
  .buddy {
    display: flex;
    align-items: center;
    gap: var(--s3);
    min-width: 0;
  }
  .said {
    display: flex;
    flex-direction: column;
    margin: 0;
    min-width: 0;
  }
  .name {
    font-weight: 600;
    overflow-wrap: anywhere;
  }
  .text {
    color: var(--muted);
    font-size: var(--fs-body);
  }
  .alert .text {
    color: var(--warn);
  }
</style>
