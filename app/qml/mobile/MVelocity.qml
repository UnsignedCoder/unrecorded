import QtQuick

// Release speed of a drag (dp per second), from the drag's own samples over the last 100 ms of
// wall-clock time. The pointer handlers' centroid.velocity trusts event timestamps, which
// synthesized events (tests, accessibility tools) don't fill in realistically; a finger that
// stops before lifting must not count as a fling either.
QtObject {
    property var samples: []
    /** Records the drag's position (call on every translation change). */
    function sample(position) {
        const now = Date.now()
        const kept = samples.filter(s => now - s.t <= 100)
        kept.push({ t: now, p: position })
        samples = kept
    }
    /** The speed at release, 0 if the finger rested for 100 ms. */
    function velocity() {
        const now = Date.now()
        const recent = samples.filter(s => now - s.t <= 100)
        samples = []
        if (recent.length < 2)
            return 0
        const first = recent[0], last = recent[recent.length - 1]
        const dt = Math.max(16, last.t - first.t) / 1000
        return (last.p - first.p) / dt
    }
}
