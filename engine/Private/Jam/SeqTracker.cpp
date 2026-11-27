#include "engine/Public/Jam/SeqTracker.h"

namespace unsignedhx {

void SeqTracker::Reset() {
    Last = 0;
    bHasBaseline = false;
    bAwaitingSnapshot = false;
}

void SeqTracker::OnSnapshot(const std::uint64_t Seq) {
    Last = Seq;
    bHasBaseline = true;
    bAwaitingSnapshot = false;
}

SeqTracker::Verdict SeqTracker::OnFrame(const JamSeqKind Kind, const std::uint64_t Seq) {
    if (!bHasBaseline) {
        // Before the first snapshot only private frames are expected (challenge, welcome); the
        // snapshot that follows covers anything else.
        return Kind == JamSeqKind::State ? Verdict::Drop : Verdict::Apply;
    }
    switch (Kind) {
        case JamSeqKind::State:
            if (bAwaitingSnapshot) {
                return Verdict::Drop;
            }
            if (Seq == Last + 1) {
                Last = Seq;
                return Verdict::Apply;
            }
            if (Seq <= Last) {
                return Verdict::Drop;
            }
            bAwaitingSnapshot = true;
            return Verdict::Gap;
        case JamSeqKind::Volatile:
        case JamSeqKind::Private:
            if (Seq > Last && !bAwaitingSnapshot) {
                bAwaitingSnapshot = true;
                return Verdict::Gap;
            }
            return Verdict::Apply;
    }
    return Verdict::Apply;
}

} // namespace unsignedhx
