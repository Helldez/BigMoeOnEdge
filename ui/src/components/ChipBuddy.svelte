<script lang="ts">
  // The mark on an empty conversation's welcome (docs/design.md, "The seal"): a few plain
  // words on what the engine is doing, so a person never needs a figure to know whether it is ready,
  // loading or stuck, and the promise that nothing leaves once a model can answer. The same rules as
  // the phone apps' welcome; the figures stay behind "How it ran".
  import { server } from '../stores/server.svelte';
  import Logo from './Logo.svelte';
  import { t } from '../lib/text';

  type Mood = 'idle' | 'busy' | 'alert' | 'sleep';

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
</script>

<div class="buddy {said.mood}" role="status" aria-live="polite">
  <span class="mark"><Logo size={96} /></span>
  <p class="bubble">{said.text}</p>
</div>

<style>
  .buddy {
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: var(--s3);
    min-width: 0;
  }
  /* The mark on the ground itself, its own frame enough, over a short gold hairline: the seal. */
  .mark {
    display: block;
    flex: none;
    padding-bottom: var(--s3);
    border-bottom: 1px solid var(--seal);
  }
  .bubble {
    margin: 0;
    font-size: 1rem;
    font-weight: 550;
    color: var(--muted);
    text-align: center;
    max-width: 28rem;
  }
  .alert .bubble {
    color: var(--warn);
  }
  .sleep .mark {
    filter: grayscale(0.8);
    opacity: 0.7;
  }
  @media (prefers-reduced-motion: no-preference) {
    /* Busy, the mark breathes: the one motion that says "working". */
    .busy .mark {
      animation: breathe 1.4s ease-in-out infinite alternate;
    }
    @keyframes breathe {
      from {
        opacity: 1;
      }
      to {
        opacity: 0.45;
      }
    }
  }
</style>
