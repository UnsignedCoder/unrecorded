package com.unsignedhub.unrecorded

import androidx.core.content.FileProvider

/**
 * The app's one content provider (ADR-0325, ADR-0323): files offered through the share sheet.
 * Authority `<package>.share`, never exported, read grants per intent only. Its roots
 * (res/xml/share_paths.xml) are `cache/share/` (AndroidUi.share: a lyrics card, staged under a
 * random name) and `cache/diagnostics/` (Diagnostics.shareBundle). Both folders are emptied of
 * files older than an hour. A subclass, so a library's own FileProvider can't clash with it.
 */
class ShareFileProvider : FileProvider()
