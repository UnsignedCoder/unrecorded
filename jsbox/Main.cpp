// ytm-jsbox: the desktop's sandboxed JavaScript evaluator (ADR-0010b; out of process since ADR-0010).
//
// The engine launches this in a capability-less AppContainer (implicitly low integrity) inside a
// job object. It serves the shared request loop (JsBoxLoop.h, also Android's libytm_jsbox.so,
// ADR-0255) over stdin and stdout: one JSON object per line each way.

#include "jsbox/JsBoxIo.h"
#include "jsbox/JsBoxLoop.h"

int main() {
    unsignedhx::jsbox::UseBinaryStdio();
    unsignedhx::jsbox::LoopOptions Options;
#ifndef NDEBUG
    Options.bTestOps = true; // JsSandbox::StallForTest (the host-timeout tests); never in release builds
#endif
    return unsignedhx::jsbox::RunJsBoxLoop(0, 1, Options);
}
