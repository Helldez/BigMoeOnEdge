# Field reports

Problems people reported from their own machines, written so that a symptom can be matched to its
cause. Each case says how to recognise it, what caused it, which version fixes it, and what to do on
a version that does not. A case stays here after it is fixed: someone on an older version should
still find it. `#N` is the issue or pull request on GitHub where the case was reported or fixed.

A new case is added in the same pull request as its fix, or on its own where the fix is not yet
known. A cause is written down only as it was confirmed, in the code, on a machine or by the
reporter; where it never was, the entry says so rather than guess. Machines are described by class
(a 32 GB card, a 12 GB phone, a desktop processor with integrated graphics), never by the
reporter's name or model codes.

The cases are in three groups: [still open](#still-open), [fixed](#fixed), newest first, and
[closed without a change to the engine](#closed-without-a-change-to-the-engine).

## Still open

### Windows ARM64 with an Adreno GPU: `--auto` leaves both GPU backends out after their checks end (#972)

- **Seen on** 0.60.0, a 48 GB Windows ARM64 laptop with an Adreno GPU, MoE models: on OpenCL
  NemoChonk-Nano-95B-A7B at UD-Q2_K_XL and UD-IQ2_XXS, on Vulkan the same model at UD-Q2_K_XL and
  Qwen4-35B-A3B Q4_K_M. The run itself works, on the cores.
- **How to recognise it.** `--probe-device GPUOpenCL` ends at `ggml_opencl: status error -30 at
  .../ops/mul_mat_id.cpp:666`; `--probe-device Vulkan0` ends at `compute pipeline creation failed for
  mul_mat_vec_bf16_f32_f32 ... ErrorUnknown`.
- **Cause, OpenCL.** Read in the code: the check on a real layer packed the routing indices, `k` to a row,
  where llama.cpp's graph strides them by the expert count. The kernel path for experts in an IQ format sizes
  a buffer from that stride and then reads it for every expert, so it asked for more than it had made.
- **Cause, Vulkan.** Not known: the driver refuses the shader for BF16 weights.
- **Changed in** 0.61.0: the check builds the indices as the graph does. Not yet run on the
  reporter's machine. The prompt still runs on the cores there: OpenCL pads each expert tensor, so one expert
  cannot be written on its own (#936), and the plan now says so instead of the load.
- **Before that release.** With `GGML_OPENCL_MOE_GEMM_IQ=0` in the environment the OpenCL check passes; the
  load then refuses the device for the same padding, and the speed does not change.

### Android: a large model stops loading right after "pinned dense buffer ... refused" (#949)

- **Seen on** 0.59.0, a 12 GB phone with a Snapdragon 8s Gen 4 on Android 17, a Qwen4-35B-A3B Q4_K_M in two
  files whose output head is Q8_0 (515 MiB), every setting on automatic. Qwen3.6-35B-A3B Q4_K_M loads there.
- **How to recognise it.** The engine log ends at `pinned dense buffer 515 MiB refused after 1922 MiB`, with
  no `dense-weights=pinned — ... MiB in ... buffers` after it, and the next start says the last load did
  not finish.
- **Cause.** Known in part. Read in the file's header: the refused weight is `output.weight`, the last one,
  after every other dense weight was pinned. The engine kept those pinned and put the last one in ordinary
  memory; with the whole set copied, the reporter's phone loads the model and answers (3.56 tok/s). Still
  open: which limit the phone refused at (one on a single buffer, one on the total, or memory running out)
  and what ended the engine. A similar file with the same weight refused on a Mac loads and answers.
- **Changed in** the next release: after a refusal every pinned buffer is given back and the whole dense set
  is copied into ordinary memory. The log names the call that refused and its error, the memory available
  then, and the engine's exit code. Not yet run on the reporter's phone.
- **Before that release.** Dense weights on "copied into memory" (`--dense-weights anon`).

### Android: the phone restarts while a large model loads (#927, #830)

- **Seen on** 0.52.0 to 0.57.1, 12 GB and 16 GB phones with Snapdragon 8 Elite and 8s Gen 4, models
  larger than memory: Qwen4-35B-A3B at Q4_K_M and Q5_K_S from several publishers (one in two files, the
  n-gram table in the second), and once a 26B Gemma at Q3_K_L. Smaller quantizations of the same model
  load.
- **How to recognise it.** The compatibility check and the measurement pass; while the model loads the
  phone lags and the whole system restarts, sooner on 0.57 (about a minute) than on 0.56. The Wizard's
  plan holds as much memory as is free or more (5.6 GiB with 5.5 free). A system log of the same case
  (#830) shows the memory killer closing every background app within a second, the engine still
  running, and then the restart.
- **What it is not.** The n-gram table (`per_layer_token_embd`, 13 GiB at Q5_0) stays on flash: the
  engine leaves it mapped whatever the dense policy (`exceeds the ... MiB available: left mmap'd`).
- **Cause.** Not confirmed on the reporter's phone, which left no log. Read in the plans: the account of
  memory reached its ceiling or passed it, and part of it was memory no reclaim can take back (dense
  weights pinned, an expert cache in NPU or GPU memory counted as memory the kernel may drop). Our 12 GB
  test phone, with the same model, planned 5066 of 5066 MiB on the NPU and 4158 of 3577 MiB with the
  prompt on OpenCL, and loaded without a restart; its OpenCL refuses the expert arena for this model,
  so that plan stops at an error there.
- **Changed in** the next release: the plan gives back the room it counted on dropping, and a plan
  over its ceiling pins nothing; the Android engine log is synced line by line, so the next case leaves
  a log.
- **Workaround.** Close other apps before loading, or pick a smaller quantization. With adb, `adb logcat
  -v time | grep -iE "bmoe|lmkd|lowmemory|kgsl|fastrpc"` before loading keeps the system's account.

### Android, Snapdragon NPU: the plan says about 22 tok/s, the answer comes at 5-8 (#876)

- **Seen on** 0.53.0 to 0.55.1, a 12 GB phone with a Snapdragon NPU, a model larger than the memory
  available (Ling-3.0-tiny Q8_0, MiniCPM5-15B-A2.5B Q4_K_M) with `--auto`.
- **How to recognise it.** The plan puts every layer on `HTP0` with a device expert cache and prices it
  at about 22 tok/s; the log says `device expert cache: in-place fill refused (4 lanes asked), misses
  copied`. Decode runs at 5.5-8.4 tok/s (1.9 on MiniCPM5), the prompt at 4-7 tok/s, and the metrics CSV
  shows `io_ms` at 0 with hundreds of major faults per token.
- **Also seen on** 0.56.0 (#904), the same class of phone, a 12B MoE model of 384 experts at Q4_K_M: 47 tok/s
  planned, 4-5 measured, about 700 major faults per token.
- **Cause.** Read in the code, and what the metrics show: the cache gives each layer a view of one large
  tensor, and the NPU's backend refuses a matmul on a quantized weight that is a view. The cache is then
  allocated and never read, and the experts are computed on the processor from the model's mapping, one
  page fault at a time (230-270 us each). The staged fill of 0.56.0 (#877) did not change it, since
  nothing read the slots it would fill. The run on the phone that confirms it is owed.
- **Fixed in** the next release (#904): the plan asks the device about the matmul over a view, and where it
  is refused the experts stream on the processor, with the reason on the cache's setting. The NPU's
  backend now accepts the cache's view, so the plan may choose the cache there again.
- **Workaround.** In Settings, Writing the answer: untick Automatic and every device (Processor only).

### Android: high processor use with the app open and no model loaded (#869)

- **Seen on** 0.54 and, by the report, several releases before it: Android 16, a phone with a
  Snapdragon 8 Elite Gen 5. The two fastest cores at a high clock (about 80% of their top) and the
  phone hot with no model loaded, back to normal once the app is closed.
- **How to recognise it.** The engine is empty (no model, no download, no measurement) and the use
  ends with the app. Note which process is at the top: the app, `libbmoe-server.so` or System UI.
- **Cause.** Not confirmed. Not reproduced on our test phone, which has a different chip and so
  different GPU and NPU drivers; there the app and the engine sit idle.
  One suspect was found in the code: the engine's notification used the system's download icon, an
  endless animation, which Android's status bar plays for as long as the notification is shown. Our
  phone's firmware does not play it, so its cost could not be measured there.
- **Fix.** The notification has a still icon in 0.61.0. Waiting for the reporter to
  say whether the use is gone.
- **Workaround to try.** Turn off the app's "Engine" notification category in Android's settings. If
  the use stays, the icon is not the cause.

### Windows, a long context: the first request fails with `CUDA error: unknown error` (#759, #806)

**Seen on** 0.50.1, Windows, a laptop with a 12 GB NVIDIA card and 32 GB of RAM, a 10 GB model
with `--auto` at a 128K context. The load takes about 100 s, ends with about 500 MiB of system
memory free, and the first request fails inside the CUDA backend.

**How to recognise it.** The log says `expert host buffer: ... copied into Vulkan_Host` although
the run computes on `CUDA0` (`ggml_vulkan: Failed to allocate pinned memory` just above), then
`cudaMalloc failed: out of memory` for the device cache with several GB of the card free, then
dozens of `the ... MiB device expert cache did not fit beside the context`, the later ones after
`failed to allocate CUDA_Host buffer`.

**Cause.** Three, the first two confirmed in the code:
- The plan named the card's Vulkan view for the experts' host copy (the slower of the card's two
  backends), which llama.cpp does not run; its pinned allocation failed and the 9.7 GB copy was made
  in ordinary memory.
- A context the host refused was retried with a smaller device cache, which frees nothing on the
  host: 40 retries down to a 1 MiB cache.
- Windows refuses an allocation it cannot commit (RAM plus the page files) however much memory is
  free, and the copy was checked against the free memory only. Reports from others say that on
  Windows device memory counts against the commit limit too; on the reporter's machine this is not
  yet confirmed.

**Fix.** In the release after 0.51.2: the plan sees each card once, so the copy goes to the card that computes; it is made only where it
leaves the commit limit room for the device cache and the run, and a refusal of the host's lets go
of the copy and narrows the graph instead of shrinking the cache. Waiting for the reporter's run.

**Workaround.** A shorter context, or a larger page file.

### The CUDA pack extracted beside `bmoe-cli`: the card is never used

**Seen on** 0.40.2, Linux, the release archives used by hand: a 12 GB card, 128 GB of RAM, a model
larger than the card. 3 tok/s; installed correctly, the same release on the same class of machine
decodes at 16-17.5 ([bench-data/2026-11-09-rented-12gb-cuda-pack](bench-data/2026-11-09-rented-12gb-cuda-pack/README.md)).

**How to recognise it.** The run lists no CUDA device, and the CUDA libraries (`libggml-cuda.so` or
`ggml-cuda.dll`, the CUDA runtime, cuBLAS) sit in the folder that contains the `bmoe-cli-...`
folder, not inside it.

**Cause.** The main archive extracts into a folder of its own; the CUDA pack has none, so its files
land wherever it is extracted. Extracting both in the same download folder leaves the pack one level
above `bmoe-cli`, which loads modules from its own folder only, and nothing says so.

**Not fixed yet.** The pack should carry the same top-level folder, and the log should say when an
NVIDIA driver is present but no CUDA module loaded.

**Workaround.** Extract the pack inside the `bmoe-cli-...` folder ([platforms.md](platforms.md)). The
desktop app is not affected: it installs the pack itself.

### An image follow-up on a 12 GB iPhone ends the app (#573)

- **Seen on** 0.42.0, iOS, a 12 GB iPhone, Qwen3.6-35B-A3B Q4_K_M with its Q8_0 projector, 16384
  context: a question about a small image, then a follow-up, and the app is killed.
- **How to recognise it.** The system's memory report names `per-process-limit`, at 6144 MiB.
- **Cause.** Not confirmed yet. A 2048-token text-only run stayed under the limit (5463 MiB peak).

### The expert cache stops at the locked-memory limit (Linux, part of #321)

- **Seen on** 0.33.x, a Linux desktop with two 16 GB cards and 60 GiB of RAM, DeepSeek-V4-Flash
  UD-IQ2_M: 4.38 tok/s.
- **How to recognise it.** The plan's `cache-lock` line says the cache is bounded by what can be
  locked, and the log reads "cache pinning refused after N MiB".
- **Cause.** The account's `RLIMIT_MEMLOCK` capped the pinned cache at 7.2 GiB.
- **Workaround.** Raise the limit for the shell that starts the engine
  (`sudo prlimit --pid $$ --memlock=unlimited:unlimited`): 8.72 tok/s, 91.1 % cache hits.

### Windows with an NVIDIA card: every answer ends the server inside the graphics driver

- **Seen on** 0.47.2 (and the version before it), Windows, a 6 GB laptop card with the CUDA pack,
  driver 572.42, 16 GB of RAM, several MoE models streamed from flash.
- **How to recognise it.** The server ends at every answer. The crash dump names `nvcuda64.dll`, the
  same function on two engine versions. The settings have `moe-stream` and `release-mmap` both on.
- **Cause.** Not confirmed in the code. The reporter turned `release-mmap` off and the crashes
  stopped with streaming still on. The engine releases the model file's mapping only once no weight
  it saw on the host still points inside it; a read by the device's driver is not something that
  check sees.
- **Changed in** the release after 0.49.0: `--auto` keeps the mapping whenever a card with memory
  of its own holds layers or the expert cache; a device that only computes the prompt does not count.
- **Workaround.** Set `release-mmap` off. A newer NVIDIA driver is also worth trying.

### AMD discrete cards in a container: device lost, a load that stops, slow decode (#775)

**Seen on** 0.50.1, Linux in Docker, two AMD discrete cards (32 and 16 GB), Vulkan and ROCm packs,
`--auto`, IQ3_S and IQ4_XS models. Four symptoms: `ggml_vulkan: device lost` on most benchmark runs;
with the ROCm pack the server never finished loading after the layers-offloaded line; with one card
the container's memory limit ended the process; and where it ran, 4 tok/s decoded against 30 for
llama.cpp on the same machine.

**How to recognise it.** The Plan screen (or `--explain`) shows the cards read as sharing the host's
memory (`shared-pool`) or the experts streamed with room on the cards; the log has `device lost`.

**Cause.** Not confirmed: no AMD discrete card has run here and the report has no logs. Likely: a
discrete card on Vulkan settled as shared memory by a noisy reading inside the container; an 8192-token
pass over a 32k prompt ending in the driver's watchdog; the load's copy of the weights silent in a
container's log while it runs.

**Mitigated in** 0.51.1: Vulkan's driver answers whether a card is discrete; a device lost fails the
turn cleanly and narrows the next plan's graph; the load logs its progress (CHANGELOG). The memory
limit case is not addressed yet: the plan's margin is what covers what a backend allocates on its own.

**Workaround.** `--ubatch 512` keeps each pass as small as llama.cpp's default. With 0.51.1, the log
lines `model load: weights N% copied` say whether a load is slow or stuck.

## Fixed

### A dense model that almost fits the card gets only a few layers on it (#981)

- **Seen on** a release up to 0.60.0, Windows: an 8 GB card, 32 GB of RAM, a 12B dense model in UD-Q4_K_XL (6.9 GiB).
  7 layers on the card with CUDA and 10 with Vulkan, 4.3 and 3.7 tok/s; 28 layers set by hand gave 7.0 and 6.0.
- **How to recognise it.** The model has no experts, the card holds only a part of it, "Batch width" is on
  automatic and the context is long.
- **Cause.** The width of the graph was weighed against the card's memory only for models with experts, so
  a dense one reserved its buffers for passes of 8192 tokens, and the layers got what was left. Confirmed on a Linux
  machine with an 8 GB card and the same file: 10 layers at a 131072 context, 3.7 GiB of buffers. The
  reporter's own context is not known yet.
- **Fixed in** the release after 0.61.0: a dense model split with a card takes the width a request is priced fastest at.
- **On 0.61.0 and earlier**, set Settings, advanced, "Batch width" (`--ubatch`) to 1024 and load the model again: 32 layers there,
  the same prompt speed and 7.6 tok/s against 3.1.

### Connect refuses an agent's YAML settings, or leaves them unreadable (#966)

- **Seen on** 0.59.0, Windows, Oh My Pi. The same code is in 0.54.0 to 0.60.0 and on every system, for the agents
  whose settings are YAML.
- **How to recognise it.** Connect says "the settings are not a YAML mapping. It was not changed; set it up by
  hand", and the settings file has its keys inside `{ }`. In two layouts there is no message: with everything in
  braces on one line, or with the braces opening on the line below `providers:`, Connect reports success and the
  agent then fails to read the file, which has a `providers:` or `bmoe:` block after the closing brace.
- **Cause.** Confirmed in the code. The editor read only YAML's block style. It refused braces it recognised, and
  took the two layouts above for block entries. The reporter's file was not seen; the message and the settings that
  worked for them, in braces, are what the first case gives.
- **Fixed in** 0.61.0: the key is written inside the braces.
- **Before 0.61.0.** Add the provider by hand inside the braces, in the same style. Where Connect left the
  file unreadable, the copy beside it, `<file>.bmoe-backup-<time>`, is the file as it was.

### The live speed reads far below the answer's average (#973)

- **Seen on** 0.59.0, a machine with two 8 GB cards, Qwen4-35B-A3B: about 3.6 tok/s on the Metrics page while
  the finished answer averages 33.6.
- **How to recognise it.** The speed shown while an answer is written is several times lower than the one under
  the finished answer, and the disk figures dip with it. The finished answer's figure is the right one.
- **Cause.** Confirmed in the code, and reproduced with the page's own functions. With speculative drafts one
  pass confirms several tokens and its first row carries the whole pass's time, the others zero. The page
  divided one token by that time and averaged the zeros in; the phone apps ignored the group's size too. That
  drafts were on in the reported run is likely, not confirmed.
- **Fixed in** 0.61.0: every app counts the tokens a pass confirmed over the time it took.
- **Workaround.** Read the finished answer's figure. Only the display was wrong, never the speed.

### A phone's NPU is never named: the build has no skel for the arch the DSP reports (#767)

- **Seen on** 0.50.1, Android, a 16 GB phone whose Hexagon reports arch v85, Qwen3.6-35B-A3B Q4_K_M:
  the plan's device list has no `HTP0`, prompt processing runs at the CPU's rate, and nothing in the
  log says the NPU was there and unused.
- **How to recognise it.** The Hexagon backend's entry is missing from the plan and from
  `GGML_HEXAGON_VERBOSE=1` output, while the same APK names an NPU on an older phone, and the
  installed APK has no `libggml-htp-v<arch>.so` for the arch the phone's DSP reports.
- **Cause.** Confirmed in the code: the backend asks FastRPC to open the skel named after the arch the
  device reports (`libggml-htp-v<arch>.so`, capped into the range it supports), and the APK build had
  its own list of generations, written by hand, that ended a generation before the pinned
  llama.cpp's. No file existed under the phone's name, and a module that fails to open prints nothing
  unless the backend is verbose, so the phone looked like one with no NPU at all.
- **Fixed in** the next release: no build names a generation any more. A `bmoe-htp-skels` target
  builds every skel ggml-hexagon's own CMake declares (`cmake/llama_targets.cmake`), the APK and the
  Windows NPU archive ship and check the files that build made, and the Snapdragon toolchain image is
  the one llama.cpp's release builds in. Found, diagnosed and checked on a v85 phone
  by @ChristianKurz (#913): a skel built for that arch opens the session and lists `HTP0`.
- **Workaround.** On an older version, copy the installed APK's `lib/arm64-v8a/libggml-htp-v81.so`
  to `libggml-htp-v85.so` and install it again. The DSP sources branch no higher than
  `__HVX_ARCH__ >= 81`, so the two run the same kernels; checked on a v85 phone, where it lists
  `HTP0` and on a Qwen3-8B Q4_K_M prefill agrees with the CPU on the next token in 97% of 31
  positions (#913).

### Models already in the Hugging Face cache are not found (#908)

- **Seen on** 0.56.0, every desktop platform, with models another program downloaded to
  `~/.cache/huggingface/hub`.
- **How to recognise it.** The models are not listed, and adding `hub`, or a `models--...` folder in
  it, as a folder of models finds none.
- **Cause.** Confirmed in the code and on a cache laid out the same way: a folder was read one level
  deep, and the cache keeps its files three levels down (`models--<owner>--<name>/snapshots/<commit>/`).
  From another device, or with `--models-only`, a model in an added `snapshots` folder was listed but
  refused at load, since its file is a link to a blob outside that folder.
- **Fixed in** the next release: the cache is read by its own layout, and the Models page offers it.
- **Workaround.** Add the model's `snapshots` folder, or the commit's folder inside it when the files
  are in a subfolder such as `Q4_K_M`, and load the model on the same computer.

### A card's expert cache on an NVFP4 Inkling 2 Mini: the load stops on `ggml_needs_scale` (#888)

- **Seen on** 0.55.1, Windows, a laptop with a 12 GB NVIDIA card and 32 GB of RAM, a Q4_K_M build of
  Inkling 2 Mini whose experts are mostly NVFP4, with `device-cache-mb` set by hand.
- **How to recognise it.** The log prints the size of the `CUDA0 MoE cache`, then
  `GGML_ASSERT(!ggml_needs_scale(as->type) || scale_as != NULL) failed`, and the process ends.
- **Cause.** Confirmed by a tiny model that stops on the same line: this model runs some blocks more than
  once, and for the later runs the cache gave a wide pass a second tensor over the same experts, under
  which the weight's scale was not registered. It takes experts shared between layers, a format with its
  scale apart (NVFP4, FP8) and the device cache together.
- **Fixed in** 0.56.0 (#888): the second tensor is gone, llama.cpp's scheduler does its job. Not yet run on
  the reporter's card.
- **Workaround.** A build of the model without NVFP4 or FP8 experts, or no device cache (`--auto` left it
  off there).
- **Not explained yet.** On the same machine `--auto` keeps the cache off and decodes at about 4 tok/s, with
  7 GB of the card in compute buffers.

### Hugging Face: every build of a repository is "incomplete", or "runs here without streaming" (#854)

- **Seen on** 0.53.0, the phone app, `ISTA-DASLab/Qwen4-35B-A3B-GSQ-RCO-GGUF`.
- **How to recognise it.** Each model of the repository is listed as `2 shards · incomplete` with
  Download off ("Shards are missing from the repository"), and checking one says "Runs here without
  streaming", `plain mmap`, `cannot read gguf: .../tmp/inspect-1/...`.
- **Cause.** Confirmed on the repository: its builds' second file is one table they all share, kept once
  under another name (`ngram/...`) for the reader to link as the shard. The listing grouped shards by
  name only.
- **Fixed in** 0.53.1: the server reads the split keys of the repository's lone files and completes a
  set with the one that declares itself its missing shard.
- **Workaround.** Download the build and one table by hand, save the table as
  `<build>-00002-of-00002.gguf` beside it, and open it from the models folder.

### Android, Snapdragon NPU: a 35B model freezes and reboots the phone at load (0.52.0; possibly #830)

- **Seen on** 0.52.0, a 12 GB phone with a Snapdragon NPU, Qwen3.6-35B-A3B Q4_K_M streamed with `--auto`,
  about 2.7 GiB available after the load. Reproduced on our test phone; #830 (another phone with the same
  NPU) matches the symptom but its log was not seen.
- **How to recognise it.** The plan says the stream's cache moves onto `HTP0` and that a prompt borrows
  its memory for 4096-token passes; the log then says `MoE cache: the HTP0 compute buffer has no room past
  what small batches use, ... MiB of its own` and `HTP0 compute buffer size = 2852 MiB`. The phone stops
  answering a few seconds later.
- **Cause.** Confirmed in the log and the code: a lent cache must sit inside the device's compute buffer,
  and the NPU's backend allocates buffers of at most 512 MiB, so the 2.2 GiB cache was allocated beside a
  compute buffer widened for the lend: about 5 GiB on 2.7 GiB available.
- **Fixed in** 0.52.3: the plan lends the cache only where it fits in one buffer the
  device allocates. 0.52.2 did not move the cache to the NPU in our runs, but its rule is the same.
- **Workaround.** Devices `cpu`, or `--no-device-cache-lend`.

### Android, Snapdragon NPU: the prompt always runs on the CPU (0.52.0 to 0.52.2)

- **Seen on** 0.52.0 to 0.52.2, phones with a Snapdragon NPU, any model with a device prefill.
- **How to recognise it.** The log's check before the first prefill refuses `HTP0` (its answers match the
  CPU's on almost no position), and every later load plans the prompt on another device or the CPU.
- **Cause.** Confirmed on a phone (a fusion switched off by the backend's own option brought the
  answers back) and in the code: llama.cpp's Hexagon 2.0 drops a fused-away output that only a later part
  of a split graph reads, and the device prefill splits each layer at its routing.
- **Fixed in** 0.52.3, by a commit on the fork's Hexagon backend ([seam.md](seam.md)).
- **Workaround.** None in the app; the CLI can set `GGML_HEXAGON_OPFUSION` to a mask without bit 262144.

### Android, Snapdragon NPU: every load ends with exit 134 when the KV cache is `q4_0` (#831, #829)

- **Seen on** 0.50.1 to 0.52.1, Android phones with a Snapdragon NPU, KV cache type `q4_0` (Settings,
  Quality trades), any model, with devices `auto` or `cpu`.
- **How to recognise it.** The load stops at Placement; the app says "The engine stopped unexpectedly
  (exit 134)". The server's log ends with `pre-allocated tensor (cache_k_l… (view)) in a buffer (HTP0)
  that cannot run the operation (SET_ROWS)`.
- **Cause.** Confirmed on a phone and in the code: the plan's capacity fitter places the KV cache with
  its layers, on the NPU, whose backend writes cache rows in F32, F16 and Q8_0 only. With devices `cpu`
  the fitter was handed no list, which llama.cpp reads as every device.
- **Fixed in** 0.52.2: a run on the cores is fitted on the cores, and a device that cannot write the
  cache's type keeps the cache on the host, in the plan and in the run.
- **Workaround.** Keep the KV cache type at the default `q8_0`.

### Windows: an uncapped `--auto` stops before the first token, memory used up (#817)

- **Seen on** 0.51.2 and 0.52.0, Windows (an ARM laptop and an x86 laptop, 15-16 GB), streaming
  with the expert cache in host memory.
- **How to recognise it.** Available memory falls to almost nothing during the first prompt and no
  token comes; `phase=session-ready` in the log reports less memory free than the
  `expert streaming ON ... cache=` budget. A run with `--cache-ceil-mb` finishes.
- **Cause.** On Windows the expert cache is ordinary memory the system cannot drop (#528 leaves the
  offer off there). The plan sized it from what was free before the open, which then took 1.5 to
  2.1 GB more than it priced, so the first prompt filled the cache past free memory before the
  decode-time brake could act.
- **Fixed in** 0.52.2: once the session is open, the cache is fitted to what is free less
  a margin, on every platform (`cache fit` in the log). Why the open costs more than the plan
  prices is still open.
- **Workaround.** `--cache-ceil-mb` at what `phase=session-ready` reports free, less ~300 MiB.

### Linux: the expert cache never grows, and every answer re-reads the experts from the drive (#837)

- **Seen on** 0.52.0, a Linux desktop with 48 GB of RAM and a 12 GB card, Qwen4-35B-A3B UD-Q5_K_XL
  (40.2 GiB in two files) with `--auto --mtp`: 4.0-4.5 tok/s, where llama.cpp decodes the same file at ~27.
- **How to recognise it.** The process's `RssFile` stays near the model's size after load (33.8 GB here),
  its `RssAnon` stops far below the planned cache (6-7 GB of 19.5), the drive reads at hundreds of MB/s
  through every answer, and the `decode cost` line names a cache smaller than the one `expert streaming
  ON` opened with.
- **Cause.** Confirmed in the code and in the reporter's load log. The model is smaller than the RAM, so
  llama.cpp reads it ahead at load (the size check of [seam.md](seam.md) §3d compares with the whole RAM on
  Linux), and on Linux that read maps every page into the process (`MAP_POPULATE`). The mapping stays for
  the run (here the MTP head, the Engram table left mapped and the card's layers each keep it), and the
  page-cache advice the load gives afterwards cannot drop pages that are mapped. The experts were then in
  memory twice, and the kernel, short of memory, dropped the copy it may drop: the cache.
- **Fixed in** 0.52.2: once the streamer has taken the experts over, their pages leave the
  mapping (`expert pages: N MiB of the model's mapping handed back`).
- **Workaround.** None tested.

### Qwen4-35B-A3B fails as soon as its download starts: 404 (#826)

- **Seen on** 0.52.0, every platform, from 2026-12-04.
- **How to recognise it.** The catalog download of Qwen4-35B-A3B stops at once with an HTTP 404.
- **Cause.** Confirmed against Hugging Face: on 2026-12-04 `ggml-org` renamed the repository the catalog
  named to `ggml-org/Qwen4-35B-A3B-GGUF-old` and created a new one under the old name, a split
  conversion with other digests. The commit the catalog pins is only in the renamed repository, so the
  old name answers 404 for it.
- **Fixed in** 0.52.1: the catalog names the same commit in `ggml-org/Qwen4-35B-A3B-GGUF-old`, the
  same file, size and SHA-256.
- **Workaround.** In "From Hugging Face", paste `ggml-org/Qwen4-35B-A3B-GGUF-old` and download its
  Q4_K_M from there.

### Android, a phone with an Adreno GPU: no model loads, error 139 and "unexpected end of stream"

- **Seen on** 0.51.0, Android, a 12 GB phone with an Adreno GPU: every model load failed.
- **How to recognise it.** The app shows exit code 139 and "unexpected end of stream". The system's
  crash log (`adb logcat -b crash`) shows `bmoe-server` ended by SIGSEGV a few seconds after starting,
  inside `libggml-opencl.so`, called from `ggml_backend_buft_get_max_size`.
- **Cause.** Confirmed on the phone and in the code: 0.51.0 asked each integrated device for its
  largest buffer while listing the devices, before any of them is opened. OpenCL answers that from a
  context that only opening the device creates, so it read a null pointer and ended the server.
- **Fixed in** 0.51.1: listing the devices reads only what each one declares, and
  every question that needs the device is asked once it is open, the same way on every backend
  ([hardware-planning.md](hardware-planning.md)).
- **Workaround.** Stay on 0.50.1 or go back to it.

### Gemma 4 answers start with `<|turn>model` and `<|channel>thought` (0.51.0)

- **Seen on** 0.51.0, every UI and the API, with Gemma 4 (seen on the 26B-A4B): each answer began
  with `<|turn>model`, `<|channel>thought`, `<channel|>`; with thinking on, the reasoning was in
  the answer instead of beside it.
- **How to recognise it.** The answer carries the template's own markers; the model and the
  prompt are fine (the words after the markers are right).
- **Cause.** The llama.cpp bump of 0.51.0 (#738) moved the chat parser to match a template's
  special markers by token id. The engine handed it the output as text alone, so Gemma 4's
  parser matched nothing and the raw stream was shown. Every parser that matches a marker by id
  read the same way: by the code, also Qwen 3.5 and 3.6 (their template takes the Qwen3-Coder
  parser, whose `<think>`, `</think>` and `<tool_call>` are markers the model's vocabulary
  declares), where a reasoning span would stay in the answer and a tool call would not be read.
  Qwen 3's parser matches text and was not affected. No test saw it: the vocabulary files llama.cpp
  vendors for Qwen do not carry those markers, so a test over them matches them as text.
- **Fixed in** 0.51.1: the output is parsed with the id of each token, and the generation prompt
  tokenized, as llama.cpp's own chat session does. `chat_turn_parse` checks it for every family
  llama.cpp vendors a template and vocabulary for; for a family whose vendored vocabulary lacks
  its markers (Qwen 3.5) only a real model file passed to the gate checks the id path
  ([seam.md](seam.md)).
- **Workaround** on 0.51.0: 0.50.1.

### Linux, an NVIDIA card on an older driver: the plan runs on Vulkan, not CUDA (#694)

- **Seen on** 0.46.1 and 0.47.2, Linux (Debian 13, driver R550), a Turing desktop card with the
  CUDA pack installed: the plan used the card through Vulkan.
- **How to recognise it.** The plan marks the CUDA device unusable, its probe ended; running it by
  hand (`bmoe-cli --probe-device CUDA0`) ends in `PTX compiled with an unsupported toolchain`. The
  driver (`nvidia-smi`) is older than R575 and the card is not an RTX 30, 40 or 50.
- **Cause.** Confirmed by the reporter: the pack shipped the card's architecture as PTX from CUDA
  12.9, which only a driver from R575 compiles. The same backend built with CUDA 12.4 ran on R550:
  44.5 tok/s on CUDA against 29.7 on Vulkan (a 35B-A3B Q4_K_M).
- **Fixed in** 0.50.2: the pack carries machine code for every architecture of its list, which any
  driver from R525 runs ([backends.md](backends.md#which-nvidia-drivers-the-cuda-pack-runs-on)).
- **Workaround** on 0.50.1 and earlier: a driver from R575, or the CUDA backend built from source
  with the machine's own toolkit.

### Windows: no model loads after an update, and Settings says the graphics pack is installed

- **Seen on** 0.47.2, Windows, a 6 GB laptop card, the app updated from 0.42.0: the plan asked for
  the card, no model loaded, and Settings showed the CUDA pack as "Installed".
- **How to recognise it.** `GET /api/backends` lists the pack with `installed_version` older than
  the app, `current: false`, and the engine registered only Vulkan and the CPU.
- **Cause.** Confirmed in the code: the engine loads only its own release's packs (since 0.47.0),
  and Settings showed "Installed" from the pack's files alone, never from its version.
- **Fixed in** the release after 0.49.0: Settings names the installed pack's version, says when the
  engine does not use it, and offers to install it again; the first run offers it as missing.
- **Workaround.** Install the pack again from Settings (or `POST /api/backends/cuda/install`) and
  restart the engine.

### Plain chat answers like an agent: thinking about tools, a work report at the end

- **Seen on** 0.47.2, the web UI and desktop app, a conversation with no folder: a person asked how
  to get rid of the "agentic parts" and reach the system prompt, since they cost thinking time and
  the end of every answer.
- **How to recognise it.** In a chat with no folder the model reasons about tools, modes or skills,
  or ends with a summary of what it "did and what is left".
- **Cause.** Confirmed in the code: the agent's system prompt and the skill tool were sent to every
  conversation, a folder or not; only `--chat-only` turned them off, for the whole server.
- **Fixed in** the release after 0.47.2: a conversation that can reach no folder is sent as plain
  chat, with no system prompt and no tools.
- **Workaround.** Start the server with `--chat-only` (no agent in any conversation), or use the
  chat over the API (`/v1/chat/completions`), where only what the client sends reaches the model.

### Windows: every model ends the server at its first message after an update (#660)

- **Seen on** 0.46.0 and 0.46.1, Windows 11 with a graphics card and the CUDA pack installed by an
  earlier version: a model loads, and the server ends at the first message, with this model and
  with another.
- **How to recognise it.** The server's log stops with no error after a load that succeeded.
  `<data>/backends/` holds a pack folder whose `pack.json` names an older release than the app.
- **Cause.** Not confirmed on the reporter's machine: uninstalling, deleting what was left and
  installing again ended it, and the old pack's release was never read. In the code: packs live in
  the data folder, which outlives an update and an uninstall, and the server loaded every pack
  folder without reading which release it was built for. A backend module is compiled against one
  llama.cpp, and ggml's own check of a module does not see every change between two (the bump in
  0.47.0 renumbers the graph operations under an unchanged module version).
- **Fixed in** 0.47.0: the server loads only the packs of its own release, names the others in its
  log and lists them as not loaded, and does not install the feed's packs into an older server.
- **Workaround.** Delete the folders under `<data>/backends/` and install the pack again from
  Settings.

### Windows: the programs end at start from a folder with a non-ASCII name (#677)

- **Seen on** 0.46.1, Windows 11, the release archive unpacked under a folder named in Japanese:
  `bmoe-cli.exe` and `bmoe-server.exe` end at once, with any model or none.
- **How to recognise it.** No output. The Event Viewer shows an application error in
  `ucrtbase.dll` with exception code `0xc0000409`, and the executable's path has characters outside
  ASCII. From a folder named in ASCII the same files run.
- **Cause.** Confirmed in the code, not on a Windows machine: the engine asked for its own path with
  the narrow system call, which answers in the system's code page, and the listing of the backends
  beside the executable read that answer as UTF-8. Bytes of another code page are not valid UTF-8,
  the conversion throws, and nothing catches it. A folder the code page cannot spell at all did not
  end the program: its backends were not found.
- **Fixed in** 0.47.0: the path is asked for in wide characters and kept as UTF-8, and the
  executables declare UTF-8 as their code page.
- **Workaround.** Unpack the release under a path of ASCII characters only.

### The desktop app says "The engine's server did not start" with "Serve on network" on (#644)

- **Seen on** 0.44.1, a Windows 10 desktop; the code is the same on every desktop system.
- **How to recognise it.** The desktop app shows "Starting ...", then after 90 seconds "The
  engine's server did not start: bmoe-server did not answer on port 8765 in 90 s", every time it
  is opened, while the server's log shows it started and loaded its backends. It began when "Serve
  on network" was turned on in Settings.
- **Cause.** Confirmed by the reporter and in the code: serving on the network puts an API key on
  every engine route, and the app asked `/api/info` to learn that the server it had started was
  up, before it holds the key. The server refused the request and the app read a running server
  as one that never answered.
- **Fixed in** 0.47.0: the app asks `/health`, the one route that needs no key, and takes any
  answer as a running server.
- **Workaround.** Close the app, open `desktop.json` in the app's data folder, set
  `"serveOnNetwork"` to `false` and start the app again.

### The server ends while loading a large model behind a small card, with no message

- **Seen on** 0.45.1 to 0.46.1, Linux in a container: an 8 GB card, a memory limit of 42.5 GiB, a
  62 GiB model with 32.4 GiB of experts (Qwen3.8-Flash-Next Q2_0). Every load, from the server and
  from the CLI (exit 137). 0.42.0, 0.43.2 and 0.44.1 load the same file on the same machine.
- **How to recognise it.** The log ends right after the first `sched_reserve: reserve took` line:
  no `MoE cache size` line follows, and no error. The plan has a device expert cache and
  `expert-host-buffer` set to the card. In a container the group's out-of-memory count goes up.
- **Cause.** Confirmed on the machine, release by release with the memory sampled: the copy of the
  experts into the card's host memory. The plan counts it in place of the experts' pages in the
  file's mapping, rightly, but the engine handed those pages back only once the whole copy was made,
  and by unmapping them, which leaves them in the system's file cache. Under the limit the copy
  grew faster than the kernel reclaimed them, and the process was killed about 7 GiB in. Handing
  them back a tensor at a time from the mapping alone still lost three loads in four.
- **Fixed in** 0.47.0: each tensor's pages are dropped from the mapping and from the file cache as
  its copy is made (six loads of six, peak 37.4 GiB), and a copy larger than the system can give is
  not made at all.
- **Workaround.** `--expert-host-buffer ""` turns the copy off: the same plan loads, and decodes
  about a fifth slower on that machine.
- **Not covered.** Windows has no call to drop a file's pages, so there the second half is the
  whole fix: the copy is made only where the system can give its size beside the mapped model.
  Whether the Windows crash at the same log line (#660) is this one is not confirmed.
### A model that fits in memory decodes three times slower than llama.cpp on a laptop's integrated GPU

- **Seen on** 0.46.0, in a published benchmark: a Linux laptop with 31 GB of memory and an
  integrated GPU through Vulkan, a 21 GB MoE model, five runs a side.
- **How to recognise it.** `--auto` streams the model with an expert cache nearly as large as its
  experts (18.6 GiB there) and decodes on the cores: 12 tok/s, a 418-token prompt at 80 tok/s, 24 s
  to the first token. llama.cpp with every layer on the same GPU: 40 tok/s, about 500 tok/s on the
  prompt, 10 s. The plan's `placement` line says the device reads the host's memory and its
  placement was set aside.
- **Cause.** Read in the code and reproduced in the planner's tests on a machine of that shape; not
  confirmed on that machine, whose plan output was not published. Two rules. The model fits, but
  not beside the room this machine asks to be left (`fits_air_ratio`), so the plan streamed it. And
  a device that shares the host's memory was only weighed for a model already held whole, on probes
  of one layer, which read the cores 74% ahead of a GPU that decodes the model at twice their rate.
- **Fixed in** 0.47.0: a model the plan streams is offered to such a device where the device can
  hold it whole inside what the streaming plan itself may hold, and the first load times the model
  on the device and on the cores and keeps the faster, with the streaming plan behind it.
- **Workaround.** `--gpu-layers 99` without `--auto` holds the model whole on the device, as
  llama.cpp does.

### Qwen3.6-35B-A3B fails at the end of its download: "downloaded size does not match the catalog" (#663)

- **Seen on** 0.42.0 to 0.46.0, every platform, from 2026-11-08: a Windows desktop with 16 GB.
- **How to recognise it.** The catalog download of Qwen3.6-35B-A3B reaches 19.1 GiB of 19.0 GiB and
  stops with "Download failed: downloaded size does not match the catalog; the partial file is
  kept".
- **Cause.** Confirmed against the repository: the catalog named the file on the `main` branch, and
  its owner uploaded a new conversion there on 2026-11-08 (the output head in Q8_0 instead of Q6_K,
  20,542,732,576 bytes against the catalog's 20,419,565,568, another SHA-256). The download is the
  new file and the catalog's size refuses it.
- **Fixed in** 0.46.1: every catalog file is named at the commit its size and SHA-256 were
  taken from, and a test fails a row that names a branch.
- **Workaround.** In "From Hugging Face", paste `ggml-org/Qwen3.6-35B-A3B-GGUF` and download its
  Q4_K_M from there: the listing reads the current file's size and digest.

### The settings never open: "the server's answer to api/params is not JSON" (#651)

- **Seen on** 0.44.1 to 0.45.1, every platform and every model: the desktop app (first seen on a
  Linux handheld), the web UI and the phone apps.
- **How to recognise it.** The settings screen shows "Could not read the list of settings. Reload
  the page to try again: the server's answer to api/params is not JSON". Deleting the app's data
  folder does not change it.
- **Cause.** Confirmed in the code: the parameter of the device answer check was declared as a
  number while its value is text, and its empty default was written into the JSON unquoted.
- **Fixed in** 0.46.0.
- **Workaround.** None on those versions; 0.44.0 does not have the parameter.

### A phone's engine stops while loading a model on the NPU (exit 134), then models cannot be loaded or downloaded

**Seen on** 0.43.0 to 0.44.0, Android, a 12 GB phone with a Snapdragon NPU, MoE models whose prompt
the plan puts on the NPU (Qwen3.6-35B-A3B Q4_K_M, Ling 3.0 tiny Q8_0).

**How to recognise it.** The engine stops during the first answer with exit 134, and the system's crash
log shows an abort in `libggml-hexagon.so` (`GGML_ASSERT(rsp.seq == batch_rsp_seq + 1)` or a
`dspqueue_read` failure). The app then said "The engine is not running." on the models list and the
first run. After two such loads the prompt runs on OpenCL, several times slower than on 0.42.

**Cause.** Confirmed on the phone: the Hexagon backend of the 0.43 bump flushes its DSP queue on every
`set_tensor`, from whichever thread calls it, and the NPU prefill's loader threads write the next
layer's experts while the NPU computes. The queue is not thread-safe, so the two collide. The same bump
moved tiling to graph time, where a refilled slot was not tiled again. A write to plain device memory
still flushes the queue, and the loaders wrote a layer's non-matrix weights (norms, biases) there. The app did not start a
stopped engine again, and its Start engine button was only in Settings.

**Fixed in** 0.44.1: a commit on the llama.cpp fork branch tiles a weight as it is written and leaves
the queue alone on a weight write ([seam.md](seam.md)), and the non-matrix weights stay on the device,
written once at load ([npu-prefill.md](npu-prefill.md)); the app starts an engine that stopped on its own
again and shows Start engine where the engine is needed.

**Workaround.** On 0.43-0.44.0, Settings, Start engine, then load again: after two failed loads the
model prefills on OpenCL and no longer stops.

### The engine does not start on a phone where another app uses port 8765 (#611)

**Seen on** 0.43.2, Android, with a remote-access app that listens on 8765 running beside the app.

**How to recognise it.** The app says that port 8765 is held by a server it did not start, or that
the engine stopped as it started; closing the other app makes it start.

**Cause.** The Android and iOS apps started their server on 8765 and nowhere else, and only talked to
8765. Many programs use that port, and a remote-access app often cannot be moved to another.

**Fixed in** the release after 0.43.2: the server moves to the next free port (`--port-fallback`)
and writes the one it took (`--port-file`), which every front-end reads; the phone apps show the
address with that port under Serve on the network, and have a Port field to choose another
([server-api.md](server-api.md)).

**Workaround.** On 0.43.2, close the program that holds 8765 while the engine starts. A desktop app
already moved to the next free port.

### A hybrid model prefills the conversation again on every turn (#583)

**Seen on** 0.42.0, CPU-only ARM machines (a 2-core cloud VM with 12 GB, phones with 6 and 22 GB),
hybrid models (Qwen3.6 REAP, Qwen3.8-Flash-Next, LFM2.5-24B) under an agent with a 4-6k token
preamble: 9 to 13 minutes of prefill for every new conversation. On 0.43.1 on a 16 GB Mac,
Qwen3.6-35B-A3B: a follow-up in the same conversation reused 1024 of 7015 tokens with the prefill on
the GPU, and 0 of 4447 with it on the CPU.

**How to recognise it.** On a hybrid model (or one with a sliding window) the second message of a chat
or a new conversation with the same system prompt takes as long to start as the first; the answer's
`cached_tokens` is 0 or a multiple of 1024.

**Cause.** Such a memory cannot be cut back, so a turn reuses the conversation only from a context
checkpoint before the point where the new prompt differs. One was taken at the end of every prompt,
after the turn header, and the template renders the previous answer again a few tokens before that
point (Qwen3.6 drops its think block), so it was always past the divergence. None sat at the end of
the system prompt either.

**Fixed in** the release after 0.43.1: checkpoints are taken where llama.cpp's server takes them, at the
start of user messages, found from the template's own delimiters, and 4 and n_ubatch + 4 tokens before
a prompt's end ([session.md](session.md)). The same Mac: the follow-up reuses 6915 of 7007 tokens,
and a new conversation with the same 4.4k-token system prompt reuses 4397 and starts in 0.9 s instead
of 17.5 s, with the same answer as a fresh session. Still open: a conversation with a different system
prompt in between, and the first request after a restart, prefill the system prompt again.

### Two cards, one unsupported: the model runs on the CPU (#606)

**Seen on** 0.42.0, Linux, the CUDA pack: a desktop with a 12 GB card and an older 11 GB card the
pack has no code for, 96 GB of RAM, a MoE model larger than either card. 6 tok/s on the CPU.

**How to recognise it.** The plan prints `device ...: UNUSABLE - its probe ended the process that
ran it`, then `placement none` with "the capacity fitter was not run", and `devices` reads "cpu
only" or "prefill device only". Running the failed device's probe by hand (`bmoe-cli --probe-device
<name>`) shows the backend's own error, here `no kernel image is available for execution on the
device`.

**Cause.** A device that failed its probe stopped the capacity fitter for every device, not only
for itself, so the card that works got no layer either.

**Fixed in** the release after 0.43.1 (#606): the fitter is asked of the devices that survived their
probe, and the run lists them by name (`surviving_devices`, [hardware-planning.md](hardware-planning.md#a-device-is-probed-in-a-process-of-its-own)).

**On 0.43.1 and earlier**, hide the failed card from every backend that sees it, for instance
`CUDA_VISIBLE_DEVICES=0 GGML_VK_VISIBLE_DEVICES=` on Linux with the working card first.

### macOS, installed with `install.sh`: "no backends are loaded", no model loads (#605)

**Seen on** 0.42.0, macOS on an Apple silicon desktop with 16 GB, the command-line tools installed
with the one-line `install.sh`. Every model failed to load; the same code built from source ran.

**How to recognise it.** `bmoe-cli` prints `llama_model_load_from_file_impl: no backends are
loaded` and `could not load the model`; `--plan` says the build "carries no accelerator backend";
`--probe-device MTL0` answers `no such device to probe`. Started as
`~/.local/lib/bigmoeonedge/bmoe-cli` instead of plain `bmoe-cli`, the same command works.

**Cause.** The backends are modules beside the executable (`libggml-cpu.so`, `libggml-metal.so`,
...), and the engine looks for them in the executable's folder. On macOS it took that folder from
the path the process was started by, which is the link `install.sh` puts in `~/.local/bin`, not the
folder the files are in; nothing was found there, not even the CPU module. Linux reports the file's
own path, so only macOS was affected, and the desktop app, started from its own bundle, was not.

**Fixed in** the release after 0.43.1 (#605): the executable's path has its links resolved before
its folder is searched.

**Workaround.** Run the tools by their full path, `~/.local/lib/bigmoeonedge/bmoe-cli` (and
`bmoe-server`), or put that folder on PATH in place of the links.
### Integrated graphics stays idle while the model generates (#602)

**Seen on** 0.43.1, Linux: a laptop processor with integrated graphics through Vulkan, 16 GB of RAM.
`amdgpu_top` showed the GPU idle while the model generated. On a model held in memory whole, a 1.7B
model generated 28% faster with every layer on the iGPU in `llama-bench` than on the cores.

**How to recognise it.** The device reads the computer's own memory (the Plan screen's memory line,
"the device shares its memory"), and "Tokens" says CPU. On a model larger than the memory left free,
the case this report started from (a 21 GB model with about 8 GB free), the generation is limited by
the drive instead and the GPU would not change it: the prompt already runs on the iGPU there.

**Cause.** On a device that shares the host's memory the plan sets the capacity fitter's placement
aside, since its arithmetic counts that one pool twice, and left every layer on the cores without
measuring the device: a rule taken from one machine where the cores were faster. Published runs go
from an iGPU 37% slower than its cores to Max-class unified memory several times faster.

**Fixed in** the release after 0.43.2: where the whole model is held in memory, the plan prices the
decode on the cores and with every layer on the device and serves the faster, and the load times its
own side as it serves
([hardware-planning.md](hardware-planning.md#a-model-held-in-memory-on-a-device-that-shares-it)).

**On 0.43.2 and earlier**, set Settings, advanced, "Layers on a device" to 99 (`--gpu-layers 99`) and
load the model again: a value set by hand is kept. Compare the speed with it and without it on your
own machine, since on some the cores are faster.

### A graphics card beside integrated graphics: the model runs on the CPU

**Seen on** 0.42.0, the desktop app: a 32 GB card, a desktop processor with integrated graphics,
32 GB of RAM, a 26B MoE model in Q6_K small enough for the card. It decoded at 9.5 tok/s on the CPU,
where the plan expected 44.

**How to recognise it.** On the Plan screen, "Device backends" lists the integrated GPU (here
`Vulkan1`, the processor's Radeon graphics) next to the card, the notes read "Placement declined"
with a size and "Layer placement: none", the experts stream from flash, and "Tokens" says CPU.
It only appears once the card has two backends, for instance after installing the CUDA pack beside
the Vulkan module the app ships with.

**Cause.** With two backends on the card, the plan chooses one per card and hands llama.cpp's
capacity fitter the resulting list, and the integrated GPU is a card of its own in that list. The
fitter put part of the model on it. Its memory is the host's, and a placement that touches the
host's memory is set aside whole, so the card's share went with it
([hardware-planning.md](hardware-planning.md)). llama.cpp's own default list leaves an integrated GPU
out beside a discrete one, which is why the case did not appear without the pack.

**Fixed in** the release after 0.42.0 (#584): the fitter is asked only of the devices with memory of their
own, where there is one (`capacity_devices`, [backends.md](backends.md)).

**On 0.42.0 and earlier**, disable the integrated graphics (on Windows: Device Manager, Display
adapters, the integrated GPU, Disable device), restart the app and load the model again.

### A dense model runs on the CPU, not on the card

**Seen on** 0.42.0, Windows: a 6 GB laptop card, 32 GB of RAM, a 4B dense model in Q4_K_M. 12 tok/s
in the app, 65 with llama.cpp `-ngl all` on the same machine.

**How to recognise it.** The model has no experts (the Plan screen reads "Nothing to stream" and
streaming off), it fits the card, and "Tokens" says CPU. Every dense model loaded through a UI is
affected, on any machine with a graphics card.

**Cause.** The plan stopped as soon as it saw a model with no experts, before it applied the capacity
fitter's placement. No layer was placed, and with the devices left to the plan a run with no layer
placed opens on the CPU alone ([hardware-planning.md](hardware-planning.md)).

**Fixed in** the release after 0.42.0 (#585): the fitter's placement is applied to a dense model too.

**On 0.42.0 and earlier**, set Settings, advanced, "Layers on a device" to 99 and load the model
again: a value set by hand is kept, and the plan never reaches the step that would change it (read
from the code, not run on a card). This engine adds nothing to a dense model that fits the card:
llama.cpp runs it as fast.

### The expert cache stops short on a machine whose RAM holds every expert (#462)

- **Seen on** 0.39.0, Linux, a mini-PC with 96 GB of RAM and an integrated GPU, Qwen3.8-Flash-Next
  Q2_K (75 GB): 8.8 tok/s, the cache at about 92 % of an expert set that fits in RAM whole.
- **How to recognise it.** The plan's `dense-mapped` embedding table (27 GB) is also counted in the
  host's dense size, and the cache ends below the expert total.
- **Cause.** The embedding tables were charged as RAM while they stayed mapped.
- **Fixed in** 0.40.0 (#464). The integrated GPU staying unused there is by design: it measured
  slower than the cores (about 50 against 123 GiB/s).

### Answers stop in the middle of the reasoning (#460)

- **Seen on** 0.39.0, Linux, CPU only, Qwen3.8-Flash-Next Q2_K at a 32k context: answers end with no
  error.
- **How to recognise it.** Every answer ends at 1024 tokens.
- **Cause.** Answers were capped at 1024 tokens ("Max tokens") whatever the context size.
- **Fixed in** 0.40.0 (#461): the answer budget follows the context.
- **Before.** Raise Max tokens with the context.

### An agent sees only tool calls, with no text or thinking (#448)

- **Seen on** 0.38.0, Linux, the Pi agent: only tool calls showed, never text or thinking.
- **Cause.** Since 0.35.0 thinking was off unless a request turned it on, and Pi asks for it only for
  a model it marks as reasoning.
- **Fixed in** 0.39.0 (#450).
- **Before.** 0.34.1 behaves as expected, or start the server with `--think`; a "Thinking off" saved
  in Settings has to be turned back on as well.

### An agent gets empty answers after a tool result (#334)

- **Seen on** 0.33.1, Linux, two 16 GB cards, a 27B dense model in Q4_K_M under an agent loop: 12
  empty turns in 72 tasks x 3 seeds, none with llama.cpp on the same tasks.
- **How to recognise it.** `completion_tokens` above 0 with an empty `content` and no tool call, in a
  turn that follows a tool result.
- **Cause.** The chat template returns a grammar for tool calls, and the engine ignored it; a turn the
  parser could not read was dropped.
- **Fixed in** 0.33.3 (#340): the grammar is applied, and an unreadable turn comes back as text with
  a warning.

### A desktop with two cards: idle cards, crashes, wrong figures (#321, #330)

Reported on 0.32.0 to 0.33.3, Linux, a desktop with two 16 GB cards and 60 GiB of RAM (#321), and a
desktop with an 8 GB external card beside an integrated GPU (#330). Several causes, all fixed:

- **The cards stay idle, 4.3 tok/s on a 30B model.** The bench script streamed on the CPU and never
  ran `--auto`. Fixed in 0.33.0 (#322).
- **`--auto` aborts with `GGML_ASSERT(imatrix != NULL)`** on an IQ2 model: the bandwidth probe
  encoded IQ2_XXS without an importance matrix. Fixed in 0.33.0 (#323).
- **Decode reads 1777 tok/s on a card, about 241 in fact.** The timer stopped before the card
  finished. Fixed in 0.33.0 (#323).
- **Garbage output with layers on a card and the rest streamed.** The dense weights were moved back
  to host memory. Fixed in 0.33.0 (#323).
- **A 17-19 GB allocation fails on one 16 GB card.** A prefill device was armed over placed layers
  and the per-card split was lost. Fixed in 0.33.0 (#327).
- **A segmentation fault on the first prompt** (`RouterHook::on_topk` in the backtrace, or the log
  ending at `expert streaming ON` on #330's machine): the router hook read the experts' ids straight
  out of the card's memory. Fixed in 0.33.2 (#335); #330's reporter confirmed a later release works.
  That this was #330's cause is likely, not proven. On that machine, hiding the integrated GPU
  (`GGML_VK_VISIBLE_DEVICES`) and running `--auto` without tuning flags was the workaround.

### A 35B model at 1.2 tok/s on a 12 GB iPhone, then a crash under `--auto` (#304, #312)

- **Seen on** about 0.31-0.32, iOS, a 12 GB iPhone, Qwen3.6-35B-A3B Q4_K_M: 1.19 tok/s against 5.0 on
  a 12 GB Android phone; later `--auto` aborted at load or the system killed the app.
- **How to recognise it.** The plan chose `--dense-weights mmap` and the `compute:` line showed
  thousands of major faults a token; the crash printed `captured MoE layer is missing expert tensor`,
  the kill names `proc-thrashing`.
- **Cause.** The dense weights (about 2.6 GB) stayed mapped and were read back from flash on every
  token. Then the planner took the iPhone's GPU for one with memory of its own and split a layer's
  experts between the two, and no figure said how much a process may keep resident.
- **Fixed in** 0.32.0 (#307) and 0.33.0 (#312, built on a patch from the reporter, #314, #320):
  about 2.4-2.6 tok/s since. The rest of the gap to Android is iOS's per-process limit.

### "Engine not reachable: socket failed: EPERM" on Android (#298)

- **Seen on** 0.31.0, Android 17 with a firewall or a hardened system.
- **Cause.** The app's network permission was denied, and Android ties the loopback the app talks to
  its engine over to that permission.
- **Fixed in** 0.32.0 (#305), the message only: it says network access is missing and opens the
  app's settings.
- **Workaround.** Allow the app's network access.

### A long prompt slows decode on a small machine (#155)

- **Seen on** 0.19.0, a 4-core cloud VM with 15 GB and no GPU, Qwen3-30B-A3B Q4_K_M: 5.36 tok/s on a
  short prompt, 3.42 after a 3495-token one at a 4096 context.
- **How to recognise it.** Many evictions and re-reads a token (1612 and 8.7 here), the cache full.
- **Cause.** The automatic cache size did not count the context's memory, and the cache dropped below
  one token's set of experts.
- **Fixed in** 0.29.0: the plan charges the context and compute buffers before it sizes the cache.

### A minimal command runs plain llama.cpp mmap, and says nothing (#186)

- **Seen on** 0.23.0, `bmoe-cli -m model.gguf -p ...` on a MoE model: a slow run (830 to 2020 major
  faults a token) read as this engine's speed.
- **Cause.** Without `--moe-stream`, streaming and the cache were off, and the summary that names the
  mode printed only when streaming was on.
- **Fixed in** 0.24.0: a `mode:` line always says how the run ran, and the cache defaults to `auto`
  whenever streaming is on. Today `--auto` sets both.

### Low decode on a large server, and wrong figures in the report (#192)

- **Seen on** 0.23.0, a dual-socket Linux server with 503 GiB of RAM, DeepSeek-V4-Flash UD-Q8_K_XL:
  1.55 tok/s decode, and a report that gave the model 0.0 GiB and the storage 110 GB/s.
- **Cause.** The run was bound by compute on 8 threads, not by reads. The size came from `du` on a
  symbolic link, the storage figure from trusting `dd`'s exit code.
- **Fixed in** 0.24.0 (#194), the figures. For the speed, more threads pinned to one socket
  (`numactl --cpunodebind=0 --membind=0`) were suggested, not measured.

### The Windows `bmoe-cli.exe` flashes a window and closes (#181)

- **Seen on** 0.22.0, Windows, double-clicking the executable.
- **Cause.** It is a command-line program: with no model it prints its usage and exits, and Windows
  closes the console.
- **Fixed in** 0.23.0: a double-click waits for Enter and the archive's README says how to run it.
  Without a terminal, the desktop app is the way in.

### A fresh clone: scripts not executable, the build reports the previous version (#163)

- **Seen on** 0.20.0, macOS, a fresh clone: `scripts/build-host.sh` failed with "permission denied",
  and `--version` said 0.19.0.
- **Fixed in** 0.21.0 (#164, #166).

### The Android keyboard cannot be closed (#56)

- **Seen on** the Android app before 0.8.3: the keyboard stayed open and covered the answer.
- **Fixed in** 0.8.3.

## Closed without a change to the engine

### No GPU used on an Android phone (#465)

- **Seen on** 0.39.0, a 24 GB Android phone, Qwen3.8-Flash-Next: CPU only, about 1 tok/s, sometimes 3.
- **Cause.** By design for the GPU: on the phones measured, Adreno through Vulkan does not reproduce
  the CPU's result and is refused, and OpenCL does not win ([backends.md](backends.md)). The 1 tok/s
  itself was not explained. The interface problems reported with it were fixed in 0.40.0.

### A model writes "!!!!!!!!" as its reasoning (#456)

- **Seen on** 0.39.0, a Swift-1.5 Qwen3.8-Flash-Next quantization at half of a 131k context.
- **Cause.** The model and its quantization: the reporter saw the same with llama.cpp.
- **Workaround.** The model authors' sampling (`--temp 1.0 --top-p 0.95 --top-k 20`) or a larger
  quantization.

### Tool calls end the run on one Qwen3.8-Flash-Next file (#240)

- **Seen on** about 0.29, a 16 GB laptop, CPU only, Qwen3.8-Flash-Next Q2_K under an agent.
- **Cause.** Not confirmed: it did not reproduce here, and another quantization of the model worked
  for the reporter. Context checkpoints (0.36.0) later removed the full recompute after a tool call
  that was the first reading.

### Repetitive, corrupted text on Android 0.29.0 (#265)

- **Seen on** 0.29.0, an 8 GB phone, a gemma-4-26B-A4B Q4_K_M fine-tune: the answer to "hi" repeated
  one word among odd characters; 0.28.0 was fine.
- **Cause.** Not confirmed: it did not reproduce on a PC or a phone, and the tests asked for did not
  come back.

### A crash in `--session` on a phone built from source (#202)

- **Seen on** 0.23.0 and 0.27.0 built in Termux on an 8 GB phone, a gemma-4-26B-A4B Q4_K_M fine-tune:
  a segmentation fault at the first generation, in ggml's Q6_K dot product.
- **Cause.** Not confirmed; the follow-up runs did not come back.
- **Workaround.** One-shot mode without `--progress` worked for the reporter.

### Loading a model takes minutes on a phone (#63)

- **Seen on** early versions and 0.22.0 on a phone: 2 min 48 s for gemma-4-26B.
- **Cause.** Not a fault: loading copies the dense weights into pinned memory, which is what keeps
  them from being read back from flash at every token later.

### A model prints `<pad>` without end (#54)

- **Seen on** the Android app, a gemma-4-26B-A4B QAT file.
- **Cause.** A corrupted download, confirmed by the reporter: downloaded again, the model worked.
