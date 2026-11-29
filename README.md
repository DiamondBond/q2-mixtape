# Mixtape

Mixes and playlists for [Q2 Pod](https://github.com/DiamondBond/q2-pod), made from the music on your card: what you play, what it sounds like, and what Last.fm and ListenBrainz recommend.

A card app for the Shanling Q2. Install it from Q2 Pod's App Store, or unzip `mixtape.zip` at the card's root (it holds one folder, `.mixtape`). It then appears in **Library → Apps** (on Q2 Pod 1.8.8, in the Library above **Games**; on 1.8.7, on the Streaming page). Everything works on Q2 Pod 1.8.7 or later; on an older one, a row says what needs an update.

## The mixes

Each mix is as long as **Options → Mix Length** says, from 5 minutes to an hour (45 minutes until you choose; at most 30 songs), and ends as near that length as its songs allow. It is drawn when you open it and kept until you open another, press **Re-roll** or leave Mixtape for ten minutes, with some variety: never the same artist twice in a row, at most two songs by one artist, and at most one from any album but the one it's made from. Songs under a minute are left out, and so are songs over half an hour but the album's or artist's own (a DJ set would be the whole mix), and the tracks of a CUE image: a playlist can only name the whole file.

```
Mixtape
├── Your mix for Tuesday    From an Artist, for one of your top artists, each day
├── Shuffle                 any songs from your Library
├── Most Played             your most played songs, to pick one from
├── Forgotten Favourites    loved or played a lot, but not lately
├── Never Played            songs with no play counted
├── Deep Cuts               unplayed songs by the artists you play most
├── From a Song             Search, then every song: songs that sound like it
├── From an Album           Search, then every album: songs that sound like it
├── From an Artist          Search, then every artist: songs that sound like theirs
├── Recent Mixes            the last five mixes made
├── Online                  Last.fm and ListenBrainz
│   ├── Last.fm             Username:, then Similar Artists
│   └── ListenBrainz        Username:, then Recommendations
└── Options
    ├── Scan Your Music     how many songs are heard; Listen Now
    └── Mix Length          5, 10, 15, 20, 30, 45 or 60 minutes
```

**Shuffle** draws any songs at random, all but the ones you've given one heart. **Most Played** is a list, not a mix: your most played songs, the most first (Q2 Pod keeps 512 counts), and **Centre** on one makes a mix from that song, as **From a Song** does. **Forgotten Favourites**, **Never Played** and **Deep Cuts** need no listening, any more than Shuffle: they come from Q2 Pod's play counts and your hearts (rated songs and albums count for more, a one-heart song for much less). Q2 Pod keeps counts for 512 songs, so in a big library **Never Played** means none kept. Once your music is heard (below), those three play in sound order, each song leading into the next.

**From a Song** lists the Library's songs 50 at a time, with **Search** (by title) first; a song makes a mix like it, as **More Like This** does. **From an Album** and **From an Artist** start with one of the album's (or artist's) best-loved songs, put two more of its own a third and two thirds of the way in, and fill the rest with songs that share its tags (the genres most of its songs have, the same artist, era and length), the nearest in sound first. Your hearts and plays only break near ties there, so your favourites don't crowd out the songs that sound most alike; a one-heart song still counts for much less. They need your music heard first (below); until then only songs the tags vouch for are used.

While a Mixtape plays, Now Playing's **⋯** has **More Like This**: a mix like the song playing, or like its album or artist.

**Your mix for** the day (on the main menu, once songs have play counts and are heard) is a **From an Artist** mix of one of your seven most played artists, the day picking which, so it changes at midnight and each weekday keeps its own. **Recent Mixes** keeps the last five mixes made, newest first; **Centre** on one opens it again with the same songs. A re-roll changes the mix open, not that list.

**Online** holds **Last.fm** and **ListenBrainz**. **Last.fm** looks up your top artists, then artists like them, and makes a mix of their songs on your card, the ones you've played least first. Your own top artists stay out: you know them. **ListenBrainz** asks for the recordings it recommends you and finds them on your card by title and artist. Under the mix, both list what they recommend that isn't on your card, marked **To find**. Enter your username in the **Username:** row; no password is needed. ListenBrainz makes recommendations only for accounts with enough listens, so a new account may have none yet.

Release builds carry Q2 Pod's own Last.fm API key, so the Last.fm row needs no API key of yours. A build made without one uses the key under `[LASTFM]` `API_KEY` in your card's `.scrobble.ini` (Q2 Pod's scrobbling settings); with neither, the row says so.

From 1 December 2026 Last.fm serves its top-artist and similar-artist lookups only to a key whose owner's account has Last.fm Pro. Q2 Pod's key belongs to one account, so the Last.fm mix works only while that account has Pro. With a key that doesn't, the Last.fm mix says **Last.fm needs Pro on the account that owns the key**, then **Last.fm says:** and its message, or its HTTP status when it sends none. ListenBrainz and the other mixes don't use Last.fm and are unchanged.

### A mix's page

| Row | Does |
| --- | --- |
| Play Mixtape | Plays it from the first song |
| *Queen, Bowie and 9 more* | Its artists, most songs first: a line, not a row to press |
| A song | Centre strikes it; again to keep it |
| Re-roll | New songs for the struck ones; with none struck, new songs for all but the album's or artist's own |
| Save as Playlist | Adds it to Library → Playlists as "*name* Mixtape *date*", once nothing is playing and you've left the Library |

On Q2 Pod versions that offer covers to card apps, the mix page shows each song's cover beside its row.

## Scan Your Music

The sound mixes need each song heard once: 30 seconds from its middle, turned into a short profile of its timbre. **Options → Scan Your Music → Listen Now** does it on the Q2, in the background and at the lowest priority so playback comes first, and keeps the Q2 awake while it works. A big library takes hours: keep the Q2 charging. **Stop Listening** keeps what has been heard. Next time only the songs not heard yet, and songs that changed, are heard. What's heard is used by **From a Song**, **From an Album**, **From an Artist**, **Your mix for** and **More Like This**, and puts the play-count mixes in sound order.

### Faster, on a computer

`desktop/mixtape_index.py` hears the songs on a computer, many at once, and writes the same file the Q2 reads. It needs Python 3.8 or later, numpy and ffmpeg:

```
pip install numpy          # and ffmpeg from your package manager or ffmpeg.org
python3 mixtape_index.py /path/to/the/card
```

Point it at the card's root (in a card reader, or the Q2 as USB storage). It prints how many songs it found and how many it has to hear, then its progress and the time left, and writes `.mixtape/profiles` on the card. Ctrl-C stops it and keeps what was heard; run it again to go on, or after adding music to hear only what's new. A song is known by its path and size, so the Q2 and the computer share the file; a renamed or moved song is heard again. On a Mac, a song whose name has accents may not be recognised, and the Q2 then hears it itself.

If your music lives on the computer laid out as on the card, run it on that folder with `-o /path/to/the/card/.mixtape/profiles`. `-j` sets how many songs are heard at once (all cores by default).

## Files

On the card, in `.mixtape/`: `profiles` (what was heard), `accounts` (your usernames), `length` (Mix Length), `recent` (Recent Mixes) and `play.m3u` (the mix playing). Updates keep them. Saved mixes go to `_explaylist_data/`, as Q2 Pod's playlists do. Removing the app removes `.mixtape/`, profiles included: keep a copy if you'd rather not hear the library again.

## For other apps

`q2-mixtape mix` makes the mixes for another card app, such as [Deck](https://github.com/DiamondBond/q2-deck), and prints them as JSON: the same mixes, made by the same code, with no page. The line `mix=1` in `q2app` says the Mixtape on the card has it.

| Run | Prints |
| --- | --- |
| `q2-mixtape mix` | Your mix for the day, Recent Mixes, whether a Last.fm and a ListenBrainz username are set, and how many songs are heard |
| `q2-mixtape mix MIX` | A new mix: its key, its name, and its songs (id, path on the card, title, artist, length) or why there are none |
| `q2-mixtape mix MIX reroll ID…` | That mix (its key and its songs' ids) re-rolled, as **Re-roll** with nothing struck |
| `q2-mixtape mix MIX save ID…` | That mix saved as **Save as Playlist** saves it: whether it was, and what the page would say |
| `q2-mixtape mix played` | Most Played's songs, with their plays |

`MIX` is `shuffle`, `forgotten`, `never`, `deep`, `lastfm`, `listenbrainz`, `recent N` (Recent Mixes' entry, 0 the newest), a key a mix printed, or `song`, `album` or `artist` and a song's path on the card (`/mnt/mmc/…`): a mix like the song, its album or its artist, as **More Like This** makes them. A new mix goes into Recent Mixes; a re-roll does not. It may run while Mixtape's page is open: the two share only the card's files, each written whole. A wrong ask exits with 2.

## Building

`make` builds `dist/mixtape.zip` with clang and ld.lld for the Q2 (mipsel, glibc 2.28), from the Q2 sysroot in `~/.cache/q2/sysroot` and the Q2's own libcurl and libsqlite3, which it takes from a Q2 Pod build's `rootfs.squashfs` (`make ROOTFS=…`; needs unsquashfs). `make LASTFM_API_KEY=…` builds a Last.fm key in; never commit one. `python3 tools/icons.py` draws the icons (`icon.png`, `icon-40.png` and Home's `pane.png`; needs Pillow). `make check` runs the checks on the host under ASan and UBSan (needs the sqlite3 and libcurl headers, ffmpeg, Python 3 and numpy): a synthetic 50,000-song library through every mix, the app over its socket and its mix verb beside it, real listening through ffmpeg, Last.fm and ListenBrainz against a local server, and the desktop indexer against the C.

## Licence

GPL-3.0. `src/crt-q2.c` is GPL-2.0-or-later, from q2-groovebox.
