"""Generates the app's own icon set (ADR-0019) into app/qml/design/icons/.

Original, minimal 24x24 glyphs: filled white shapes or 2px white strokes with round caps.
Components recolour them (Icon.qml), so one file serves every theme. Run after editing:
    python tools/icons/make_icons.py
"""
import os
import sys
import xml.dom.minidom

def stroke(width: float = 2) -> str:
    """Stroke style. One function so no element ever gets a duplicate stroke-width (invalid XML)."""
    return f'fill="none" stroke="#fff" stroke-width="{width:g}" stroke-linecap="round" stroke-linejoin="round"'


STROKE = stroke()
FILL = 'fill="#fff"'

ICONS = {
    # --- Transport ---
    "play": f'<path {FILL} d="M8 5.5v13a1 1 0 0 0 1.5.86l10.4-6.5a1 1 0 0 0 0-1.72L9.5 4.64A1 1 0 0 0 8 5.5z"/>',
    "pause": f'<rect {FILL} x="6" y="5" width="4" height="14" rx="1"/><rect {FILL} x="14" y="5" width="4" height="14" rx="1"/>',
    "skip-next": f'<path {FILL} d="M5 6.2v11.6a.9.9 0 0 0 1.4.75l8.3-5.8a.9.9 0 0 0 0-1.5L6.4 5.45A.9.9 0 0 0 5 6.2z"/><rect {FILL} x="16.5" y="5.5" width="2.5" height="13" rx="1"/>',
    "skip-previous": f'<path {FILL} d="M19 6.2v11.6a.9.9 0 0 1-1.4.75l-8.3-5.8a.9.9 0 0 1 0-1.5l8.3-5.8A.9.9 0 0 1 19 6.2z"/><rect {FILL} x="5" y="5.5" width="2.5" height="13" rx="1"/>',
    "shuffle": f'<path {STROKE} d="M3 7h3.5c2 0 3.2 1 4.3 2.6l2.4 4.8c1.1 1.6 2.3 2.6 4.3 2.6H21M17.5 13.5 21 17l-3.5 3.5M3 17h3.5c1 0 1.8-.3 2.5-.8M21 7h-3.5c-1 0-1.8.3-2.5.8M17.5 3.5 21 7l-3.5 3.5"/>',
    "repeat": f'<path {STROKE} d="M4 11V9.5A2.5 2.5 0 0 1 6.5 7H20M16.5 3.5 20 7l-3.5 3.5M20 13v1.5a2.5 2.5 0 0 1-2.5 2.5H4M7.5 20.5 4 17l3.5-3.5"/>',
    "repeat-one": f'<path {STROKE} d="M4 11V9.5A2.5 2.5 0 0 1 6.5 7H20M16.5 3.5 20 7l-3.5 3.5M20 13v1.5a2.5 2.5 0 0 1-2.5 2.5H4M7.5 20.5 4 17l3.5-3.5"/><path {stroke(1.6)} d="M11.2 10.6 12.4 9.8v4.6"/>',
    "volume": f'<path {FILL} d="M4 9.5v5a1 1 0 0 0 1 1h3l4.3 3.6A1 1 0 0 0 14 18.3V5.7a1 1 0 0 0-1.7-.8L8 8.5H5a1 1 0 0 0-1 1z"/><path {STROKE} d="M17 9a4 4 0 0 1 0 6M19.5 6.5a7.5 7.5 0 0 1 0 11"/>',
    "volume-mute": f'<path {FILL} d="M4 9.5v5a1 1 0 0 0 1 1h3l4.3 3.6A1 1 0 0 0 14 18.3V5.7a1 1 0 0 0-1.7-.8L8 8.5H5a1 1 0 0 0-1 1z"/><path {STROKE} d="M17 9.5l5 5M22 9.5l-5 5"/>',
    # --- Navigation ---
    "home": f'<path {STROKE} d="M4 10.5 12 4l8 6.5V19a1 1 0 0 1-1 1h-4.5v-5.5h-5V20H5a1 1 0 0 1-1-1z"/>',
    "explore": f'<circle {STROKE} cx="12" cy="12" r="8.5"/><path {FILL} d="m15.8 8.2-2.2 5.4-5.4 2.2 2.2-5.4z"/>',
    "library": f'<path {STROKE} d="M5 4v16M9.5 4v16M14 5.2l4.6 14.2"/>',
    "search": f'<circle {STROKE} cx="10.5" cy="10.5" r="6"/><path {STROKE} d="m15 15 5 5"/>',
    "history": f'<path {STROKE} d="M4.5 12a7.5 7.5 0 1 0 2.2-5.3M4.5 4v3.5H8M12 8v4.2l2.8 1.8"/>',
    "settings": f'<circle {STROKE} cx="12" cy="12" r="3"/><path {STROKE} d="M12 3v2.2M12 18.8V21M3 12h2.2M18.8 12H21M5.6 5.6l1.6 1.6M16.8 16.8l1.6 1.6M5.6 18.4l1.6-1.6M16.8 7.2l1.6-1.6"/>',
    "arrow-back": f'<path {STROKE} d="M19 12H5M11 6l-6 6 6 6"/>',
    "arrow-forward": f'<path {STROKE} d="M5 12h14M13 6l6 6-6 6"/>',
    "chevron-right": f'<path {STROKE} d="m9 6 6 6-6 6"/>',
    "chevron-left": f'<path {STROKE} d="m15 6-6 6 6 6"/>',
    "chevron-up": f'<path {STROKE} d="m6 15 6-6 6 6"/>',
    "chevron-down": f'<path {STROKE} d="m6 9 6 6 6-6"/>',
    # --- Actions ---
    "thumb-up": f'<path {STROKE} d="M7.5 10.5V20H4.5v-9.5zM7.5 10.5l3.6-6.2a1.6 1.6 0 0 1 2.9 1.2l-.8 4h5a1.8 1.8 0 0 1 1.8 2.1l-1.2 6.8A2.4 2.4 0 0 1 16.4 20H7.5"/>',
    "thumb-up-filled": f'<path {FILL} d="M3.5 10.5h4v10h-4zM8.5 20.5V10.3l3.7-6.4a2.1 2.1 0 0 1 3.8 1.6l-.6 3h4.3a2.3 2.3 0 0 1 2.3 2.7l-1.3 7.1a2.9 2.9 0 0 1-2.9 2.2z"/>',
    "thumb-down": f'<path {STROKE} d="M16.5 13.5V4h3v9.5zM16.5 13.5l-3.6 6.2a1.6 1.6 0 0 1-2.9-1.2l.8-4H5.8A1.8 1.8 0 0 1 4 12.4l1.2-6.8A2.4 2.4 0 0 1 7.6 4h8.9"/>',
    "thumb-down-filled": f'<path {FILL} d="M20.5 13.5h-4v-10h4zM15.5 3.5v10.2l-3.7 6.4a2.1 2.1 0 0 1-3.8-1.6l.6-3H4.3A2.3 2.3 0 0 1 2 12.8l1.3-7.1A2.9 2.9 0 0 1 6.2 3.5z"/>',
    "more": f'<circle {FILL} cx="12" cy="5.5" r="1.8"/><circle {FILL} cx="12" cy="12" r="1.8"/><circle {FILL} cx="12" cy="18.5" r="1.8"/>',
    "add": f'<path {STROKE} d="M12 5v14M5 12h14"/>',
    "check": f'<path {STROKE} d="m5 12.5 4.5 4.5L19 7.5"/>',
    "close": f'<path {STROKE} d="M6 6l12 12M18 6 6 18"/>',
    "download": f'<path {STROKE} d="M12 4v11M7 10.5l5 5 5-5M5 20h14"/>',
    "downloaded": f'<circle {FILL} cx="12" cy="12" r="9.5"/><path fill="none" stroke="#000" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" d="m7.8 12.3 2.8 2.8 5.6-5.8"/>',
    "queue": f'<path {STROKE} d="M4 6h11M4 11h11M4 16h7"/><path {FILL} d="M15 13.5v6.2a.6.6 0 0 0 .9.5l4.6-3.1a.6.6 0 0 0 0-1l-4.6-3.1a.6.6 0 0 0-.9.5z"/>',
    "lyrics": f'<path {STROKE} d="M4 6.5h10M4 11h10M4 15.5h6"/><circle {STROKE} cx="17.5" cy="16.5" r="2.5"/><path {STROKE} d="M20 16.5V7.5l-2-1"/>',
    "radio": f'<circle {FILL} cx="12" cy="12" r="2.2"/><path {STROKE} d="M8.2 8.2a5.4 5.4 0 0 0 0 7.6M15.8 8.2a5.4 5.4 0 0 1 0 7.6M5.4 5.4a9.3 9.3 0 0 0 0 13.2M18.6 5.4a9.3 9.3 0 0 1 0 13.2"/>',
    "share": f'<path {STROKE} d="M12 15V4M7.5 8.5 12 4l4.5 4.5M5 13v6h14v-6"/>',
    # --- Context menus, settings, errors (7.11/7.12/7.14) ---
    "playlist-add": f'<path {STROKE} d="M4 6.5h11M4 11h11M4 15.5h7M17.5 13.5v7M14 17h7"/>',
    "play-next": f'<path {STROKE} d="M4 17h9M4 12.5h9"/><path {FILL} d="M4 4.8v4.4a.6.6 0 0 0 .9.5l3.4-2.2a.6.6 0 0 0 0-1L4.9 4.3a.6.6 0 0 0-.9.5z"/><path {STROKE} d="M11 7h9M17.5 14v6M14.5 17h6"/>',
    "album": f'<circle {STROKE} cx="12" cy="12" r="8.5"/><circle {STROKE} cx="12" cy="12" r="2.5"/>',
    "person": f'<circle {STROKE} cx="12" cy="8.5" r="3.8"/><path {STROKE} d="M4.5 20a7.5 7.5 0 0 1 15 0"/>',
    "link": f'<path {STROKE} d="M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1"/>',
    "warning": f'<path {STROKE} d="M12 4 2.8 19.5h18.4z"/><path {STROKE} d="M12 10v4.2"/><circle {FILL} cx="12" cy="17" r="1.1"/>',
    "folder": f'<path {STROKE} d="M3.5 7.5A1.5 1.5 0 0 1 5 6h4l2 2h8a1.5 1.5 0 0 1 1.5 1.5v8A1.5 1.5 0 0 1 19 19H5a1.5 1.5 0 0 1-1.5-1.5z"/>',
    "offline": f'<path {STROKE} d="M2.5 9a14 14 0 0 1 5-3.2M21.5 9A14 14 0 0 0 11 5.1M5.5 12.5a9 9 0 0 1 3.4-2.2M18.5 12.5a9 9 0 0 0-4-2.4M9 16a4.6 4.6 0 0 1 4.2-1.2M3 3l18 18"/><circle {FILL} cx="12" cy="19" r="1.4"/>',
    "explicit": f'<rect {FILL} x="3.5" y="3.5" width="17" height="17" rx="3"/><path fill="none" stroke="#000" stroke-width="2.2" stroke-linecap="round" d="M14.5 8h-5v8h5M9.5 12h4.2"/>',
    # --- Window chrome ---
    "window-minimize": f'<path {stroke(1.4)} d="M6 12h12"/>',
    "window-maximize": f'<rect {stroke(1.4)} x="6" y="6" width="12" height="12" rx="1.5"/>',
    "window-restore": f'<rect {stroke(1.4)} x="6" y="8.5" width="9.5" height="9.5" rx="1.5"/><path {stroke(1.4)} d="M9 6.2h7.3A1.7 1.7 0 0 1 18 7.9v7.4"/>',
    "window-close": f'<path {stroke(1.4)} d="M7 7l10 10M17 7 7 17"/>',
    "mini-player": f'<rect {STROKE} x="3.5" y="5" width="17" height="14" rx="2"/><rect {FILL} x="11.5" y="11.5" width="7" height="5.5" rx="1"/>',
    # --- Player UI (7.1 to 7.13) ---
    "speaker": f'<rect {STROKE} x="6" y="3" width="12" height="18" rx="2"/><circle {STROKE} cx="12" cy="14.5" r="3"/><circle {FILL} cx="12" cy="7.5" r="1.2"/>',
    "drag": f'<circle {FILL} cx="9" cy="6" r="1.5"/><circle {FILL} cx="15" cy="6" r="1.5"/><circle {FILL} cx="9" cy="12" r="1.5"/><circle {FILL} cx="15" cy="12" r="1.5"/><circle {FILL} cx="9" cy="18" r="1.5"/><circle {FILL} cx="15" cy="18" r="1.5"/>',
    # --- Lyrics and share cards (8.4 to 8.6) ---
    "remove": f'<path {STROKE} d="M5 12h14"/>',
    "fullscreen": f'<path {STROKE} d="M4 9V5.5A1.5 1.5 0 0 1 5.5 4H9M15 4h3.5A1.5 1.5 0 0 1 20 5.5V9M20 15v3.5a1.5 1.5 0 0 1-1.5 1.5H15M9 20H5.5A1.5 1.5 0 0 1 4 18.5V15"/>',
    "fullscreen-exit": f'<path {STROKE} d="M9 4v3.5A1.5 1.5 0 0 1 7.5 9H4M20 9h-3.5A1.5 1.5 0 0 1 15 7.5V4M15 20v-3.5a1.5 1.5 0 0 1 1.5-1.5H20M4 15h3.5A1.5 1.5 0 0 1 9 16.5V20"/>',
    "text-size": f'<path {STROKE} d="M3.5 18 8 7l4.5 11M5.2 14h5.6M14 18l3.2-7.5 3.3 7.5M15.1 15.6h4.3"/>',
    "image": f'<rect {STROKE} x="3.5" y="4.5" width="17" height="15" rx="2"/><circle {FILL} cx="9" cy="9.5" r="1.6"/><path {STROKE} d="m4 17 5-4.5 3.5 3 3-2.5L20 17"/>',
    "copy": f'<rect {STROKE} x="8.5" y="8.5" width="11" height="11" rx="2"/><path {STROKE} d="M15.5 5.5v-.5A1.5 1.5 0 0 0 14 3.5H5A1.5 1.5 0 0 0 3.5 5v9A1.5 1.5 0 0 0 5 15.5h.5"/>',
    "select": f'<rect {STROKE} x="4" y="4" width="16" height="16" rx="2.5"/><path {STROKE} d="m8 12.3 2.8 2.7L16 9.5"/>',
    # --- Shell (ADR-0152): the sidebar toggle and Appearance (it shared Explore's compass before) ---
    "sidebar": f'<rect {STROKE} x="3.5" y="4.5" width="17" height="15" rx="2.5"/><path {STROKE} d="M9.5 4.5v15"/>',
    "palette": f'<path {STROKE} d="M12 3.5a8.5 8.5 0 0 0 0 17c1.2 0 1.8-.8 1.8-1.7 0-1.3-1.1-1.6-1.1-2.7 0-.9.7-1.6 1.6-1.6h2.2a3.5 3.5 0 0 0 3.5-3.5c0-4.1-3.6-7.5-8-7.5z"/><circle {FILL} cx="7.6" cy="11.2" r="1.3"/><circle {FILL} cx="10.2" cy="7.4" r="1.3"/><circle {FILL} cx="14.6" cy="7.6" r="1.3"/>',
}


def main() -> int:
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "app", "qml", "design", "icons")
    out = os.path.normpath(out)
    os.makedirs(out, exist_ok=True)
    for name, body in ICONS.items():
        svg = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24">{body}</svg>\n'
        with open(os.path.join(out, name + ".svg"), "w", encoding="utf-8", newline="\n") as f:
            f.write(svg)
    print(f"{len(ICONS)} icons -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
