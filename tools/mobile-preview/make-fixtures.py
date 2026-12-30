# Writes tests/fixtures/mobile/pages.json: made-up shelf pages, search results and suggestions for
# the phone preview and the QML tests (ADR-0300). Our own invented names; no YouTube data.
#   python tools/mobile-preview/make-fixtures.py tests/fixtures/mobile/pages.json
import json, sys
artists = ["Ivy Marlowe","The Lowlights","Ottilie & the Fog","Juno Reyes","Benedikt Saar","Mara Quill","Sable & Pine","Kito Amano","Rue Delacroix","North of Nowhere","Felix Varga","Amaya Lund"]
songs = ["Paper Lanterns","Northbound Static","Glasshouse","A Slow Year (Live at the Old Mill)","Copper Sun","Night Swim","Harbour Lights","Low Tide","Velvet Hours","Salt & Signal","Quiet Machines","Lantern Season","Blue Hour Drive","Orchard","Satellite Hearts","Undertow","Golden Static","Neon Rain","Cartographer","Paper Moon Motel","Small Hours","Wildflower Radio","Afterglow Avenue","Seventeen Summers"]
albums = ["Harbour Lights","Copper Sun","Static Bloom","Low Tide Radio","Night Swim","Field Recordings","Glass Orchard","Small Hours","Northbound","Velvet Machines"]
def aid(i): return "UCpv" + f"{i:018d}"
def artist(i): i%=len(artists); return {"id": aid(i), "name": artists[i]}
def track(i, extra_artist=None):
    a=[artist(i*5+1)]
    if extra_artist is not None: a.append(artist(extra_artist))
    secs = 150 + (i*37)%180
    al = i % len(albums)
    return {"video_id": f"pvSong{i:05d}", "title": songs[i%len(songs)], "artists": a, "album": {"id": f"MPREb_pv{al:04d}", "name": albums[al]},
            "duration_seconds": secs, "duration_label": f"{secs//60}:{secs%60:02d}", "explicit": i%7==3, "thumbnail_url": "", "set_video_id": "",
            "like_status": "indifferent", "is_available": True, "feedback_tokens": {"add":"","remove":"","history_remove":""}}
def card(kind, title, subtitle, i, **kw):
    c = {"kind": kind, "title": title, "subtitle": subtitle, "browse_id": "", "browse_params": "", "video_id": "", "playlist_id": "",
         "thumbnail_url": "", "artists": [], "year": "", "explicit": False}
    if kind in ("album","single"): c["browse_id"]=f"MPREb_pv{i:04d}"; c["artists"]=[artist(i*3)]; c["year"]="2026"
    if kind=="playlist": c["browse_id"]=f"VLPLpv{i:08d}"; c["playlist_id"]=f"PLpv{i:08d}"
    if kind=="artist": c["browse_id"]=aid(i)
    if kind=="video": c["video_id"]=f"pvVide{i:05d}"; c["artists"]=[artist(i)]
    c.update(kw); return c
def album(i):
    a=artist(i*3)["name"]; k = "single" if i%4==3 else "album"
    return card(k, albums[i%len(albums)], f"{'Single' if k=='single' else 'Album'} • {a} • 2026", i)
def playlist(i, title, sub): return card("playlist", title, sub, i)
def art(i, listeners): return card("artist", artists[i%len(artists)], f"Artist • {listeners} monthly audience", i)
def video(i): a=artists[i%len(artists)]; return card("video", songs[(i*3+2)%len(songs)] + " (Official Video)", f"Video • {a} • {(i*137)%900+12}K views", i)
def mood(i, title, params, browse="FEmusic_moods_and_genres_category"): return card("mood", title, "", i, browse_id=browse, browse_params=params)
def shelf(title, cards=None, tracks=None, more="", more_params="", strap=""):
    return {"title": title, "strapline": strap, "more_browse_id": more, "more_browse_params": more_params, "cards": cards or [], "tracks": tracks or [], "continuation": ""}
def page(shelves, chips=None, cont="", title="", countries=None, country=""):
    return {"title": title, "shelves": shelves, "chips": [{"label":l,"params":p} for l,p in (chips or [])], "continuation": cont,
            "countries": [{"name":n,"code":c} for n,c in (countries or [])], "country": country}
