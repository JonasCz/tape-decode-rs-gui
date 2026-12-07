// ============================================================================
// LOCAL (tape-decode-rs-gui, divergence D6 in docs/UPSTREAM.md): empty stand-in
// for ONNX Runtime's C++ API header.
//
// Upstream src/tbc-chroma-decoder/comb.h (commit e57936d6615164864c6bd1560e86dce081b28b6b)
// includes <onnxruntime_cxx_api.h> unconditionally but only uses Ort:: types
// inside `#if LDCHROMA_HAS_CUDA` (0 in our build). Our patched comb.cpp
// compiles every Ort:: use out behind LDCHROMA_HAS_ONNX=0. This directory is
// on the include path of the tbc-chroma target only, and only in builds
// without ONNX Runtime, so that the unmodified upstream comb.h compiles.
//
// It must stay empty: if anything starts needing real Ort:: declarations,
// the build is pulling in the NN decoder and D6 has to be revisited.
// ============================================================================
#pragma once
