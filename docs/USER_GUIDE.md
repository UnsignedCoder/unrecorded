# Unrecorded user guide

Unrecorded is a desktop app for YouTube Music on Windows. It plays your music with its own player, keeps your library on your PC so it opens and searches instantly, and adds a few things the website doesn't have: listening together with friends (the Jam), moving music between your own devices (Connect), and bringing your library over from Spotify.

This guide is for people who use the app. If you want to build it or change the code, start at the [docs index](README.md).

<p align="center"><img src="images/home.png" width="860" alt="The Unrecorded window: the sidebar on the left, the search box and account button in the title bar, the Home page in the middle and the player bar along the bottom"></p>

The sidebar takes you to the main pages (Home, Explore, Library, History, Liner Notes, Assistant, Jam, Settings and Appearance) and lists your playlists; **Ctrl+B** folds it down to icons. The title bar holds the search box and your account. The player bar sits along the bottom whenever a song is loaded; everything to do with what's playing starts there.

## Contents

- [Installing](#installing)
- [Signing in](#signing-in)
- [Accounts](#accounts)
- [Playing music](#playing-music)
- [Library and search](#library-and-search)
- [Playlists](#playlists)
- [Lyrics and share cards](#lyrics-and-share-cards)
- [The Jam: listening together](#the-jam-listening-together)
- [Connect: your own devices](#connect-your-own-devices)
- [Moving from Spotify, and two-way sync](#moving-from-spotify-and-two-way-sync)
- [AI features](#ai-features)
- [Settings worth knowing](#settings-worth-knowing)
- [Offline and downloads](#offline-and-downloads)
- [Privacy](#privacy)
- [Troubleshooting](#troubleshooting)
- [Uninstalling](#uninstalling)

## Installing

You need Windows 10 (version 2004) or later, 64-bit. Signing in uses the Microsoft Edge WebView2 Runtime, which Windows 11 already has; on Windows 10 it usually arrives with Microsoft Edge.

There are two downloads on the releases page:

| Download | What it is |
|---|---|
| `Unrecorded-1.0.0-setup.exe` | The installer. It installs for your Windows user only, into `%LOCALAPPDATA%\Programs\Unrecorded`, so it doesn't ask for administrator rights. It adds one Start menu shortcut and nothing else. |
| `Unrecorded-1.0.0-portable.zip` | The same app in a zip. Extract it anywhere and run `Unrecorded.exe`. No Start menu entry, nothing registered. |

**Windows SmartScreen will warn you.** The app isn't code-signed (a signing certificate costs money every year), so the first time you run the installer Windows shows "Windows protected your PC". Click **More info**, then **Run anyway**.

If you'd like to check that the file is the one we published, compare it with `SHA256SUMS` from the same release:

```powershell
Get-FileHash .\Unrecorded-1.0.0-setup.exe -Algorithm SHA256
```

The hash it prints should match the line for that file in `SHA256SUMS`. You can also read the source and build it yourself ([docs/BUILD.md](BUILD.md)).

Updates: once a day the app checks GitHub for a newer release and shows a banner if there is one. It never downloads or installs anything by itself. You can turn the check off in **Settings > About**.

## Signing in

<p align="center"><img src="images/settings.png" width="760" alt="The top of Settings while signed out: the AI section, then Account with 'Not signed in' and a Sign in button, then Playback"></p>
<p align="center"><sub>Settings while signed out. The <b>Sign in</b> button here and the one in the title bar open the same sign-in window.</sub></p>

1. Click the account button (**Sign in**) at the right of the title bar.
2. A sign-in window opens with Google's normal sign-in page. Sign in with your Google account there. Unrecorded never sees your password: Google handles it, and the app keeps only the resulting session, encrypted so that only your Windows account on this PC can read it.
3. When the window closes, your library starts syncing. The sidebar shows "Getting your playlists…" while it does.

**Premium and the two players.** With YouTube Music Premium, Unrecorded plays music with its own player: it fetches the audio, decodes it and sends it to your speakers itself. That's what gives you gapless playback, crossfade, loudness levelling and the visualizer.

Without Premium, or when you're not signed in, the app plays through **YouTube's own player** instead, hidden inside the app. It works, but it's the website's player: ads play as they would on the web, and the visualizer can only show an idle animation. The player bar says "Via YouTube's player" when this is happening.

Premium accounts can see that player too, for a while: if YouTube changes something and Unrecorded's own player stops working, the app switches over so your music keeps going, and a banner at the top says "Playing through YouTube's own player: native streaming is unavailable right now." It goes back once a fix is out.

How sign-in works in detail: [engine/AUTH.md](engine/AUTH.md). The fallback player: [engine/FALLBACK_PLAYER.md](engine/FALLBACK_PLAYER.md).

## Accounts

If you use more than one Google account, or a brand account (a YouTube channel you manage), you can switch between them without signing in again.

- **Switching.** Click your picture in the title bar and choose an account, or go to **Settings > Account > Switch account**. Brand accounts appear indented under the Google account they belong to. Each account has its own library copy, queue, last song and listening history on your PC; nothing mixes between them.
- **Adding an account.** Sign in to another Google account in the sign-in window (Google's "Add another account"). It joins the list.
- **Default account.** In **Settings > Switch account**, choose **Set as default** on the account you want the app to open with. It takes effect the next time you start the app. If that account isn't signed in any more, the app opens another one and tells you.
- **Removing an account.** **Remove** (on any account except the one you're using) takes it out of Unrecorded and deletes its files on this PC: its library copy, queue, listening history and cached pages. You can bring it back later from "Removed from Unrecorded" with **Add back**.

**What Google's shared session means.** Google signs all your accounts in together, as one session, and has no way to sign out just one of them. So removing an account hides it from Unrecorded and deletes its data here, but Google still counts it as signed in inside the app's session. If you want it fully gone, use **Sign out** (which signs out every account and deletes the sign-in data on this PC) and then sign back in with only the accounts you want.

## Playing music

### The player bar

Left to right:

- **The song:** cover art (click it to open Now Playing), title, artists and album (each is a link), and like and dislike.
- **The controls:** shuffle, previous, play or pause, next, repeat, and the seek bar. Hover the seek bar to see the time under the pointer; the lighter part shows how much is already loaded.
- **The right side:** mute and volume (the mouse wheel moves it in 5% steps), the output device, the Jam button, the devices button for Connect, the queue, the mini player, and the expand button.

### Queue, Now Playing and full-screen lyrics

<p align="center"><img src="images/now-playing.png" width="860" alt="Now Playing: the cover art on the left over a blurred cover background, the Lyrics tab on the right with the current words lit up"></p>
<p align="center"><sub>Now Playing on the <b>Lyrics</b> tab, with the cover art as the background (the two buttons at the top left switch between visualizer and cover).</sub></p>

- **Queue** (Ctrl+Shift+Q): a drawer on the right. Drag songs by their handle to reorder, remove them, or double-click one to play it. "Playing from…" takes you back to the album or playlist. **Clear** removes everything after the current song; **Save** turns the queue into a new private playlist.
- **Now Playing** (Ctrl+Shift+N, or click the cover): slides up over the window with three tabs: **Up next**, **Lyrics** and **Related** (more music like this song). Esc closes it.
- **Full-screen lyrics** (F11 while Now Playing is open): the lyrics panel grows into a card in the middle of the screen, the window goes full screen, and a slim player sits under the card. It fades away after three seconds without mouse movement and comes back when you move the mouse or press a key. Esc or F11 leaves.

<p align="center"><img src="images/lyrics-fullscreen.png" width="860" alt="Full-screen lyrics: a large lyrics card over the blurred cover, with the slim player underneath"></p>

### Background: visualizer or cover art

Behind Now Playing and full-screen lyrics you can show either a **visualizer** that moves with the music or the **cover art**, blurred. Switch it with the button in the full-screen player, or in **Settings > Visualizer**, which also has the style (Aurora, Mirrored bars, Radial, Waves), the intensity, and a switch to show the visualizer behind the whole app. With YouTube's own player the visualizer has no audio to react to, so it plays a gentle idle animation instead.

### Mini player

Ctrl+Shift+M (or the mini player button) opens a small window that stays on top of everything: cover, title, controls and seek bar. Drag it anywhere; it remembers where you left it. The arrow goes back to the full window.

<p align="center"><img src="images/mini-player.png" width="380" alt="The mini player: cover, title, artist, previous, play and next, and the seek bar"></p>

### Output device and sound

The speaker button next to the volume picks where sound goes ("System default" or any of your devices), and switching happens straight away without losing your place. **Settings > Playback** has the rest: audio quality, crossfade (up to 12 seconds), loudness levelling so songs play at a similar volume, and exclusive mode.

**Gapless and crossfade.** With **Gapless playback** on, the next song in your queue starts the instant the current one ends, so live albums and DJ mixes run straight through. **Crossfade** (0 to 12 seconds) instead fades the end of one song into the start of the next. A fade is never longer than half of the shorter song. The next song is whatever comes next in the queue: the same song again with Repeat One, the first one again at the end with Repeat All, and nothing at the end with repeat off. Shuffle plays the queue in the shuffled order you see in it. A short while before the end, the app loads the next song ahead of time. If you change the queue before the fade starts, it uses the new next song; if loading fails, the next song just starts a moment after this one ends. Both settings need Unrecorded's own player: with YouTube's player songs change with a short gap and no fade. During a Jam both are off, so everyone in the room changes song at the same moment.

### Windows: media keys, tray and taskbar

- **Media keys** and the Windows media overlay work, with the song's title and art.
- **Taskbar:** hover the taskbar button for previous, play/pause and next; the button also shows the song's progress.
- **Tray:** the tray icon has playback controls. Turn on **Settings > Windows > Close to tray** to keep the music going when you close the window.
- **Global shortcuts:** in **Settings > Windows** you can give play/pause, next, previous, like and show/hide your own key combinations that work even when the app isn't in front.
- **Also in Settings > Windows:** start with Windows, keep the PC awake while music plays, a notification when the song changes, and showing what you listen to on Discord (the song, artist, album cover and time, with a "Play on YouTube Music" button for your friends). It works as soon as you turn it on; pasting your own Discord application id is optional.

### Your last song is waiting

When you open the app, the song you were listening to is already in the player, paused where you stopped. Nothing loads and nothing is reported to YouTube until you press play. Each account remembers its own.

More about the player: [ui/QT_UI.md](ui/QT_UI.md) "Player bar, Now Playing, queue and mini player", [engine/AUDIO_PIPELINE.md](engine/AUDIO_PIPELINE.md), [engine/QUEUE_AND_RADIO.md](engine/QUEUE_AND_RADIO.md).

## Library and search

Your library (liked songs, playlists, albums, artists and subscriptions) is copied to your PC and kept up to date. It syncs when you sign in, when you come back to the window after a while, on a schedule (**Settings > General > Sync the library**), and whenever you press F5. Pages you've opened before appear at once from your PC and refresh quietly in the background.

- **Library page:** tabs for Playlists, Songs, Albums, Artists and Subscriptions. The filter box narrows the list as you type. **Settings > General > Library opens on** picks the tab it starts on.
- **Search:** type in the title-bar box. Suggestions include up to four matches from your own library. On the results page, switch between **YouTube Music** (everything) and **Your library** (instant, works offline), and use the chips (Songs, Albums, Artists, …) to narrow it down.
- **Paste a link:** paste a YouTube or YouTube Music link into the search box and press Enter to open it.
- **History:** every song you play, grouped by day, kept on your PC. Remove single plays or clear it.
- **Home and Explore:** YouTube Music's recommendations, new releases, charts and moods.

<table>
  <tr>
    <td width="50%"><img src="images/search.png" alt="Search results for Daft Punk: the top result, albums and artists, with chips to narrow the results and the YouTube Music / Your library switch"></td>
    <td width="50%"><img src="images/explore.png" alt="Explore: new albums and singles, and a grid of moods and genres"></td>
  </tr>
  <tr>
    <td align="center"><sub>Search results, with the chips and the <b>YouTube Music</b> / <b>Your library</b> switch</sub></td>
    <td align="center"><sub>Explore: new releases, charts, moods and genres</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="images/artist.png" alt="An artist page: picture, description, Shuffle, Mix and Subscribe, top songs and albums"></td>
    <td width="50%"><img src="images/charts.png" alt="Charts with the country picker set to Global: video charts and top artists"></td>
  </tr>
  <tr>
    <td align="center"><sub>An artist page</sub></td>
    <td align="center"><sub>Charts, with a country picker</sub></td>
  </tr>
</table>

Right-click any song or card (or press its "more" button) for the menu: play next, add to queue, start radio, add to playlist, like, download, go to album or artist, copy link.

How sync and local search work: [engine/LIBRARY_AND_SEARCH.md](engine/LIBRARY_AND_SEARCH.md).

## Playlists

<p align="center"><img src="images/playlist.png" width="760" alt="A playlist page: cover, title, song count and length, Play, Shuffle, Radio and Download, and the song list"></p>

- **Add to a playlist:** right-click a song and choose **Add to playlist…**, then pick one, or make a **New playlist** (private) with the song in it.
- **Remove from a playlist:** in a playlist you own, right-click a song and choose **Remove from this playlist** (or press **Edit** and use the ✕ on each row).
- **Duplicates:** if the song is already in that playlist, the app asks first: **Add anyway** or **Cancel**. When you add several songs and some are already there, it offers **Add only the new ones**.
- **Reorder your own playlists:** on a playlist you made, press **Edit** and drag songs by their handle. The change is saved to your account straight away; if YouTube Music refuses it, the song slides back and a message says why. Typing in the filter turns dragging off (it would be unclear where a song lands). The up and down arrows do the same from the keyboard.
- **Save the queue:** **Save** in the queue drawer makes a private playlist from it.

## Lyrics and share cards

The **Lyrics** tab in Now Playing shows synced lyrics when there are any: the current line lights up and the view follows the song. Click a line to jump there. If the timing is off, use the sync nudge in the toolbar. You can also change the text size.

Lyrics come from YouTube Music first. If it has none, you can let the app look on LRCLIB (**Settings > Playback**: this sends the song's title and artist to lrclib.net).

**Share cards.** Press the share button, pick the lines you want (click one line, then the lines next to it, or Shift+click to fill a range), and press **Create card**. Choose a style (blurred art, palette, solid colour, minimal dark or light, mesh), a size (square, 4:5, or 9:16 for stories), and whether to show the Unrecorded mark (as text, an icon or both). Square and 4:5 cards can sit on a full story background so they fill a phone screen. Then **Save PNG**, **Copy image** (to the clipboard) or **Share…** (the Windows share window). Long selections can become a tall card or several pages.

<p align="center"><img src="images/lyrics-share-card.png" width="760" alt="The share card editor: a square lyric card on a story background, with the style, size, story background and Unrecorded mark options and the Save PNG, Copy image and Share buttons"></p>

Details: [engine/LYRICS.md](engine/LYRICS.md).

## The Jam: listening together

A Jam is a room where everyone hears the same song at the same moment, each on their own YouTube Music account. Anyone can add songs, chat and react; the host controls playback.

<p align="center"><img src="images/jam.png" width="860" alt="The Jam page with Start a Jam and Join a Jam, and the Start a Jam panel opened from the player bar"></p>
<p align="center"><sub>The Jam page in the sidebar, and the panel from the Jam button in the player bar.</sub></p>

The host starts a Jam and sends its link to friends by whatever chat app you use. When a friend joins, their app first asks the Jam server to prove it's the genuine Unrecorded server and shows **Verified**. After that the server keeps everyone in time with the host, and each computer plays the music from its own account.

**Starting one.** Press the **Jam** button in the player bar (it's also in the full-screen player). Give the room a name if you like, choose whether to **begin with this song**, and press **Start**. Then **Copy link** and send it to your friends. The link looks like `unrecorded://jam/…`.

**Joining one.** Open **Jam** in the sidebar, paste the link and press **Join**. If you click a Jam link somewhere else, Unrecorded opens with the link filled in but doesn't join until you press **Join** ("You opened a Jam link. Join only if you know who shared it.").

**In the room:**

- **Adding songs:** anyone can add from any page: right-click a song and choose **Add to Jam**. The queue shows who added each song.
- **Host controls:** play, pause and skip for everyone, remove songs from the queue, remove a person, **Make host** to hand the room to someone else, and **New link** (the old link stops working for anyone new; people already in can still reconnect).
- **Reactions and chat:** tap an emoji to send a reaction that floats across everyone's screen. The chat button opens a plain-text chat.
- **People:** the list shows names and pictures as each person set them. They're not checked against real accounts, so treat them like a nickname.
- **Region limits:** if a song isn't available where you are, your app mutes it and stays in step; the others keep listening.
- **Backup player:** if you're on YouTube's own player, the room shows "Basic sync (backup player)": you'll stay in time, but by jumping rather than smoothly adjusting.

**Which server.** A Jam needs a small server to pass messages between the people in it. Unrecorded has two built in, in Europe and the US. **Settings > General > Jam server** is set to **Auto**, which uses whichever answers faster; a link from a friend on the other server still works.

**Your own server.** Anyone can run a Jam server (the steps are in [jam/JAM_OPERATIONS.md](jam/JAM_OPERATIONS.md)). To use one, choose **Custom server**, enter its address (`https://` or `wss://`) and, if the person running it gives you its **server key**, paste that into **Server key**. With a key, Unrecorded checks the server's signature before sending your name or anything else, and refuses a server that can't prove it. Without one, the Jam page shows "Unverified server" and only the server's web certificate is checked. Everyone in a Jam has to use the same server.

How the Jam stays in sync: [jam/JAM_CLIENT_SYNC.md](jam/JAM_CLIENT_SYNC.md). The protocol: [jam/JAM_PROTOCOL.md](jam/JAM_PROTOCOL.md).

## Connect: your own devices

Connect links your own computers (and your phone) so you can see what each one is playing, move the music from one to another without a gap, and control whichever one is playing from any of them.

Say music plays on your desk PC and you pick "Play on Laptop" on your phone. The request, and then the song, queue and position, travel through the server as sealed messages that the server can't open. The laptop starts at exactly that point with its own YouTube Music sign-in, and the desk PC fades out and shows "Playing on Laptop".

<p align="center"><img src="images/connect.png" width="760" alt="The Devices panel from the player bar, showing Add a device with a QR code and a pairing code that works once for two minutes"></p>
<p align="center"><sub><b>Add a device</b> in the Devices panel: a one-time code and a QR code for your phone.</sub></p>

**Pairing a device.**

1. On a computer, press the **devices** button in the player bar (next to the Jam button) and choose **Add a device**. It shows a code like `ABCD-1234` and a QR code, good for two minutes.
2. On the other computer, open the same panel and type the code into **Join with a code**. On a phone, scan the QR code: it opens the phone remote in your browser with the code filled in.
3. Both screens then show the same six-digit check number. If they match, approve on the computer that showed the code.

**Using it.**

- In the devices panel, **Play here** brings the music to this computer and **Play there** sends it to another. Each row has small play and next buttons too.
- While another computer plays, your player bar shows "Playing on …" with that device's song, and the play controls, seek bar and volume act on that device. **Play here** pulls the music back.
- **Phone remote:** works in the phone's browser (recent Chrome, Safari or Firefox) with the device list, play controls, seek, volume, "Play on" and the queue. The phone controls your computers; it doesn't play music itself yet.
- **Removing a device:** the remove button on its row cuts it off at once. Other devices that are online carry on; one that was offline will need pairing again.

Each computer plays with its own YouTube Music sign-in, and nothing about your account is shared between devices. Details: [jam/CONNECT.md](jam/CONNECT.md).

## Moving from Spotify, and two-way sync

Unrecorded can bring your Spotify library over: Liked Songs become YouTube Music likes, playlists become new private playlists, saved albums are added to your library and followed artists become subscriptions. Each part is optional. There is no song limit and nothing to pay. Open it from **Settings > General > Migrate from Spotify**, or with **Migrate from Spotify** at the top of the Library page.

<p align="center"><img src="images/migrate.png" width="760" alt="The Migrate and sync page: the Connect Spotify guide with six numbered steps, the redirect address with a Copy button, and the Client ID field"></p>
<p align="center"><sub>The Migrate &amp; sync page, with its step-by-step guide to connecting Spotify.</sub></p>

Songs leave Spotify one at a time and are looked up on YouTube Music. A sure match goes straight into your library. A song the app isn't sure about waits in the **review list**, and only goes across after you pick the right version. The pace is about 1,000 songs an hour, to keep your YouTube Music account safe, so a big library takes a few hours. It runs in the background; you can pause, resume or cancel, and it picks up again after a restart.

### Two ways to read your Spotify library

**Option 1: Connect Spotify (needed for two-way sync).** Spotify only lets apps read your library through a "developer app" that you create yourself. The migrate page walks you through it step by step:

1. Open the [Spotify developer dashboard](https://developer.spotify.com/dashboard), log in and accept Spotify's developer terms.
2. **Create app.** The name and description can be anything; the website can stay empty.
3. Under **Redirect URIs**, add exactly `http://127.0.0.1:43821/callback` (the page has a copy button).
4. Tick **Web API**, accept the terms, **Save**.
5. Open the app's **Settings** and copy the **Client ID** (not the secret).
6. Paste it on the migrate page and press **Save and test the connection**. Your browser opens to let you approve it.

Spotify's rules: a new developer app is in "development mode", which works only for its owner and a few people the owner adds, and **the owner needs Spotify Premium**. That's why everyone makes their own.

**Option 2: Spotify's data export (no Premium, no developer app).** On Spotify's [privacy page](https://www.spotify.com/account/privacy/), request **Download your data** with **Account data** ticked. Spotify emails you a zip, which can take up to five days. Extract it, then on the migrate page press **Choose folder…** and pick the extracted folder. This works for moving your library once; it can't do sync.

### Two-way sync

Sync keeps chosen pairs (for example Spotify Liked Songs with YouTube Music Liked Songs, or a playlist with a playlist) matching on both sides: add or remove a song on one side and the app does the same on the other.

- **Off by default.** Nothing syncs until you set up a pair and confirm it.
- **Source of truth.** When you first link a pair, you decide which side wins: Spotify, YouTube Music, or **Keep both** (everything from both sides, nothing removed).
- **Preview first.** You see the exact adds and removals before anything is written, and removals need an extra tick ("I understand N songs will be removed"). If either side changed since the preview, the app asks you to preview again.
- **Every 15 minutes.** Once a pair is on, the app compares both sides every 15 minutes while it runs and applies the difference.
- **Safety guards.** A sync that would remove many songs (more than 25, or more than 10% of a pair), or that sees one side as empty, stops and waits for you to **Apply** or **Don't**. If either side could only be read partly, nothing is written that round. If you switch to a different YouTube Music or Spotify account, sync pauses rather than mixing them up.
- **Undo.** Before any sync that removes songs, both sides are saved on your PC; **Undo last sync** puts back what the last sync changed.
- **Only in the app.** Sync runs while Unrecorded is open (window or tray). It never runs on our servers or anywhere else.

Details: [engine/MIGRATION.md](engine/MIGRATION.md).

## AI features

Both AI features are off until you turn them on.

### Let an AI app use your music (MCP)

<p align="center"><img src="images/ai-mcp.png" width="760" alt="The AI and MCP page: AI access switches (all off except keeping AI sessions out of recommendations), Disconnect all AI, and the empty Paired AI apps and AI activity lists"></p>

**Settings > AI > AI and MCP** lets an AI app on this computer, such as Claude Desktop or Claude Code, read your listening stats and queue, search YouTube Music and add songs to your queue. The setup section gives you the exact text to paste into the AI app.

- **Pairing:** the first time an AI app connects, Unrecorded asks you whether to allow it.
- **Every change needs your OK.** When the AI wants to change your queue, a dialog shows exactly which songs and how the queue will look afterwards, worked out by Unrecorded rather than taken from the AI's description. **Deny** is the default button. You can give an app a small allowance ("may add up to 30 songs in 15 minutes without asking") for adding songs only.
- **Activity:** every AI request is listed on that page, with **Undo** for changes.
- **Options:** keep AI-queued songs from shaping your YouTube Music recommendations (on by default), leave them out of your stats, and choose whether AI apps may see your playlist names.
- **Disconnect all AI** closes every connection, forgets every paired app and turns access off.
- In a Jam, guests' AI apps can't change anything; the host is always asked, with a warning that it affects everyone.

### Built-in assistant (optional)

**Assistant** in the sidebar is a chat you can ask about your music ("what did I play most this month?", "queue something like this"). It uses an AI provider you choose with your own API key (Anthropic, OpenAI or OpenRouter), or a model running on your own computer through Ollama or LM Studio, in which case nothing leaves your PC. Your key is stored encrypted and never shown again. Before the first message the app shows what will be sent and asks you to allow it, and it stops at spending limits you set (by default $1 per session and $10 per month). It goes through the same approval dialog as AI apps for any change.

**Liner Notes** in the sidebar turns your listening history into a set of cards about your year (top songs and artists, streaks, your busiest day) that you can save or share.

Details: [ai/AI_AND_MCP.md](ai/AI_AND_MCP.md).

## Settings worth knowing

| Where | What |
|---|---|
| **Settings > Developer > Tooltip delay** | How long you hover before a tooltip appears (0 to 2 seconds). The little "i" buttons next to settings explain them. |
| **Settings > General > Library opens on** | Which Library tab opens first. **Start on** picks the page the app opens on (Home, Explore or Library). |
| **Settings > General > Themes and skins**, or **Appearance** in the sidebar | Built-in themes (Default Dark, AMOLED, Nord, Catppuccin Mocha and the light Daylight), an option to follow Windows' light or dark mode, a live colour editor to make your own, and importing a `.ytmtheme` file someone shared. **Skins** change the layout itself; because a skin is code, the app asks before using one for the first time. |
| **Settings > Motion and layout** | Turn animations off or change their speed. The app also follows Windows' "Animation effects" setting. |
| **Settings > Playback** | Quality, crossfade, loudness levelling, output device, LRCLIB lyrics. |
| **Settings > Storage** | How much space the music cache may use, **Clear cache** (downloads are kept), and your downloads. |
| **Settings > Windows** | Close to tray, start with Windows, keep awake, song-change notifications, global shortcuts, Discord, and opening `unrecorded://` links with this app. |
| **Settings > Logs** | Open the log folder, or **Save diagnostic bundle** for a bug report (personal details are removed from it). |

Handy keys: **Ctrl+B** collapses the sidebar, **F5** syncs the library, **Space** plays and pauses, **Ctrl+Shift+N** Now Playing, **Ctrl+Shift+Q** queue, **Ctrl+Shift+M** mini player, **F11** full-screen lyrics. Middle-click a page to scroll it by moving the mouse. The full list is in **Settings > Keyboard shortcuts**.

<p align="center"><img src="images/themes.png" width="760" alt="The Appearance page with Catppuccin Mocha in use: the four built-in themes, the Skins section and the colour editor"></p>
<p align="center"><sub><b>Appearance</b> with Catppuccin Mocha applied. Every colour can be edited live and saved as your own theme.</sub></p>

Themes and skins in depth: [ui/THEMING_AND_SKINS.md](ui/THEMING_AND_SKINS.md).

## Offline and downloads

- **Downloading:** right-click a song and choose **Download**. Downloaded songs play without a connection, and the player bar says "Downloaded". Manage them in **Settings > Storage**. A download that was interrupted continues where it stopped, also after a restart.
- **The cache:** songs you've played are kept for a while so they start instantly next time. The cache stays within the size you set, and **Clear cache** empties it without touching downloads.
- **Encrypted:** downloads and cached music are stored encrypted on your PC. They play only in Unrecorded on this PC; they aren't music files you can copy elsewhere.
- **Offline:** without a connection, your library and history still open from your PC. Downloaded and cached songs play; songs that need the internet are greyed out.

Details: [engine/CACHE_AND_ENCRYPTION.md](engine/CACHE_AND_ENCRYPTION.md).

## Privacy

Unrecorded has no account of its own, no analytics and no tracking. **Nothing is sent to us.** The app talks to YouTube Music directly, as your browser would.

**What's stored on your PC:**

| Folder | What's in it |
|---|---|
| `%APPDATA%\Unrecorded` | Settings, your sign-in session (encrypted so only your Windows account on this PC can read it), each account's library copy, queue and listening history, your themes and skins |
| `%LOCALAPPDATA%\Unrecorded` | The encrypted music cache and downloads, cover art and lyrics caches, cached pages, logs (passwords, cookies and tokens are removed from them), and the sign-in window's data |
| `%LOCALAPPDATA%\Programs\Unrecorded` | The app itself (installer only) |

**Who else the app talks to, and only when you use the feature:**

| Service | When | What it gets |
|---|---|---|
| YouTube Music | always | what the website would get from you |
| GitHub | once a day, unless you turn the update check off | a request for the latest release number |
| LRCLIB | only if you turn it on | the song's title and artist |
| Jam server | while you're in a Jam | what the room needs: the name and picture you show, the songs in the room, its queue, chat and reactions. It keeps them in memory only, never on disk, and forgets them when the room ends |
| Connect server | while Connect is set up | which of your devices are online, and sealed messages between them that it can't read. It never sees device names, what's playing or your queue |
| Spotify | only if you use migration or sync | the access you approve in your browser |
| Your AI provider | only if you set up the assistant | what the disclosure screen shows you before you allow it |
| Discord | only if you turn it on | the song title, artist, album, cover link, song link and time, sent to the Discord app on your PC |

Listening history and stats never leave your PC unless you let an AI app or the assistant read them. Security details: [SECURITY.md](SECURITY.md).

## Troubleshooting

**"Update Microsoft Edge WebView2 to sign in."** Signing in and YouTube's own player need the Microsoft Edge WebView2 Runtime at a version that fixes security problems known to be exploited. Update it through Windows Update, or open Microsoft Edge and go to **Settings > About Microsoft Edge**, then try again. If it's missing entirely, install the "Evergreen" runtime from Microsoft's WebView2 download page.

**A banner says "Playing through YouTube's own player".** YouTube changed something and Unrecorded's own player can't play right now, so the app switched to YouTube's player to keep the music going. You don't need to do anything. It goes back after an update fixes it. If you don't have Premium, this is normal and there's no banner.

**The Jam says "Couldn't verify the Jam server. It may have moved or been replaced, so nothing was sent."** The server didn't prove it's the one your app expects, so Unrecorded refused it before sending anything. With **Auto**, the app tries the other built-in server; if both fail, check for an app update. With a custom server, check the address and the **Server key** with whoever runs it (a key changes if the server was rebuilt).

**"No Jam server yet".** You've chosen **Custom server** without an address. Add one in **Settings > General > Jam server**, or switch back to **Auto**.

**A song is greyed out with "Not available in your region".** YouTube doesn't allow it where you are; the app skips it.

**Something else.** **Settings > Logs > Save diagnostic bundle** makes a zip with the logs and crash reports, with personal details removed. Attach it to an issue on GitHub.

Deeper (for developers): [TROUBLESHOOTING.md](TROUBLESHOOTING.md).

## Uninstalling

Use **Settings > Apps > Installed apps** in Windows, find **Unrecorded** and choose **Uninstall**. It removes the app, its Start menu shortcut, and the start-with-Windows and `unrecorded://` entries if this copy set them.

At the end it asks **"Also delete your Unrecorded data on this PC?"**

- **No** (the default) keeps your settings, sign-in, library copies, history, downloads and themes, so reinstalling picks up where you left off.
- **Yes** deletes `%APPDATA%\Unrecorded` and `%LOCALAPPDATA%\Unrecorded` as well.

For a full clean-up, use **Sign out** in Settings first: that also clears Google's sign-in data from the app. For the portable zip, close the app, delete the folder, and delete the two data folders above yourself if you want them gone.