moods = ["Relax","Energise","Focus","Workout","Commute","Sleep","Party","Romance","Feel good","Sad"]
genres = ["Indie & alternative","Folk & acoustic","Jazz","Electronic","Hip-hop","Classical","Soul","Rock"]
home_chips = [(m, "pvchip-" + m.lower().replace(" ","-")) for m in moods[:8]]
listen_again = [album(0), playlist(1, "Low Tide Radio", "Playlist • 48 songs"), album(2), art(3,"2.4M"), album(5), playlist(6, "Late night", "Playlist • You • 31 songs"), album(7), album(9)]
mixed = [playlist(10+i, t, s) for i,(t,s) in enumerate([("My Supermix","Ivy Marlowe, Juno Reyes, The Lowlights and more"),("Discover Mix","New music picked for you"),("Morning Mix","Kito Amano, Mara Quill and more"),("Deep Focus Mix","Instrumental and quiet"),("Drive Mix","Rue Delacroix, Sable & Pine and more")])]
home = page([
    shelf("Quick picks", tracks=[track(i, (i+4) if i%5==2 else None) for i in range(16)], strap="Start radio from a song"),
    shelf("Listen again", cards=listen_again, strap="Alex"),
    shelf("Mixed for you", cards=mixed),
    shelf("New albums & singles", cards=[album(i) for i in range(10)], more="FEmusic_new_releases_albums"),
    shelf("Artists you might like", cards=[art(i, f"{(i*317)%900+40}K") for i in range(4,12)]),
], chips=home_chips, cont="pv-home-2")
home2 = page([
    shelf("Recommended music videos", cards=[video(i) for i in range(8)]),
    shelf("Throwback jams", cards=[playlist(30+i, t, "Playlist • Unrecorded picks") for i,t in enumerate(["Back to 2010","Summer of 2016","Indie classics","Road trip singalongs"])]),
    shelf("From the community", cards=[playlist(40+i, t, f"Playlist • {artists[i]} fans") for i,t in enumerate(["Rainy window","Kitchen dancing","Sunday slow","Night bus"])]),
])
relax = page([
    shelf("Relaxing picks", tracks=[track(i) for i in range(20, 28)]),
    shelf("Calm playlists", cards=[playlist(50+i, t, "Playlist • Unrecorded picks") for i,t in enumerate(["Slow mornings","Soft rain","Quiet hours","Afternoon tea","Low light"])]),
    shelf("Mixed for you", cards=mixed),
], chips=home_chips)
explore = page([
    shelf("", cards=[mood(0,"New releases","",browse="FEmusic_new_releases"), mood(1,"Charts","",browse="FEmusic_charts"), mood(2,"Moods & genres","",browse="FEmusic_moods_and_genres")]),
    shelf("New albums & singles", cards=[album(i) for i in range(3,10)], more="FEmusic_new_releases_albums"),
    shelf("Moods & genres", cards=[mood(10+i, m, "pvmood-%d" % i) for i,m in enumerate(moods+genres[:2])], more="FEmusic_moods_and_genres"),
    shelf("Trending", tracks=[track(i) for i in range(4, 14)], more="VLPLpvtrending"),
    shelf("New music videos", cards=[video(i) for i in range(3, 10)]),
], cont="")
moods_page = page([
    shelf("Moods & moments", cards=[mood(10+i, m, "pvmood-%d" % i) for i,m in enumerate(moods)]),
    shelf("Genres", cards=[mood(30+i, g, "pvgenre-%d" % i) for i,g in enumerate(genres)]),
], title="Moods & genres")
generic = page([
    shelf("Featured playlists", cards=[playlist(60+i, t, "Playlist • Unrecorded picks") for i,t in enumerate(["Front porch","Golden hour","Lights low","Long walk home","Open road","Paper planes"])]),
    shelf("Songs to start with", tracks=[track(i) for i in range(8, 16)]),
    shelf("Community playlists", cards=[playlist(70+i, t, f"Playlist • {artists[(i+2)%12]} fans") for i,t in enumerate(["Hidden gems","Late bloomers","Soft focus","Window seat"])]),
])
countries = [("Global","ZZ"),("Germany","DE"),("Japan","JP"),("United Kingdom","GB"),("United States","US")]
def charts(offset, code):
    return page([
        shelf("Top songs", tracks=[track((i+offset)%24) for i in range(20)], more="VLPLpvtop" + code),
        shelf("Top artists", cards=[art((i+offset)%12, f"{(i*517)%900+90}K") for i in range(10)]),
        shelf("Trending", tracks=[track((i*5+offset)%24) for i in range(8)]),
        shelf("Top music videos", cards=[video(i+offset) for i in range(6)]),
    ], countries=countries, country=code)
search_chips = [("Songs","pvsearch-songs"),("Videos","pvsearch-videos"),("Albums","pvsearch-albums"),("Artists","pvsearch-artists"),("Community playlists","pvsearch-playlists")]
search = page([
    shelf("Songs", tracks=[track(i, (i+4) if i%5==2 else None) for i in range(24)]),
    shelf("Videos", cards=[video(i) for i in range(12)]),
    shelf("Albums", cards=[album(i) for i in range(10)]),
    shelf("Artists", cards=[art(i, f"{(i*317)%900+40}K") for i in range(12)]),
    shelf("Community playlists", cards=[playlist(80+i, f"{s} essentials", f"Playlist • {artists[i%12]} fans • {20+i} songs") for i,s in enumerate(songs[:12])]),
], chips=search_chips)
sugg = sorted(set([s.lower() for s in songs] + [a.lower() for a in artists] + [f"{a.lower()} {s.lower()}" for a,s in zip(artists, songs)] + [f"{m.lower()} music" for m in moods] + ["lofi for studying", "lofi hip hop", "live at the old mill"]))
doc = {
  "_comment": "Made-up content for the phone preview and the QML tests (ADR-0300): our own invented names, no YouTube data or assets. Canonical page-cache JSON (ToJson(ShelfPage)).",
  "delayMs": 350, "cachedAgeMs": 600000, "cached": ["FEmusic_home", "FEmusic_explore"],
  "browse": {"FEmusic_home": home, "FEmusic_home|pvchip-relax": relax, "FEmusic_explore": explore, "FEmusic_moods_and_genres": moods_page,
             "FEmusic_charts": charts(0, "ZZ"), "FEmusic_charts|ZZ": charts(0, "ZZ"), "FEmusic_charts|DE": charts(5, "DE"), "FEmusic_charts|JP": charts(9, "JP"),
             "*": generic},
  "continuations": {"pv-home-2": home2},
  "search": search, "suggestions": sugg,
  "library": [track(i) for i in (0, 2, 5, 6, 11, 14, 19)],
  "fail": []
}
json.dump(doc, open(sys.argv[1], "w", encoding="utf-8", newline="\n"), ensure_ascii=False, separators=(",", ":"))
