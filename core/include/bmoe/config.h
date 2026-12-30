// Engine configuration.
//
// All tunables flow through these structs: the CLI parses flags into a RunConfig, the
// engine consumes it. The library never reads environment variables — env overrides,
// if any, are resolved in the CLI before this struct is built (see cli/cli_env.cpp), so
// the engine's behaviour is fully determined by its inputs and is trivially testable.
//
// This header is pure policy (no llama.cpp dependency); validate() is unit-tested
// without the native backend.
//
// One header per part under bmoe/config/; this one includes them all, so a caller names one.
#pragma once

#include "bmoe/config/moe_stream.h"
#include "bmoe/config/prefill_device.h"
#include "bmoe/config/run_config.h"
#include "bmoe/config/sampling.h"
#include "bmoe/config/spec.h"
#include "bmoe/config/trial.h"
