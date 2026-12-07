<script lang="ts">
  // The mascot on an empty conversation's welcome (docs/design.md, "The mascot"), its face the
  // engine's mood: a few plain
  // words on what the engine is doing, so a person never needs a figure to know whether it is ready,
  // loading or stuck, and the promise that nothing leaves once a model can answer. The same rules as
  // the phone apps' welcome; the figures stay behind "How it ran".
  import { server } from '../stores/server.svelte';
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
  <img class="mark" src="/mascot/{said.mood}.svg" width="112" height="112" alt="" />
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
  /* The mascot is a sticker: its own white edge is its frame on either ground. */
  .mark {
    display: block;
    flex: none;
    width: 112px;
    height: 112px;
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
  @media (prefers-reduced-motion: no-preference) {
    /* Busy, the mascot breathes: the one motion that says "working". */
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
