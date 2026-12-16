#!/usr/bin/env python3
"""Generate a random LoRA adapter for a gguf model, for the gates (tests/lora_session_test.cpp).

The deltas are noise: what the gate asks is that an adapter changes the answer, and changes it the
same way whether the experts are streamed or held. They are put on the attention's output, on every
routed expert tensor the model has and on the projection that carries a latent expert's answer back,
read off the model's own tensor list, so one script serves every architecture the fixtures have.

    python scripts/make-tiny-lora.py --model tiny-moe.gguf --out tiny-lora.gguf
"""
import argparse

import numpy as np

try:
    import gguf
except ImportError:
    raise SystemExit("missing dependency: pip install gguf numpy")

RANK = 4
SUFFIXES = ("attn_output.weight", "_exps.weight", "ffn_latent_up.weight")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--model", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    model = gguf.GGUFReader(args.model)
    arch = model.fields["general.architecture"].contents()
    w = gguf.GGUFWriter(args.out, arch)
    w.add_type("adapter")
    w.add_string("adapter.type", "lora")
    w.add_float32("adapter.lora.alpha", float(RANK))

    # A prediction head's blocks come after the model's own, and a plain load leaves them out.
    def count(key):
        field = model.fields.get(f"{arch}.{key}")
        return int(field.contents()) if field else 0

    blocks = count("block_count") - count("nextn_predict_layers")

    rng = np.random.default_rng(7)
    pairs = 0
    for t in model.tensors:
        if not t.name.endswith(SUFFIXES) or int(t.name.split(".")[1]) >= blocks:
            continue
        n_in, n_out, *experts = (int(n) for n in t.shape)
        # numpy's order is the reverse of gguf's: an expert tensor's pair is one matrix an expert.
        depth = experts[:1]
        w.add_tensor(t.name + ".lora_a", rng.normal(0, 0.5, (*depth, RANK, n_in)).astype(np.float32))
        w.add_tensor(t.name + ".lora_b", rng.normal(0, 0.5, (*depth, n_out, RANK)).astype(np.float32))
        pairs += 1
    if not pairs:
        raise SystemExit(f"{args.model} has no weight this script adapts")

    w.write_header_to_file()
    w.write_kv_data_to_file()
    w.write_tensors_to_file()
    w.close()
    print(f"{args.out}: {pairs} adapted weights of {arch}")


if __name__ == "__main__":
    main()
