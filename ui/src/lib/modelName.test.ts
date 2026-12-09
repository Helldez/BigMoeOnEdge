import { describe, expect, it } from 'vitest';
import { modelTitle } from './modelName';

describe('modelTitle', () => {
  it('drops the extension and the quantisation tag', () => {
    expect(modelTitle('Qwen3-30B-A3B-Q4_K_M.gguf')).toBe('Qwen3 30B A3B');
    expect(modelTitle('Example-MoE-30B-UD-Q4_K_XL.gguf')).toBe('Example MoE 30B');
    expect(modelTitle('gpt-oss-120b-MXFP4.gguf')).toBe('gpt oss 120b');
    expect(modelTitle('Model-IQ2_XXS')).toBe('Model');
    expect(modelTitle('Model-BF16-00001-of-00003.gguf')).toBe('Model');
  });
  it('keeps a name with no tag, and never returns nothing', () => {
    expect(modelTitle('/models/OLMoE-1B-7B.gguf')).toBe('OLMoE 1B 7B');
    expect(modelTitle('Q4_K_M')).not.toBe('');
  });
});
