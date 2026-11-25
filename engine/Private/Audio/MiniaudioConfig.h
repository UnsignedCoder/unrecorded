#pragma once
// Single place that configures miniaudio (audited 0.11.26, docs/DEPENDENCIES.md). Every TU
// that includes miniaudio.h must include this first so the configuration is identical.
// Only device I/O is compiled: no decoders (CVE-2024-41147 was in the FLAC decoder),
// no encoders, no generators, no engine/node graph/resource manager.
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#define MA_ENABLE_WASAPI
#define MA_ENABLE_NULL

#pragma warning(push, 0)
#include <miniaudio.h>
#pragma warning(pop)
