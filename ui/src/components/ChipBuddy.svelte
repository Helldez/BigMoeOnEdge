<script lang="ts">
  // Who answers, on an empty conversation's welcome (docs/design.md, "The mascot"): Moe in the
  // engine's mood, the model's name and a few plain words on what the engine is doing, so a person never needs a figure to know whether it is ready,
  // loading or stuck, and the promise that nothing leaves once a model can answer. The same rules as
  // the phone apps' welcome; the figures stay behind "How it ran".
  import { modelTitle } from '../lib/modelName';
  import { server } from '../stores/server.svelte';
  import { t } from '../lib/text';
  import Moe, { type Mood } from './Moe.svelte';

  let said = $derived.by((): { text: string; mood: Mood } => {
    const info = server.info;
    if (!server.connected) return { text: t('buddy.unreachable'), mood: 'sleep' };
    if (!info) return { text: t('buddy.waking'), mood: 'busy' };
    if (info.state === 'planning') return { text: t('buddy.measuring'), mood: 'busy' };
    if (info.state === 'loading') return { text: t('buddy.loading'), mood: 'busy' };
    if (info.state === 'error') return { text: t('buddy.error'), mood: 'alert' };
    if (info.state === 'empty') return { text: t('buddy.noModel'), mood: 'sleep' };
    return { text: t('buddy.hello'), mood: 'idle' };
  });
  let name = $derived(server.info?.state === 'ready' ? (server.info.model?.name ? modelTitle(server.info.model.name) : '') : '');
</script>

<div class="buddy {said.mood}" role="status" aria-live="polite">
  <Moe mood={said.mood} size={40} />
  <p class="said">
    {#if name}<strong class="name">{name}</strong>{/if}
    <span class="text">{said.text}</span>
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
