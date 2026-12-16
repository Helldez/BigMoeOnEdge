#!/usr/bin/env python3
"""The two target choices llama.cpp makes only in its release workflow, read from the pinned one.

    python3 scripts/llama-targets.py hip                # HIP targets, a CMake list
    python3 scripts/llama-targets.py snapdragon-image   # the toolchain image of the Android NPU build

Most of what a build targets, llama.cpp decides in its own build, and cmake/llama_targets.cmake
takes it from there: the CUDA architectures (ggml's default list) and the Hexagon DSP skels
(ggml-hexagon's). Two choices have no home in llama.cpp's build, only in the workflow its release
runs (third_party/llama.cpp/.github/workflows/release.yml):

  - hip: the GPU targets of its Linux ROCm release (job ubuntu-24-rocm). Without a list, HIP builds
    for the GPU of the machine that builds, which a runner has none of.
  - snapdragon-image: the container its Android Snapdragon release builds in (job
    android-arm64-snapdragon), which carries the NDK and the Hexagon SDK the skels need.

The workflow is read as YAML, by its keys; a job or a key that moved fails here, rather than be
guessed. Needs PyYAML (python3-yaml) and the submodule checked out.
"""

import argparse
import os
import sys

try:
    import yaml
except ImportError:
    sys.exit("llama-targets: needs PyYAML (apt install python3-yaml, or pip install pyyaml)")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RELEASE = os.path.join(ROOT, "third_party", "llama.cpp", ".github", "workflows", "release.yml")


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
    container = job("android-arm64-snapdragon").get("container")
    image = container.get("image") if isinstance(container, dict) else container
    if not isinstance(image, str) or not image:
        fail("llama.cpp's android-arm64-snapdragon job names no container")
    return image


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="what", required=True)
    sub.add_parser("hip", help="HIP targets of llama.cpp's Linux ROCm release, as a CMake list")
    sub.add_parser("snapdragon-image", help="the toolchain image of llama.cpp's Android Snapdragon release")
    a = p.parse_args()
    print(";".join(hip_targets()) if a.what == "hip" else snapdragon_image())


if __name__ == "__main__":
    main()
