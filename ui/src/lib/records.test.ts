import { describe, expect, it } from 'vitest';
import { column, columnHelp, columnLabel, correlationKey, normalized, parseRecord, pearson, plottable, range, seriesPath, speeds } from './records';

// A record as the server writes it: the preamble, the config line, the header, a row per token
// (the temperature unknown on one row), and a summary per answer.
const CSV = `# bmoe_metrics v=server engine=0.56.0 model=Qwen3-30B-A3B-Q4_K_M.gguf arch=qwen3moe n_ctx=4096 n_expert_used=8 streaming=1 compute_threads=6 busy_threads=8
# cache_mb=2048 dense=anon
step,steps,wall_ms,io_ms,compute_ms,mgmt_ms,stall_ms,flash_wait_ms,read_mib,cache_hit_pct,cache_budget_mib,rss_mib,mem_available_mib,majflt,cpu_ms,dense_resident_frac,mtp_batch,cpu_temp_c,turn
1,3,100,40,50,5,0,40,12.5,-1,2048,3000,5000,2,400,-1,1,51.5,0
2,3,80,30,45,5,0,30,10.0,60,2048,3010,4990,0,380,0.98,1,,0
3,3,60,20,35,5,0,20,8.0,70,2048,3020,4980,1,300,0.97,1,52.0,0
# summary turn=0 tokens=3 tok/s=12.5 prefill_s=0.8 n_prompt=20 n_past=23 cache_hit_pct=65 read_mib=30.5 majflt_tok=1 cpu_s_tok=0.36
1,2,70,25,40,5,0,25,9.0,72,2048,3030,4970,0,350,0.97,1,53.0,1
# summary turn=1 tokens=1 tok/s=14.3 prefill_s=0.2 n_prompt=5 n_past=30 cache_hit_pct=72 read_mib=9 majflt_tok=0 cpu_s_tok=0.35 cancelled=1
`;

describe('records', () => {
  const r = parseRecord(CSV);

  it('reads the preamble, the config and the summaries by name', () => {
    expect(r.info.model).toBe('Qwen3-30B-A3B-Q4_K_M.gguf');
    expect(r.info.v).toBe('server');
    expect(r.info.streaming).toBe('1');
    expect(r.info.cache_mb).toBe('2048');
    expect(r.summaries).toHaveLength(2);
    expect(r.summaries[0]['tok/s']).toBe('12.5');
    expect(r.summaries[1].cancelled).toBe('1');
  });

  it('reads the rows under the header, every answer in one series', () => {
    expect(r.header).toHaveLength(19);
    expect(r.rows).toHaveLength(4);
    expect(column(r, 'wall_ms')).toEqual([100, 80, 60, 70]);
    expect(column(r, 'turn')).toEqual([0, 0, 0, 1]);
    expect(column(r, 'no_such')).toBeUndefined();
  });

  it('treats an empty cell and a not-sampled -1 as missing, not as a value', () => {
    expect(column(r, 'cpu_temp_c')).toEqual([51.5, null, 52, 53]);
    expect(column(r, 'cache_hit_pct')).toEqual([null, 60, 70, 72]);
    expect(column(r, 'dense_resident_frac')?.[0]).toBeNull();
  });

  it('charts the measurements, not the axes', () => {
    const p = plottable(r);
    expect(p).toContain('wall_ms');
    expect(p).toContain('cpu_temp_c');
    expect(p).not.toContain('step');
    expect(p).not.toContain('turn');
    expect(plottable(parseRecord('step,wall_ms,cpu_temp_c\n1,10,\n'))).toEqual(['wall_ms']);
  });

  it('opens a record with no preamble', () => {
    const bare = parseRecord('step,wall_ms\n1,10\n2,20\n');
    expect(bare.info).toEqual({});
    expect(column(bare, 'wall_ms')).toEqual([10, 20]);
  });

  it('names a column in words, and an unknown one by its own name', () => {
    expect(columnLabel('wall_ms')).toBe('Token time');
    expect(columnHelp('wall_ms')).not.toBe('');
    expect(columnLabel('new_column')).toBe('new_column');
    expect(columnHelp('new_column')).toBe('');
    expect(speeds(r)).toBe('12.5 → 14.3 tok/s');
  });

  it('correlates over the rows both columns have', () => {
    expect(pearson([1, 2, 3, 4], [2, 4, 6, 8])).toBeCloseTo(1);
    expect(pearson([1, 2, 3, 4], [8, 6, 4, 2])).toBeCloseTo(-1);
    expect(pearson([1, null, 3], [1, 2, 3])).toBeNull();
    expect(pearson([1, 1, 1], [1, 2, 3])).toBeNull();
    expect(correlationKey(0.9)).toBe('metrics.records.r.together');
    expect(correlationKey(-0.5)).toBe('metrics.records.r.looseOpposite');
    expect(correlationKey(0.1)).toBe('metrics.records.r.none');
  });

  it('ranges, squashes and draws a series, breaking the line at a gap', () => {
    expect(range([null, 2, 4])).toEqual({ min: 2, mean: 3, max: 4 });
    expect(range([null])).toBeNull();
    expect(normalized([2, null, 4])).toEqual([0, null, 1]);
    expect(seriesPath([0, 10, null, 10], 4, 0, 10, 30, 10)).toBe('M0,10L10,0M30,0');
  });
});
