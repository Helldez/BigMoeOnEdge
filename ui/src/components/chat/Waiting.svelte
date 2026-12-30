<script lang="ts">
  // Moe at the conversation's end while a round goes on (docs/screens.md, "Conversation"): its mood
  // and a few words say the stage, and while the prompt is read a thin bar fills with the engine's
  // own count (`prefill` events); once the answer is done, glad for a moment, then gone with its
  // place kept, so the answer being read does not jump. No figure: a long prompt on a slow device
  // is minutes of reading, and what a person needs is to see it move, not a percentage.
  import { prefillShare } from '../../lib/agent';
  import { roundStage } from '../../lib/mood';
  import Moe from '../Moe.svelte';
  import { agent } from '../../stores/agent.svelte';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';
  import { clock } from '../../stores/clock.svelte';

  /** `done`: the round is over, its answer just finished; `gone`: and said long enough. */
  let { done = false, gone = false }: { done?: boolean; gone?: boolean } = $props();

  // Past this many seconds of reading, the words say a long message takes a while: what moves is
  // then the bar, and the words own up to the wait.
  const LONG_READ_S = 10;
  // A prompt this short is read in a blink: a bar that flashes full says nothing.
  const BAR_MIN_TOKENS = 256;

  let p = $derived(agent.prefill);
  let share = $derived(p ? prefillShare(p) : 0);
  let reading = $derived(p !== null && share < 1);
  let bar = $derived(p !== null && p.total - p.cached >= BAR_MIN_TOKENS);

  // When this read began; the shared clock says how long it has run.
  let since = $state(Date.now());
  $effect.pre(() => {
    if (reading) since = Date.now();
  });

  let stage = $derived.by(() => {
    const state = server.info?.state;
    const last = agent.items[agent.items.length - 1];
    return roundStage({
      loading: agent.route === 'local' && (state === 'loading' || state === 'planning'),
      asking: agent.current?.state === 'waiting',
      sending: agent.sending,
      reading,
      longRead: reading && (clock.now - since) / 1000 > LONG_READ_S,
      writing: last?.kind === 'assistant' && !!last.text,
      done,
    });
  });
</script>

<div class="waiting" class:gone role="status" aria-live="polite">
  <Moe mood={stage.mood} size={28} />
  <div class="body">
    <p class="on-mat">{t(stage.words)}</p>
    {#if bar && !done}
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
  .gone {
    visibility: hidden;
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
    align-self: flex-start;
    margin: 0;
    font-size: var(--fs-md);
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
</style>
