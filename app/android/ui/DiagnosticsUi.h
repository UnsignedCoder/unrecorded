#pragma once
// "Share diagnostic bundle" for the placeholder page (ROADMAP 14.2.5, ADR-0323). The phone's
// Settings > About calls the same Kotlin entry once the shell replaces the placeholder.

#include <QObject>
#include <QString>

namespace unsignedhx::android {

class DiagnosticsUi : public QObject {
    Q_OBJECT
    /** File names in files/crash (the Java crash writer's and the exit-info reader's reports), newest first. */
    Q_PROPERTY(QString reports READ Reports NOTIFY changed)

public:
    using QObject::QObject;

    /** Writes the redacted bundle on a worker thread and opens the share sheet with it (Diagnostics.shareBundle). */
    Q_INVOKABLE void shareBundle();
    /** Re-reads `reports`. */
    Q_INVOKABLE void refresh() { emit changed(); }

    QString Reports() const;

signals:
    void changed();
};

} // namespace unsignedhx::android
