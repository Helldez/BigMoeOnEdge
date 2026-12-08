<script lang="ts">
  // Where the answer will be, before its first word (docs/screens.md, "Conversation"): the logo
  // breathing, a few words on the stage, and while the prompt is read a thin bar that fills with
  // the engine's own count (`prefill` events). No figure: a long prompt on a slow device is minutes
  // of reading, and what a person needs is to see it move, not a percentage.
  import { prefillShare } from '../../lib/agent';
  import Logo from '../Logo.svelte';
  import { agent } from '../../stores/agent.svelte';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  // Past this many seconds of reading, the words say a long message takes a while: what moves is
  // then the bar, and the words own up to the wait.
  const LONG_READ_S = 10;
  // A prompt this short is read in a blink: a bar that flashes full says nothing.
  const BAR_MIN_TOKENS = 256;

  let p = $derived(agent.prefill);
  let share = $derived(p ? prefillShare(p) : 0);
  let reading = $derived(p !== null && share < 1);
  let bar = $derived(p !== null && p.total - p.cached >= BAR_MIN_TOKENS);

  let since = $state(Date.now());
  let now = $state(Date.now());
  $effect(() => {
    if (!reading) return;
    since = Date.now();
    now = since;
    const id = setInterval(() => (now = Date.now()), 1000);
    return () => clearInterval(id);
  });

  let words = $derived.by(() => {
    // One order on every UI: a model still loading, the message on its way, the prompt read, then
    // the wait for the first word.
    const state = server.info?.state;
    if (agent.route === 'local' && (state === 'loading' || state === 'planning')) return t('buddy.loading');
    if (agent.sending) return t('waiting.sending');
    if (reading) return (now - since) / 1000 > LONG_READ_S ? t('waiting.readingLong') : t('waiting.reading');
    return t('buddy.thinking');
  });
</script>

<div class="waiting" role="status" aria-live="polite">
  <span class="mark"><Logo size={28} /></span>
  <div class="body">
    <p>{words}</p>
    {#if bar}
      <span class="bar" aria-hidden="true"><span class="fill" style:transform="scaleX({share})"></span></span>
    {/if}
  </div>
</div>

<style>
  .waiting {
    display: flex;
    align-items: center;
    gap: var(--s3);
    padding: var(--s2) 0;
  }
  .mark {
    flex: none;
  }
  .body {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    min-width: 0;
    flex: 1;
    max-width: 16rem;
  }
  p {
    margin: 0;
    font-size: 0.875rem;
    font-weight: 550;
    color: var(--muted);
  }
  .bar {
    display: block;
    height: 3px;
    border-radius: 2px;
    background: var(--line);
    overflow: hidden;
  }
  .fill {
    display: block;
    height: 100%;
    background: var(--series-3);
    transform-origin: left;
    transition: transform 0.6s ease-out;
  }
  @media (prefers-reduced-motion: no-preference) {
    .mark {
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
