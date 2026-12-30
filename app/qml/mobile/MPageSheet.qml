import QtQuick
import YtmDesktop

// A bottom sheet a page owns (14.6.3: sort, playlist edit). Declared inside the page, it lays
// itself over the whole window like the shell's sheets (the scrim covers the bars and the mini
// player), takes the system insets from MobilePlatform, and goes through MOverlays like any
// sheet, so Back closes it first. Set `host` to the page.
MBottomSheet {
    /** The page that owns the sheet: its window's content item becomes the sheet's parent. */
    property Item host: null

    parent: host ? (host.Window.contentItem ? host.Window.contentItem : host) : null
    topInset: MobilePlatform.insetTop
    bottomInset: MobilePlatform.insetBottom
}
