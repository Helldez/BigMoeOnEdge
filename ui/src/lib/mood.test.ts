import { describe, expect, it } from 'vitest';
import { LOGO } from './logo';
import { engineMood, roundStage, type Round } from './mood';
import { t } from './text';

describe('engineMood', () => {
  it('gives each state of the engine its face', () => {
    expect(engineMood(false, 'ready')).toBe('sleep');
    expect(engineMood(true, undefined)).toBe('measure');
    expect(engineMood(true, 'planning')).toBe('measure');
    expect(engineMood(true, 'loading')).toBe('load');
    expect(engineMood(true, 'error')).toBe('alert');
    expect(engineMood(true, 'empty')).toBe('sleep');
    expect(engineMood(true, 'ready')).toBe('idle');
  });
});

describe('roundStage', () => {
  const round: Round = { loading: false, asking: false, sending: false, reading: false, longRead: false, writing: false, done: false };
  const mood = (r: Partial<Round>) => roundStage({ ...round, ...r }).mood;
  it('follows the round from the message sent to the answer done', () => {
    expect(mood({ sending: true })).toBe('read');
    expect(mood({ reading: true })).toBe('read');
    expect(mood({})).toBe('write');
    expect(mood({ writing: true })).toBe('write');
    expect(mood({ writing: true, done: true })).toBe('glad');
  });
  it('says a load or an approval before the stage under it', () => {
    expect(mood({ loading: true, sending: true })).toBe('load');
    expect(mood({ asking: true, writing: true })).toBe('ask');
  });
  it('has words for every stage', () => {
    for (const r of [{}, { done: true }, { loading: true }, { asking: true }, { sending: true }, { reading: true }, { reading: true, longRead: true }, { writing: true }]) {
      const { words } = roundStage({ ...round, ...r });
      expect(t(words)).not.toBe(words);
    }
  });
});

describe('the faces', () => {
  it('are all different, so a change of mood is a change on screen', () => {
    const faces = Object.values(LOGO.faces);
    expect(new Set(faces).size).toBe(faces.length);
  });
});
