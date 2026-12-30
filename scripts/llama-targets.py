#!/usr/bin/env python3
"""Two target choices of llama.cpp's own builds, read from the pinned checkout.

    python3 scripts/llama-targets.py hip                # HIP targets, a CMake list
    python3 scripts/llama-targets.py snapdragon-image   # the toolchain image of the Android NPU build

Most of what a build targets, llama.cpp decides in its own build, and cmake/llama_targets.cmake
takes it from there: the CUDA architectures (ggml's default list) and the Hexagon DSP skels
(ggml-hexagon's). Two choices are made elsewhere:

  - hip: the GPU targets of its Linux ROCm release, in the workflow that release runs
    (third_party/llama.cpp/.github/workflows/release.yml, job ubuntu-24-rocm). Without a list, HIP
    builds for the GPU of the machine that builds, which a runner has none of.
  - snapdragon-image: the container that carries the NDK and the Hexagon SDK the skels need, from the
    Hexagon backend's toolchain manifest (ggml/src/ggml-hexagon/toolchain.json), pinned by digest.
    The backend's configure refuses other versions than the manifest's, so the image comes from there.

Both files are read by their keys; a job or a key that moved fails here, rather than be guessed.
Needs PyYAML (python3-yaml) for the workflow and the submodule checked out.
"""

import argparse
import json
import os
import sys

try:
    import yaml
except ImportError:
    sys.exit("llama-targets: needs PyYAML (apt install python3-yaml, or pip install pyyaml)")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RELEASE = os.path.join(ROOT, "third_party", "llama.cpp", ".github", "workflows", "release.yml")
HEXAGON_TOOLCHAIN = os.path.join(ROOT, "third_party", "llama.cpp", "ggml", "src", "ggml-hexagon", "toolchain.json")


def fail(msg):
    sys.exit("llama-targets: " + msg)


def job(name):
    try:
        with open(RELEASE, encoding="utf-8") as f:
            workflow = yaml.safe_load(f)
    except OSError as e:
        fail("cannot read llama.cpp's release workflow (is the submodule checked out?): %s" % e)
    jobs = workflow.get("jobs") if isinstance(workflow, dict) else None
    if not isinstance(jobs, dict) or not isinstance(jobs.get(name), dict):
        fail("llama.cpp's release workflow has no job %s" % name)
    return jobs[name]


def hip_targets():
    include = job("ubuntu-24-rocm").get("strategy", {}).get("matrix", {}).get("include")
    if not isinstance(include, list):
        fail("llama.cpp's ubuntu-24-rocm job has no strategy.matrix.include")
    out = []
    for entry in include:
        for t in str(entry.get("gpu_targets", "")).split(";"):
            t = t.strip()
            if t and t not in out:
                out.append(t)
    if not out:
        fail("llama.cpp's ubuntu-24-rocm job names no gpu_targets")
    return out


def snapdragon_image():
    try:
        with open(HEXAGON_TOOLCHAIN, encoding="utf-8") as f:
            image = json.load(f)["targets"]["android"]["image"]
    except (OSError, ValueError, KeyError, TypeError) as e:
        fail("cannot read the Android image of llama.cpp's Hexagon toolchain manifest: %r" % e)
    if not isinstance(image, str) or not image:
        fail("llama.cpp's Hexagon toolchain manifest names no Android image")
    return image


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="what", required=True)
    sub.add_parser("hip", help="HIP targets of llama.cpp's Linux ROCm release, as a CMake list")
    sub.add_parser("snapdragon-image", help="the toolchain image llama.cpp's Hexagon backend is built with for Android")
    a = p.parse_args()
    print(";".join(hip_targets()) if a.what == "hip" else snapdragon_image())


if __name__ == "__main__":
    main()
