<script lang="ts" module>
  export type Mood = 'idle' | 'busy' | 'alert' | 'sleep';
</script>

<script lang="ts">
  // The mark in the engine's mood (docs/design.md, "The mascot"): ready, working, in trouble or
  // asleep, told by the eyes alone (design/logo.json's moods), in the mark's own inks. Never
  // decoration: it stands where a person looks for the engine's state, always beside the words
  // that say it.
  import Logo from './Logo.svelte';

  let { mood = 'idle', size = 28 }: { mood?: Mood; size?: number } = $props();
</script>

<span class="moe {mood}" aria-hidden="true"><Logo {size} {mood} /></span>

<style>
  .moe {
    display: inline-block;
    flex: none;
    line-height: 0;
  }
  /* Working, the mark breathes: the one motion that says "busy". Slow and shallow, on a layer of
     its own from the start: a deep, quick fade read as flicker in the desktop app's web view. */
  .busy {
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
  @media (prefers-reduced-motion: reduce) {
    .busy {
      animation: none;
    }
  }
</style>
