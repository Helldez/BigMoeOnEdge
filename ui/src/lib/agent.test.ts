import { describe, expect, it } from 'vitest';
import { isAgentCapabilities, isPrefillEvent, prefillShare } from './agent';

describe('isAgentCapabilities', () => {
  it('takes what GET /api/agent answers', () => {
    expect(isAgentCapabilities({ tools: false, commands: false, agents: [], image_limits: { max_images: 8, max_bytes: 1 << 24 } })).toBe(true);
    expect(
      isAgentCapabilities({
        tools: true,
        commands: true,
        agents: [
          { id: 'builtin', name: 'Built-in', available: true },
          { id: 'opencode', name: 'OpenCode', available: false, missing: ['opencode'] },
        ],
        image_limits: { max_images: 0, max_bytes: 0 },
      }),
    ).toBe(true);
  });

  it('refuses a shape the composer cannot use', () => {
    expect(isAgentCapabilities({ tools: true, commands: true })).toBe(false);
    expect(isAgentCapabilities({ tools: true, commands: true, agents: [{ id: 'x' }] })).toBe(false);
    expect(isAgentCapabilities({ tools: true, commands: true, agents: [] })).toBe(false);
    expect(isAgentCapabilities(null)).toBe(false);
  });
});

describe('prefill', () => {
  it('reads a prefill event and draws its share of the prompt still to read', () => {
    const ev = { conversation: 'c', total: 1000, cached: 200, processed: 400 };
    expect(isPrefillEvent(ev)).toBe(true);
    expect(isPrefillEvent({ conversation: 'c', total: 1 })).toBe(false);
    expect(prefillShare(ev)).toBe(0.5);
    expect(prefillShare({ ...ev, processed: 900 })).toBe(1);
    // A prompt the context already held whole has nothing left to read.
    expect(prefillShare({ ...ev, cached: 1000, processed: 0 })).toBe(1);
  });
});
