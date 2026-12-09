// A model as a person names it, from the file it was loaded from: no `.gguf`, no quantisation tag,
// no shard suffix, the dashes and underscores read as spaces. "Qwen3-30B-A3B-Q4_K_M.gguf" is
// "Qwen3 30B A3B". The file name stays where a person picks among files (Models); everywhere a
// model is only named (the welcome, the sidebar card, the composer) this is the name.

// A quantisation tag as llama.cpp and the hubs write them: Q4_K_M, UD-Q4_K_XL, IQ2_XXS, Q8_0, F16,
// BF16, MXFP4, NVFP4, Q2_0, TQ1_0, each optionally behind a "UD-" or "i1-".
const QUANT = /[-_.](?:UD-|i1-)?(?:I?Q\d+(?:_[A-Z0-9]+)*|TQ\d_\d|F16|F32|BF16|MXFP\d|NVFP\d)$/i;
const SHARD = /-\d{5}-of-\d{5}$/i;

export function modelTitle(file: string): string {
  let s = file.replace(/^.*[\\/]/, '').replace(/\.gguf$/i, '').replace(SHARD, '');
  for (let i = 0; i < 2 && QUANT.test(s); i++) s = s.replace(QUANT, '');
  const out = s.replace(/[-_]+/g, ' ').trim();
  return out || file;
}
