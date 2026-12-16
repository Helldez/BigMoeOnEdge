<script lang="ts">
  // The mark in a mood (docs/design.md, "The mascot"): what is going on, told by the eyes alone
  // (design/logo.json), in the mark's own inks. Never decoration: it stands where a person looks for
  // the engine's state, always beside the words that say it. A mood is worn for a moment at least,
  // so a quick one is seen, and Moe blinks between two; an error does not wait.
  import { untrack } from 'svelte';
  import { LOGO, type LogoMood } from '../lib/logo';
  import { reducedMotion } from '../lib/media';
  import Logo from './Logo.svelte';

  let { mood = 'idle', size = 28 }: { mood?: LogoMood; size?: number } = $props();

  let worn = $state(untrack(() => mood));
  let blinking = $state(false);
  let since = Date.now();
  let works = $derived((LOGO.working as readonly LogoMood[]).includes(worn));

  $effect(() => {
    const next = mood;
    if (next === untrack(() => worn)) return;
    const hold = next === 'alert' ? 0 : Math.max(0, since + LOGO.motion.holdMs - Date.now());
    let timer = setTimeout(() => {
      worn = next;
      since = Date.now();
      if (reducedMotion()) return;
      blinking = true;
      timer = setTimeout(() => (blinking = false), LOGO.motion.blinkMs);
    }, hold);
    return () => {
      clearTimeout(timer);
      blinking = false;
    };
  });
</script>

<span class="moe" class:works aria-hidden="true"><Logo {size} face={blinking ? 'blink' : worn} /></span>

<style>
  .moe {
    display: inline-block;
    flex: none;
    line-height: 0;
  }
  /* Working, the mark breathes: the one motion that says "busy". Slow and shallow, on a layer of
     its own from the start: a deep, quick fade read as flicker in the desktop app's web view. */
  .works {
    will-change: opacity;
    animation: breathe 2.4s ease-in-out infinite alternate;
  }
  @keyframes breathe {
    from {
      opacity: 1;
    }
    to {
      opacity: 0.75;
    }
  }
</style>
