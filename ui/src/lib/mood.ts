// Which of Moe's moods (docs/design.md, "The mascot") says what is going on: the engine's state, or
// the stage of a conversation's round. The faces themselves are design/logo.json's.
import type { LogoMood } from './logo';

/** The engine's state as a mood; a model ready is `idle`, whatever it may be writing. */
export function engineMood(connected: boolean, state: string | undefined): LogoMood {
  if (!connected) return 'sleep';
  switch (state) {
    case 'ready':
      return 'idle';
    case 'loading':
      return 'load';
    case 'error':
      return 'alert';
    case 'empty':
      return 'sleep';
    default:
      return 'measure'; // connecting, or measuring the machine
  }
}

/** What is known of the open conversation's round. */
export interface Round {
  /** The model that answers is still loading. */
  loading: boolean;
  /** A tool waits for the person's yes or no. */
  asking: boolean;
  /** The message is on its way to the server. */
  sending: boolean;
  /** The prompt is being read, and for long. */
  reading: boolean;
  longRead: boolean;
  /** Words of the answer are on screen. */
  writing: boolean;
  /** The round is over, its answer just finished. */
  done: boolean;
}

/** The round's stage, as a mood and the words beside it: one order on every UI. */
export function roundStage(r: Round): { mood: LogoMood; words: string } {
  if (r.done) return { mood: 'glad', words: 'waiting.done' };
  if (r.loading) return { mood: 'load', words: 'buddy.loading' };
  if (r.asking) return { mood: 'ask', words: 'tool.state.waiting' };
  if (r.sending) return { mood: 'read', words: 'waiting.sending' };
  if (r.reading) return { mood: 'read', words: r.longRead ? 'waiting.readingLong' : 'waiting.reading' };
  return { mood: 'write', words: r.writing ? 'status.generating' : 'buddy.thinking' };
}
