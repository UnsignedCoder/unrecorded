#pragma once
// The Qt side of LinkIntents.kt (ROADMAP 14.2.4, ADR-0320).

namespace unsignedhx::android {

/**
 * Binds LinkIntents.nativeLinkArrived and drains the intents waiting since the activity started
 * into LinkInbox. Call on the GUI thread once QGuiApplication exists (each run of main()).
 * @return False if the natives couldn't be bound (links then arrive only at the next start).
 */
bool InstallLinkIntake();

} // namespace unsignedhx::android
