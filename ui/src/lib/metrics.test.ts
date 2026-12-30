import { describe, expect, it } from 'vitest';
import { applyTokenMetrics, batchSize, ema, emptyLiveMetrics, mibPerSec, pushSample, sparklinePoints, tokPerSec, wallShare } from './metrics';
import parity from './parity.json';
import type { TokenEvent } from './types';

function makeToken(overrides: Partial<TokenEvent>): TokenEvent {
  return {
    step: 1,
    steps: 100,
    wall_ms: 100,
    io_ms: 10,
    compute_ms: 70,
    mgmt_ms: 5,
    stall_ms: 15,
    flash_wait_ms: 15,
    read_mib: 20,
    cache_hit_pct: 75,
    cache_budget_mib: 4096,
    rss_mib: 8192,
    mem_available_mib: 4096,
    majflt: 0,
    cpu_ms: 200,
    dense_resident_frac: 1,
    mtp_batch: 1,
    ...overrides,
  };
}

describe('rates', () => {
  it('tok/s matches shared parity cases', () => {
    expect(parity.token_rate.length).toBeGreaterThan(0);
    for (const c of parity.token_rate) {
      expect(tokPerSec(c.wall_ms, c.mtp_batch)).toBeCloseTo(c.tok_s, 6);
    }
    expect(batchSize(undefined)).toBe(1);
    expect(batchSize(0)).toBe(1);
    expect(batchSize(-2)).toBe(1);
    expect(batchSize(3)).toBe(3);
  });

  it('MiB/s scales read_mib by the token wall time', () => {
    expect(mibPerSec(50, 250)).toBe(200);
    expect(mibPerSec(10, 0)).toBe(0);
  });

  it('a share of the wall is clamped to [0, 1]', () => {
    expect(wallShare(50, 200)).toBe(0.25);
    expect(wallShare(300, 200)).toBe(1);
    expect(wallShare(5, 0)).toBe(0);
  });
});

describe('ema', () => {
  it('starts at the first sample', () => {
    expect(ema(null, 10)).toBe(10);
  });

  it('moves a fraction alpha toward the sample', () => {
    expect(ema(10, 20, 0.5)).toBe(15);
    expect(ema(10, 20, 0.2)).toBeCloseTo(12);
  });

  it('converges on a steady input', () => {
    let v: number | null = null;
    for (let i = 0; i < 200; i++) v = ema(v, i === 0 ? 0 : 4);
    expect(v).toBeCloseTo(4, 5);
  });
});

describe('pushSample', () => {
  it('keeps at most max samples, dropping the oldest', () => {
    let h: number[] = [];
    for (let i = 1; i <= 5; i++) h = pushSample(h, i, 3);
    expect(h).toEqual([3, 4, 5]);
  });

  it('does not mutate its input', () => {
    const h = [1, 2];
    pushSample(h, 3, 10);
    expect(h).toEqual([1, 2]);
  });
});

describe('sparklinePoints', () => {
  it('maps the maximum to the top and zero to the bottom', () => {
    expect(sparklinePoints([0, 10], 100, 20)).toBe('0,20 100,0');
  });

  it('handles empty and single-sample series', () => {
    expect(sparklinePoints([], 100, 20)).toBe('');
    expect(sparklinePoints([5], 100, 20)).toBe('100,0');
  });
});

describe('applyTokenMetrics', () => {
  it('counts mtp_batch and skips zero-wall carry-along rows for EMAs and sparklines', () => {
    let m = emptyLiveMetrics();
    const passWall = 1000 * 3 / 33.6;
    for (let p = 0; p < 10; p++) {
      const base = p * 3;
      m = applyTokenMetrics(m, makeToken({ step: base + 1, wall_ms: passWall, read_mib: 60, flash_wait_ms: passWall * 0.25, compute_ms: passWall * 0.7, mtp_batch: 3, cache_hit_pct: 70 }), 120);
      m = applyTokenMetrics(m, makeToken({ step: base + 2, wall_ms: 0, read_mib: 0, flash_wait_ms: 0, compute_ms: 0, mtp_batch: 3, cache_hit_pct: 72 }), 120);
      m = applyTokenMetrics(m, makeToken({ step: base + 3, wall_ms: 0, read_mib: 0, flash_wait_ms: 0, compute_ms: 0, mtp_batch: 3, cache_hit_pct: 74 }), 120);
    }
    expect(m.tokS).toBeCloseTo(33.6, 5);
    expect(m.readMibS).toBeCloseTo((60 * 1000) / passWall, 5);
    expect(m.flashWait).toBeCloseTo(0.25, 5);
    expect(m.computeBusy).toBeCloseTo(0.7, 5);
    expect(m.tokHistory).toHaveLength(10);
    expect(m.readHistory).toHaveLength(10);
    expect(m.tokHistory.every((v) => v > 33)).toBe(true);
    expect(m.last?.step).toBe(30);
    expect(m.last?.cache_hit_pct).toBe(74);
  });

  it('uses ratio of EMAs so variable batch sizes converge to aggregate tokens/second', () => {
    let m = emptyLiveMetrics();
    // Alternating passes: 1 token in 50 ms, then 4 tokens in 100 ms.
    // Aggregate rate = (1 + 4) / (0.05 + 0.1) = 33.333... tok/s.
    for (let i = 0; i < 200; i++) {
      m = applyTokenMetrics(m, makeToken({ step: i * 5 + 1, wall_ms: 50, mtp_batch: 1 }), 120);
      m = applyTokenMetrics(m, makeToken({ step: i * 5 + 2, wall_ms: 100, mtp_batch: 4 }), 120);
      for (let c = 3; c <= 5; c++) {
        m = applyTokenMetrics(m, makeToken({ step: i * 5 + c, wall_ms: 0, mtp_batch: 4 }), 120);
      }
    }
    // Check steady-state ratio across a full alternating cycle stays centered around 33.3 tok/s
    // (fixed point: after 1-tok/50ms -> 840/26 ~= 32.31; after 4-tok/100ms -> 960/28 ~= 34.29).
    const afterFour = m.tokS!;
    m = applyTokenMetrics(m, makeToken({ step: 1001, wall_ms: 50, mtp_batch: 1 }), 120);
    const afterOne = m.tokS!;
    expect(afterFour).toBeCloseTo(960 / 28, 4);
    expect(afterOne).toBeCloseTo(840 / 26, 4);
    // Exact convergence when batch varies proportionally to wall time (constant 40 tok/s).
    let flat = emptyLiveMetrics();
    for (let i = 0; i < 50; i++) {
      flat = applyTokenMetrics(flat, makeToken({ step: i * 5 + 1, wall_ms: 25, mtp_batch: 1 }), 120);
      flat = applyTokenMetrics(flat, makeToken({ step: i * 5 + 2, wall_ms: 100, mtp_batch: 4 }), 120);
      flat = applyTokenMetrics(flat, makeToken({ step: i * 5 + 3, wall_ms: 0, mtp_batch: 4 }), 120);
    }
    expect(flat.tokS).toBeCloseTo(40, 6);
  });

  it('treats missing or zero mtp_batch as 1 token per timed pass', () => {
    let m = emptyLiveMetrics();
    m = applyTokenMetrics(m, makeToken({ wall_ms: 100, mtp_batch: 0 }), 120);
    expect(m.tokS).toBeCloseTo(10, 6);
    expect(m.tokHistory).toEqual([10]);
  });
});
