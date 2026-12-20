import { describe, expect, it } from 'vitest';
import { lastLoadText } from './lastLoad';

describe('lastLoadText', () => {
  it('says why a load failed, by the model name a person reads', () => {
    expect(lastLoadText({ model: 'Example-MoE-35B-A3B-Q4_K_M.gguf', outcome: 'failed', message: 'out of memory', at: 1 })).toBe(
      'Example MoE 35B A3B did not load: out of memory',
    );
  });
  it('says the engine stopped while the model loaded', () => {
    expect(lastLoadText({ model: 'm.gguf', outcome: 'ended_engine', message: '', at: 1 })).toContain('The engine stopped while');
  });
  it('a failure with no message still says it did not load', () => {
    expect(lastLoadText({ model: 'm.gguf', outcome: 'failed', message: '', at: 1 })).toBe('m did not load.');
  });
});
