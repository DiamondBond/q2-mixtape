/* The app: Mixtape's pages over Q2SPOT/1 (Q2 Pod's docs/librespot.md) on its socket, one request a
 * connection. A mix is crafted when its page opens and kept until another is, so the page's
 * 2 s refresh, a strike or a re-roll see the same one; Play hands it to Q2 Pod's Stream mode as
 * an .m3u, Save as Playlist to its Library update. MusicBrainz and ListenBrainz are asked on a
 * worker thread while the page says so; listening is a child process (scan.c). */
#include "mixtape.h"
#include <dirent.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SOCK "/tmp/q2-mixtape.browse.sock"
#define CAPS "/tmp/q2-addon.caps" /* the firmware's card-app words */
#define STATE "/tmp/q2-mixtape.state"
#define PLAY "/tmp/q2-mixtape.play"
#define PLAYING "/tmp/q2-mixtape.playing" /* the queue's song playing, from Q2 Pod */
#define LIBRARY "/tmp/q2-mixtape.library"
#define QUEUE app_path("/play.m3u")
#define ACCOUNTS app_path("/accounts")
#define LENGTH app_path("/length")      /* the mixes' length in minutes */
#define RECENT_FILE app_path("/recent") /* the last mixes made, newest first: a line each */
#define RECENT_MAX 5
#define PLAYLISTS CARD "/_explaylist_data"
#define REPLY_MAX (64 << 10) /* Q2SPOT/1's limits */
#define REQ_MAX (8 << 10)
#define ROWS 50
#define SONG_ROWS 20 /* a search's songs, after its artists and albums */
#define FIND_ROWS 24 /* recommendations not on the card, listed after the mix */
/* No request this long and nothing running: the app ends, so Smart Wi-Fi can let the radio
 * sleep. The next page starts it again. */
#define IDLE_S 600

static volatile sig_atomic_t quit;
static void on_term(int sig) {
    (void)sig;
    quit = 1;
}

/* ---- Replies ------------------------------------------------------------------------------ */

typedef struct {
    char rows[REPLY_MAX];
    int n, count;
    char status[16], msg[128], cursor[24];
} rep_t;

/* s escaped into o (room bytes), cut at max bytes on a character's boundary; its length, -1 when
 * it doesn't fit. */
static int esc(char *o, int room, const char *s, int max) {
    int k = 0, n = (int)strlen(s);
    if (n > max) {
        n = max;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
    }
    for (int i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        int e = c == '%' || c == '\t' || c == '\n' || c == '\r';
        if (k + 3 >= room) return -1;
        if (e)
            k += sprintf(o + k, "%%%02X", c);
        else
            o[k++] = (char)c;
    }
    return k;
}
static void row6(rep_t *r, const char *kind, const char *uri, const char *title, const char *sub,
                 const char *ctx, const char *position) {
    const char *f[] = { kind, uri, title, sub, ctx, position };
    char line[4096];
    int k = 0;
    for (int i = 0; i < 6; ++i) {
        int n = esc(line + k, (int)sizeof line - k - 2, f[i], i == 2 || i == 3 ? 255 : 1024);
        if (n < 0) return;
        k += n;
        line[k++] = i < 5 ? '\t' : '\n';
    }
    if (r->count == ROWS || r->n + k > REPLY_MAX - 512) return; /* the header's room */
    memcpy(r->rows + r->n, line, (size_t)k);
    r->n += k, r->count++;
}
static void row(rep_t *r, const char *kind, const char *uri, const char *title, const char *sub,
                const char *ctx) {
    row6(r, kind, uri, title, sub, ctx, "");
}
static void info(rep_t *r, const char *title, const char *sub) {
    row(r, "info", "", title, sub, "");
}

static int has_cap(const char *word) {
    char caps[1024] = " ";
    FILE *f = fopen(R(CAPS), "rb");
    size_t n = f ? fread(caps + 1, 1, sizeof caps - 3, f) : 0;
    if (f) fclose(f);
    caps[n + 1] = ' ', caps[n + 2] = 0;
    for (char *c = caps; *c; ++c)
        if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
    char want[40];
    snprintf(want, sizeof want, " %s ", word);
    return !!strstr(caps, want);
}

static const char *commas(int n, char *buf) {
    if (n >= 1000000)
        sprintf(buf, "%d,%03d,%03d", n / 1000000, n / 1000 % 1000, n % 1000);
    else if (n >= 1000)
        sprintf(buf, "%d,%03d", n / 1000, n % 1000);
    else
        sprintf(buf, "%d", n);
    return buf;
}

/* How much of s fits in max bytes, cut on a character's boundary. */
static int cut(const char *s, int max) {
    int n = (int)strlen(s);
    if (n <= max) return n;
    while (max && ((unsigned char)s[max] & 0xc0) == 0x80) --max;
    return max;
}

/* ---- Accounts ----------------------------------------------------------------------------- */

static void account(char *out, unsigned size) {
    const char *key = "listenbrainz=";
    char line[160];
    FILE *f = fopen(R(ACCOUNTS), "rb");
    out[0] = 0;
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, strlen(key))) {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, size, "%s", line + strlen(key));
        }
    if (f) fclose(f);
}
static int account_set(const char *name) {
    char text[200], clean[80];
    unsigned k = 0;
    for (const char *s = name; *s && k + 1 < sizeof clean; ++s)
        if ((unsigned char)*s >= ' ' && (k || *s != ' ')) clean[k++] = *s;
    while (k && clean[k - 1] == ' ') --k;
    clean[k] = 0;
    int n = snprintf(text, sizeof text, "listenbrainz=%s\n", clean);
    mkdir(R(APP_DIR), 0755);
    return put_file(R(ACCOUNTS), text, (size_t)n);
}

/* ---- Listening ---------------------------------------------------------------------------- */

static pid_t scanner;
static pid_t covers_pid;    /* the covers' child (covers_main), 0 when none */
static int covers_gen = -1; /* the mix whose covers were started, -1 for none */
static void hold(int on) { put_file(R(STATE), on ? "hold=1\n" : "hold=0\n", 7); }
static void reap(void) {
    if (scanner > 0 && waitpid(scanner, 0, WNOHANG) == scanner) scanner = 0, hold(0);
    if (covers_pid > 0 && waitpid(covers_pid, 0, WNOHANG) == covers_pid) covers_pid = 0;
}
/* A child ended for good: a TERM, a moment for it to end, then a KILL. */
static void child_stop(pid_t pid) {
    kill(pid, SIGTERM);
    for (int i = 0; i < 40 && waitpid(pid, 0, WNOHANG) != pid; ++i) usleep(50000);
    if (waitpid(pid, 0, WNOHANG) == 0) kill(pid, SIGKILL), waitpid(pid, 0, 0);
}
static void scan_stop(void) {
    if (scanner <= 0) return;
    child_stop(scanner);
    scanner = 0;
    hold(0);
}
/* The covers' child stopped, and the mix's covers marked as not made: the next draw makes them. */
static void covers_stop(void) {
    if (covers_pid > 0) child_stop(covers_pid);
    covers_pid = 0, covers_gen = -1;
}
/* The covers gone: the art directory emptied and removed, and the list too. A directory left by a
 * run that ended in a crash is cleared the same way; keys repeat from one run to the next. */
static void covers_clear(void) {
    DIR *d = opendir(R(ART_DIR));
    char p[PATH_ROOM];
    for (struct dirent *e; d && (e = readdir(d));)
        if (e->d_name[0] != '.') snprintf(p, sizeof p, "%s/%s", R(ART_DIR), e->d_name), unlink(p);
    if (d) closedir(d);
    rmdir(R(ART_DIR));
    unlink(R(COVERS_FILE));
}
static void scan_start(void) {
    char songs[16];
    if (scanner > 0) return;
    covers_stop(); /* one child at a time: the covers wait for the scan */
    snprintf(songs, sizeof songs, "%d", lib.n); /* for its count, the database left alone */
    unlink(R(SCAN_FILE));
    pid_t pid = fork();
    if (!pid) {
        /* none of the app's: the page's connection would stay open until the scan ends */
        for (int fd = 3; fd < 1024; ++fd) close(fd);
        execl("/proc/self/exe", "q2-mixtape", "scan", songs, (char *)0);
        _exit(1);
    }
    if (pid > 0) scanner = pid, hold(1); /* standby would take the card from under it */
}
typedef struct {
    char phase[8];
    int done, total;
    long left;
} scan_t;
static int scan_read(scan_t *s) {
    FILE *f = fopen(R(SCAN_FILE), "rb");
    memset(s, 0, sizeof *s);
    int ok = f && fscanf(f, "%7s %d %d %ld", s->phase, &s->done, &s->total, &s->left) == 4;
    if (f) fclose(f);
    return ok;
}

/* ---- Recommendations, on the worker ------------------------------------------------------- */

static struct {
    pthread_t t;
    volatile int running, done;
    int lb, nnames;
    char key[160], user[80]; /* key: the mix's and the username, what was asked */
    char names[SIM_TOP][96]; /* the most played artists, the similar ones asked for */
    net_t res;
} nw;
static void *net_worker(void *unused) {
    (void)unused;
    if (nw.lb)
        net_listenbrainz(nw.user, &nw.res);
    else
        net_similar(nw.names, nw.nnames, &nw.res);
    __sync_synchronize(); /* the result written before done says so */
    nw.done = 1;
    return 0;
}
static void net_take(net_t *out) {
    if (nw.running) pthread_join(nw.t, 0);
    free(out->v);
    *out = nw.res;
    memset(&nw.res, 0, sizeof nw.res);
    nw.running = nw.done = 0, nw.key[0] = 0;
}

/* ---- Mixes -------------------------------------------------------------------------------- */

static struct {
    char key[48];   /* the mix op's argument: "deep", "album 1a2b3c4d", "song 812", "lastfm" */
    char name[128]; /* what it is made from: "Deep Cuts", an album's name */
    int kind, gen, libgen, len, seeded, pending;
    int recent;          /* the Recent Mixes entry it was made from, + 1; 0 for a mix crafted */
    int list[MX_MAX];    /* into lib.v as read at libgen */
    unsigned id[MX_MAX]; /* the songs' ids, which outlast a read */
    unsigned char struck[MX_MAX];
    struct {
        char path[1024], title[128], artist[128];
        int sec, seed;  /* seed: of a sound mix's seed album or artist */
        unsigned album; /* its album's hash: one cover an album */
    } row[MX_MAX];
    char said[120]; /* why there is no mix */
    net_t net;      /* the recommendations it is made from */
} mx;

static const char *const COUNTS[] = { "forgotten", "never", "deep", "shuffle" };
static const char *const COUNT_NAMES[] = { "Forgotten Favourites", "Never Played", "Deep Cuts",
                                           "Shuffle" };
static const char *const COUNT_EMPTY[] = {
    "Nothing forgotten yet: songs played or loved a while ago",
    "Every song has a play counted",
    "Play some music first: this mix is made from play counts",
    "Not enough songs in the Library",
};

/* How long a mix is, in minutes: one of LENGTHS, kept in LENGTH. */
static const int LENGTHS[] = { 5, 10, 15, 20, 30, 45, 60, 90 };
static int length_min = 45;
static int length_ok(int m) {
    for (unsigned i = 0; i < sizeof LENGTHS / sizeof *LENGTHS; ++i)
        if (LENGTHS[i] == m) return 1;
    return 0;
}
static void length_read(void) {
    FILE *f = fopen(R(LENGTH), "rb");
    int m;
    if (f && fscanf(f, "%d", &m) == 1 && length_ok(m)) length_min = m;
    if (f) fclose(f);
}

static void rows_fetch(void) {
    void *db = db_open();
    for (int i = 0; i < mx.len; ++i) {
        const song_t *s = &lib.v[mx.list[i]];
        mx.id[i] = s->id;
        if (!song_text(db, s->id, mx.row[i].path, sizeof mx.row[i].path, mx.row[i].title,
                       sizeof mx.row[i].title, mx.row[i].artist, sizeof mx.row[i].artist))
            mx.row[i].path[0] = 0, snprintf(mx.row[i].title, sizeof mx.row[i].title, "Song gone");
        else if (access(R(mx.row[i].path), 0))
            mx.row[i].path[0] = 0; /* not on the card: shown, never queued */
        mx.row[i].sec = s->sec;
        mx.row[i].album = s->album, mx.row[i].seed = mx.seeded && s->seed;
    }
    if (db) db_close(db);
}

static const group_t *group_of(const group_t *g, int n, unsigned hash) {
    for (int i = 0; i < n; ++i)
        if (g[i].hash == hash) return &g[i];
    return 0;
}

/* "lastfm" is Similar Artists' id, kept as Deck and Recent Mixes have it. */
static int kind_of(const char *arg, unsigned *h) {
    for (int i = 0; i < MIX_SOUND; ++i)
        if (!strcmp(arg, COUNTS[i])) return i;
    if (sscanf(arg, "album %x", h) == 1 || sscanf(arg, "artist %x", h) == 1 ||
        sscanf(arg, "song %u", h) == 1)
        return MIX_SOUND;
    return !strcmp(arg, "listenbrainz") ? MIX_LB : !strcmp(arg, "lastfm") ? MIX_SIMILAR : -1;
}

/* A mix's name as its page and Recent Mixes say it: "<seed> and friends" for a sound mix. */
static void tape_name(char *o, unsigned size, const char *key, const char *name) {
    unsigned h = 0;
    if (kind_of(key, &h) == MIX_SOUND)
        snprintf(o, size, "%s and friends", name);
    else
        snprintf(o, size, "%s", name);
}

/* The library scored for mx.key's mix, and mx.name and mx.seeded set: 0, with mx.said, when it has
 * nothing to make it from. */
static int score(void) {
    unsigned h = 0;
    const char *arg = mx.key;
    int kind = kind_of(arg, &h), n = lib.n, seeds = 0;
    song_t *v = lib.v;
    if (kind < MIX_SOUND) {
        mx_counts(v, n, kind);
        snprintf(mx.name, sizeof mx.name, "%s", COUNT_NAMES[kind]);
    } else if (kind == MIX_SOUND) {
        int album = arg[1] == 'l', song = arg[0] == 's', at = song ? lib_find(h) : -1;
        for (int i = 0; i < n; ++i)
            seeds += v[i].seed =
                (unsigned char)(song    ? i == at
                                : album ? v[i].album == h
                                        : v[i].artist == h || v[i].album_artist == h);
        const group_t *g = album  ? group_of(lib.albums, lib.nalbums, h)
                           : song ? 0
                                  : group_of(lib.artists, lib.nartists, h);
        if (song && at >= 0) {
            char path[1024], artist[128];
            void *db = db_open();
            if (!song_text(db, h, path, sizeof path, mx.name, sizeof mx.name, artist,
                           sizeof artist))
                mx.name[0] = 0;
            if (db) db_close(db);
        } else if (g)
            snprintf(mx.name, sizeof mx.name, "%s", lib_str(g->name));
        if (!seeds) {
            snprintf(mx.said, sizeof mx.said,
                     song    ? "That song isn't in the Library now"
                     : album ? "That album isn't in the Library now"
                             : "That artist isn't in the Library now");
            return 0;
        }
        mx_rank(v, n);
        mx.seeded = !song;
    } else {
        snprintf(mx.name, sizeof mx.name, "%s",
                 kind == MIX_LB ? "ListenBrainz Picks" : "Similar Artists");
        mx_items(v, n, mx.net.v, mx.net.n, kind);
    }
    mx.libgen = lib.gen;
    return 1;
}

/* The mix's songs found again in a library read since it was made, scored afresh for a re-roll.
 * 0 when one has gone. ponytail: songs struck before the read may be offered again. */
static int relink(void) {
    if (!score()) return 0;
    for (int i = 0; i < mx.len; ++i)
        if ((mx.list[i] = lib_find(mx.id[i])) < 0) return 0;
    for (int i = 0; i < mx.len; ++i) lib.v[mx.list[i]].flags = MX_USED;
    return 1;
}

/* ---- Recent Mixes ------------------------------------------------------------------------- */

typedef struct {
    char key[48], name[128];
    long when;
    int n;
    unsigned id[MX_MAX];
} recent_t;

/* The last RECENT_MAX mixes made, newest first, from RECENT_FILE into m: their number. A line is
 * the key, the time, the song ids and the name, tab-apart. */
static int recent_read(recent_t *m) {
    char line[1024];
    FILE *f = fopen(R(RECENT_FILE), "rb");
    int n = 0;
    while (f && n < RECENT_MAX && fgets(line, sizeof line, f)) {
        recent_t *e = &m[n];
        unsigned h = 0;
        int k = 0, j;
        char *s;
        if (sscanf(line, "%47[^\t]\t%ld\t%n", e->key, &e->when, &k) != 2) continue;
        e->n = 0;
        for (s = line + k; e->n < MX_MAX && *s != '\t' && sscanf(s, "%u%n", &e->id[e->n], &j) == 1;
             s += j)
            ++e->n;
        s = strchr(s, '\t');
        if (!s || !e->n || kind_of(e->key, &h) < 0) continue;
        snprintf(e->name, sizeof e->name, "%.*s", (int)strcspn(s + 1, "\n"), s + 1);
        ++n;
    }
    if (f) fclose(f);
    return n;
}

/* The mix just made goes first in Recent Mixes, the others kept to RECENT_MAX, written whole. */
static void recent_add(void) {
    recent_t m[RECENT_MAX];
    char text[RECENT_MAX * 560];
    int old = recent_read(m), n = old < RECENT_MAX ? old + 1 : RECENT_MAX, k = 0;
    recent_t *e = m;
    memmove(m + 1, m, (size_t)(n - 1) * sizeof *m);
    snprintf(e->key, sizeof e->key, "%s", mx.key);
    snprintf(e->name, sizeof e->name, "%s", mx.name[0] ? mx.name : "Mix");
    for (char *c = e->name; *c; ++c)
        *c = (unsigned char)*c < ' ' ? ' ' : *c; /* no tabs or breaks */
    e->when = (long)time(0), e->n = mx.len;
    memcpy(e->id, mx.id, sizeof e->id);
    for (int i = 0; i < n; ++i) {
        k += snprintf(text + k, sizeof text - (size_t)k, "%s\t%ld\t", m[i].key, m[i].when);
        for (int j = 0; j < m[i].n; ++j)
            k += snprintf(text + k, sizeof text - (size_t)k, "%s%u", j ? " " : "", m[i].id[j]);
        k += snprintf(text + k, sizeof text - (size_t)k, "\t%s\n", m[i].name);
    }
    mkdir(R(APP_DIR), 0755);
    put_file(R(RECENT_FILE), text, (size_t)k);
}

/* The mix of key made into mx again from its n songs' ids, relinked, so nothing is crafted and
 * nothing recorded. 0, with mx.said, when it can't be. */
static int reopen(const char *key, const unsigned *id, int n) {
    unsigned h = 0;
    if (!lib_load(1)) {
        snprintf(mx.said, sizeof mx.said, "No Library yet: run Update Library");
        return 0;
    }
    snprintf(mx.key, sizeof mx.key, "%s", key);
    mx.kind = kind_of(mx.key, &h), mx.len = n;
    memcpy(mx.id, id, (size_t)n * sizeof *id);
    for (int i = 0; i < lib.n; ++i) lib.v[i].flags = 0; /* as a craft starts */
    if (!relink()) {
        mx.len = 0;
        if (!mx.said[0])
            snprintf(mx.said, sizeof mx.said, "Some of its songs have left the Library");
        return 0;
    }
    rows_fetch();
    return 1;
}

/* Recent Mixes' entry n made into mx again. */
static void recall(int n) {
    recent_t m[RECENT_MAX];
    int have = recent_read(m);
    mx.recent = mx.len = mx.pending = mx.seeded = 0, mx.said[0] = mx.name[0] = 0, ++mx.gen;
    memset(mx.struck, 0, sizeof mx.struck);
    if (n < 0 || n >= have)
        snprintf(mx.said, sizeof mx.said, "That mix has left Recent Mixes");
    else if (reopen(m[n].key, m[n].id, m[n].n))
        mx.recent = n + 1;
}

/* The user's most played artists' names into names, most played first: their number. */
static int similar_names(char (*names)[96]) {
    unsigned top[SIM_TOP + 1]; /* one more, as Various Artists is no one's to ask about */
    int n = mx_top_artists(lib.v, lib.n, top, SIM_TOP + 1), k = 0;
    for (int i = 0; i < n && k < SIM_TOP; ++i) {
        const group_t *g = group_of(lib.artists, lib.nartists, top[i]);
        if (g && top[i] != norm_hash("Various Artists", 0))
            snprintf(names[k++], 96, "%s", lib_str(g->name));
    }
    return k;
}

/* The mix for arg made anew into mx: ListenBrainz's picks, or Similar Artists, asked for first,
 * unless again (a re-roll's), which makes it from what they said last time. */
static void craft(const char *arg, int again) {
    unsigned h = 0;
    int kind = kind_of(arg, &h), lb = kind == MIX_LB;
    snprintf(mx.key, sizeof mx.key, "%s", arg);
    mx.kind = kind, mx.len = mx.seeded = mx.pending = 0, mx.said[0] = mx.name[0] = 0, ++mx.gen;
    if (!again) mx.recent = 0; /* a mix crafted is no Recent Mixes entry, a re-roll keeps its */
    memset(mx.struck, 0, sizeof mx.struck);
    if (kind < 0) {
        snprintf(mx.said, sizeof mx.said, "Mixtape doesn't know this mix");
        return;
    }
    if (kind >= MIX_SIMILAR && !again) {
        char user[80] = "", want[160];
        if (lb) account(user, sizeof user);
        snprintf(want, sizeof want, "%s %s", arg, user);
        if (nw.done && strcmp(nw.key, want)) net_take(&mx.net); /* another question's answer */
        if (!nw.done) {
            mx.pending = 1;
            if (nw.running) return; /* another's question, then this one's */
            /* Similar Artists is made from the user's plays: none, and nothing is asked */
            if (!lb && !lib_load(1)) {
                mx.pending = 0;
                snprintf(mx.said, sizeof mx.said, "No Library yet: run Update Library");
                return;
            }
            if (!lb && !(nw.nnames = similar_names(nw.names))) {
                mx.pending = 0;
                snprintf(mx.said, sizeof mx.said,
                         "Play some music first: this mix is made from your plays");
                return;
            }
            nw.lb = lb;
            snprintf(nw.user, sizeof nw.user, "%s", user);
            snprintf(nw.key, sizeof nw.key, "%s", want);
            nw.running = !pthread_create(&nw.t, 0, net_worker, 0);
            if (!nw.running) mx.pending = 0, snprintf(mx.said, sizeof mx.said, "Not enough memory");
            return;
        }
        net_take(&mx.net);
    }
    if (!lib_load(1)) {
        snprintf(mx.said, sizeof mx.said, "No Library yet: run Update Library");
        return;
    }
    if (!score()) return;
    song_t *v = lib.v;
    int n = lib.n;
    int target = length_min * 60, secs = 0;
    mx.len = mx_craft(v, n, mx.list, mx.seeded, target);
    if (kind < MIX_SHUFFLE) mx_flow(v, n, mx.list, mx.len);
    for (int i = 0; i < mx.len; ++i) secs += MX_SECS(v[mx.list[i]].sec);
    if (!mx.len || (kind < MIX_SIMILAR && mx.len < MX_MIN && 2 * secs < target)) {
        int any = 0, fits = 0; /* songs for it, and whether any is short enough */
        for (int i = 0; i < n; ++i)
            if (v[i].score > 0 && !MX_SHORT(&v[i]))
                any = 1, fits |= MX_SECS(v[i].sec) <= target + target / 5;
        mx.len = 0;
        if (any && !fits)
            snprintf(mx.said, sizeof mx.said,
                     "Its songs are all longer than %d minutes: choose a longer Mix Length",
                     length_min);
        else if (kind < MIX_SOUND)
            snprintf(mx.said, sizeof mx.said, "%s", COUNT_EMPTY[kind]);
        else if (kind == MIX_SOUND)
            snprintf(mx.said, sizeof mx.said, "Not enough related music");
        else
            snprintf(mx.said, sizeof mx.said, "%s",
                     mx.net.said[0] ? mx.net.said
                     : lb           ? "None of its picks are on your card"
                                    : "None of those artists are on your card");
    }
    rows_fetch();
    if (mx.len && !again) recent_add(); /* made: a re-roll is not */
}

/* The artists of the songs kept (not struck, on the card), most songs first, as an info row
 * "Artists": up to three named on its small line, as many as fit, then " and N more". */
#define ARTISTS_ROOM 40 /* bytes a row's small line shows, as Play's subtitle does */
static void artists_row(rep_t *r) {
    const char *name[MX_MAX];
    int songs[MX_MAX], na = 0, k = 0, named = 0;
    char list[400] = "", t[240];
    for (int i = 0; i < mx.len; ++i) {
        int j = 0;
        if (mx.struck[i] || !mx.row[i].path[0] || !mx.row[i].artist[0]) continue;
        while (j < na && strcmp(name[j], mx.row[i].artist)) ++j;
        if (j == na) name[na] = mx.row[i].artist, songs[na++] = 0;
        ++songs[j];
    }
    if (!na) return;
    for (int pick = 0; pick < na && pick < 3; ++pick) {
        int best = -1, n = k;
        for (int j = 0; j < na; ++j)
            if (songs[j] >= 0 && (best < 0 || songs[j] > songs[best])) best = j;
        songs[best] = -1;
        n += snprintf(list + k, sizeof list - (size_t)k, "%s%s",
                      k ? (pick == na - 1 ? " and " : ", ") : "", name[best]);
        if (k && n + (pick < na - 1 ? 12 : 0) > ARTISTS_ROOM) break; /* the last one named stays */
        k = n, named = pick + 1;
    }
    list[k] = 0;
    if (named < na)
        snprintf(t, sizeof t, "%.*s and %d more", cut(list, ARTISTS_ROOM), list, na - named);
    else
        snprintf(t, sizeof t, "%.*s", cut(list, ARTISTS_ROOM), list);
    info(r, "Artists", t); /* the list on the small line: in the title's font it ran off the row */
}

/* ---- Covers ------------------------------------------------------------------------------- */

/* A row's cover key, as the firmware keys it: FNV-1a 32 of its uri, a tab and its context. */
static unsigned cover_key(const char *uri, const char *ctx) {
    unsigned h = bytes32(2166136261u, uri, (unsigned)strlen(uri));
    return bytes32(bytes32(h, "\t", 1), ctx, (unsigned)strlen(ctx));
}

/* The song the Play row's cover is of: a sound mix's seed on the card, else the first song on the
 * card. -1 for none. */
static int cover_pick(void) {
    int first = -1;
    for (int i = 0; i < mx.len; ++i) {
        if (!mx.row[i].path[0]) continue;
        if (mx.row[i].seed) return i;
        if (first < 0) first = i;
    }
    return first;
}

/* The mix page's covers, with the firmware's "art" word: a child (covers_main) makes one cover per
 * album for the Play row and each song row, keyed as they are. Asked at each draw of the page, so
 * it starts once for each new mix (gen): the last mix's child stops and its covers go first. Not
 * while the scan runs (scan_start stops the covers, and they start again at the next draw). */
static void covers_sync(void) {
    char list[(MX_MAX + 1) * 1048], ctx[32];
    int n = 0, p;
    if (!mx.len || covers_gen == mx.gen || scanner > 0 || !has_cap("art")) return;
    covers_stop();
    covers_clear();
    covers_gen = mx.gen;
    if ((p = cover_pick()) >= 0) {
        snprintf(ctx, sizeof ctx, "%d", mx.gen);
        n += snprintf(list + n, sizeof list - n, "%08x %08x %s\n", cover_key("play", ctx),
                      mx.row[p].album, mx.row[p].path);
    }
    for (int i = 0; i < mx.len; ++i) {
        if (!mx.row[i].path[0]) continue;
        snprintf(ctx, sizeof ctx, "%d %d", mx.gen, i);
        n += snprintf(list + n, sizeof list - n, "%08x %08x %s\n", cover_key("strike", ctx),
                      mx.row[i].album, mx.row[i].path);
    }
    if (!n || !put_file(R(COVERS_FILE), list, (size_t)n)) return;
    mkdir(R(ART_DIR), 0755);
    pid_t pid = fork();
    if (!pid) {
        for (int fd = 3; fd < 1024; ++fd) close(fd); /* the page's connection among them */
        execl("/proc/self/exe", "q2-mixtape", "covers", (char *)0);
        _exit(1);
    }
    if (pid > 0) covers_pid = pid;
}

/* The mix's page: Play, its songs (Centre strikes one), Re-roll and Save, then what Similar Artists
 * or ListenBrainz recommends that isn't on the card. */
static void mix_rows(rep_t *r) {
    char ctx[32], sub[300], t[16];
    int kept = 0, struck = 0, total = 0;
    snprintf(ctx, sizeof ctx, "%d", mx.gen);
    for (int i = 0; i < mx.len; ++i)
        if (mx.struck[i])
            ++struck;
        else if (mx.row[i].path[0])
            ++kept, total += MX_SECS(mx.row[i].sec);
    if (mx.len) {
        char name[160];
        tape_name(name, sizeof name, mx.key, mx.name);
        snprintf(sub, sizeof sub, "Side A \xc2\xb7 %s \xc2\xb7 %d song%s \xc2\xb7 %d min", name,
                 kept, kept == 1 ? "" : "s", (total + 30) / 60);
        row(r, "action", "play", "Play Mixtape", sub, ctx);
        artists_row(r);
    } else
        info(r, mx.said, "");
    for (int i = 0; i < mx.len; ++i) {
        char c[32];
        snprintf(c, sizeof c, "%d %d", mx.gen, i);
        t[0] = 0;
        if (mx.row[i].sec > 0)
            snprintf(t, sizeof t, "%d:%02d", mx.row[i].sec / 60, mx.row[i].sec % 60);
        if (mx.struck[i])
            snprintf(sub, sizeof sub, "Struck \xc2\xb7 Re-roll replaces it");
        else if (!mx.row[i].path[0])
            snprintf(sub, sizeof sub, "Not on the card");
        else
            snprintf(sub, sizeof sub, "%s%s%s", mx.row[i].artist,
                     *mx.row[i].artist && *t ? " \xc2\xb7 " : "", t);
        row(r, "action", "strike", mx.row[i].title, sub, c);
    }
    if (mx.len) {
        row(r, "action", "reroll", "Re-roll",
            struck                          ? "New songs for the struck ones"
            : mx.seeded && mx.key[1] == 'l' ? "New songs around the album's own"
            : mx.seeded                     ? "New songs around the artist's own"
                                            : "New songs",
            ctx);
        row(r, "action", "save", "Save as Playlist", "Adds it to Library \xe2\x86\x92 Playlists",
            ctx);
    }
    /* the best not found, in order */
    for (int k = 0; k < FIND_ROWS && r->count < ROWS && mx.kind >= MIX_SIMILAR; ++k) {
        int best = -1;
        for (int i = 0; i < mx.net.n; ++i) {
            const item_t *it = &mx.net.v[i];
            if (!it->matched && !it->top && it->name[0] &&
                (best < 0 || it->score > mx.net.v[best].score))
                best = i;
        }
        if (best < 0) break;
        item_t *it = &mx.net.v[best];
        snprintf(sub, sizeof sub, "%s%sTo find", it->sub, it->sub[0] ? " \xc2\xb7 " : "");
        info(r, it->name, sub);
        it->matched = 2; /* listed: put back below */
    }
    for (int i = 0; i < mx.net.n; ++i)
        if (mx.net.v[i].matched == 2) mx.net.v[i].matched = 0;
    if (mx.len) snprintf(r->msg, sizeof r->msg, "refresh"); /* a strike's mark moves at once */
}

/* A mix that couldn't be made (no link yet, a library update) is tried again at each open. A
 * Recent Mixes entry ("recent N") is made again, not crafted: its page's refreshes keep it. */
static void page_mix(rep_t *r, const char *arg) {
    int n = !strncmp(arg, "recent ", 7) ? atoi(arg + 7) : -1;
    if (n >= 0) {
        if (mx.recent != n + 1) recall(n);
    } else if (mx.recent || strcmp(mx.key, arg) || (mx.pending && nw.done) ||
               (!mx.len && !mx.pending))
        craft(arg, 0);
    if (mx.pending) {
        info(r, "Asking ListenBrainz\xe2\x80\xa6", "");
        snprintf(r->msg, sizeof r->msg, "refresh");
        return;
    }
    covers_sync();
    mix_rows(r);
}

/* An action's mix: ctx's gen is the mix's own. */
static int ours(const char *ctx) { return atoi(ctx) == mx.gen && mx.len && !mx.pending; }

/* A request's stamp for Q2 Pod, new each time: the time, the process (the mix verb's saves are
 * another's) and a count. */
static int stamp(char *o, size_t room) {
    static unsigned seq;
    return snprintf(o, room, "%lx%xp%u", (unsigned long)time(0), (unsigned)getpid(), ++seq);
}

/* ctx's mix as an .m3u into *out (freed by the caller): its length, or 0 with r's message saying
 * why there is none. */
static int queue_text(rep_t *r, const char *ctx, char **out) {
    size_t n = 3;
    char *t = *out = ours(ctx) ? malloc(4 + (size_t)mx.len * (sizeof mx.row[0].path + 1)) : 0;
    if (!t) {
        snprintf(r->msg, sizeof r->msg,
                 ours(ctx) ? "Not enough memory" : "This Mixtape has changed");
        return 0;
    }
    memcpy(t, "\xef\xbb\xbf", 3); /* UTF-8, as stock's playlist import reads it (no sniffing) */
    for (int i = 0; i < mx.len; ++i) {
        char *p = mx.row[i].path;
        if (p[0] && access(R(p), 0)) p[0] = 0; /* gone since: Q2 Pod's queue would wait on it */
        if (!mx.struck[i] && p[0]) n += (size_t)sprintf(t + n, "%s\n", p);
    }
    if (n == 3) snprintf(r->msg, sizeof r->msg, "Every song is struck or not on the card");
    return n == 3 ? 0 : (int)n;
}

static void act_play(rep_t *r, const char *ctx) {
    char *t, line[256];
    int n = queue_text(r, ctx, &t);
    if (!n) {
        free(t);
        return;
    }
    if (!has_cap("playlist"))
        snprintf(r->msg, sizeof r->msg, "Update Q2 Pod to play a Mixtape");
    else if (mkdir(R(APP_DIR), 0755), !put_file(R(QUEUE), t, (size_t)n))
        snprintf(r->msg, sizeof r->msg, "Can't write to the card");
    else {
        int k = stamp(line, sizeof line);
        k += snprintf(line + k, sizeof line - (size_t)k, " %s\n", QUEUE);
        if (k >= (int)sizeof line || !put_file(R(PLAY), line, (size_t)k))
            snprintf(r->msg, sizeof r->msg, "Can't start the Mixtape");
    }
    free(t);
}

static void act_strike(rep_t *r, const char *ctx) {
    int gen, i;
    if (sscanf(ctx, "%d %d", &gen, &i) == 2 && gen == mx.gen && i >= 0 && i < mx.len)
        mx.struck[i] ^= 1;
    else
        snprintf(r->msg, sizeof r->msg, "This Mixtape has changed");
}

static void act_reroll(rep_t *r, const char *ctx) {
    if (!ours(ctx)) {
        snprintf(r->msg, sizeof r->msg, "This Mixtape has changed");
        return;
    }
    /* ponytail: a recalled Similar Artists or ListenBrainz mix keeps no picks to re-roll from;
     * asked again from its page */
    if (mx.recent && mx.kind >= MIX_SIMILAR) {
        snprintf(r->msg, sizeof r->msg, "Open it from Online to re-roll it");
        return;
    }
    char key[sizeof mx.key];
    snprintf(key, sizeof key, "%s", mx.key);
    int none = !memchr(mx.struck, 1, (size_t)mx.len), fresh = mx.kind == MIX_SHUFFLE && none;
    if (!fresh && lib_load(0) && !mx.pending && (lib.gen == mx.libgen || relink())) {
        int len = mx_reroll(lib.v, lib.n, mx.list, mx.len, mx.struck, length_min * 60);
        if (len) {
            if (none && mx.kind < MIX_SHUFFLE) /* all anew; struck ones keep the order */
                mx_flow(lib.v, lib.n, mx.list, len);
            mx.len = len, ++mx.gen;
            rows_fetch();
            return;
        }
    }
    craft(key, 1); /* a new shuffle, a song gone from the library, or nothing else fit */
}

/* A playlist's name from the mix's: "<name> Mixtape <date>", at most 63 bytes (stock's limit),
 * none of FAT's forbidden characters, and a number after it when the file is there already. */
static void playlist_name(char *out, unsigned size, char *file, unsigned fsize) {
    char base[64], date[16];
    time_t now = time(0);
    strftime(date, sizeof date, "%Y-%m-%d", localtime(&now));
    const char *s = mx.name + strspn(mx.name, ". "); /* a leading dot hides a file */
    unsigned len = (unsigned)strlen(s), room = 63 - 9 - (unsigned)strlen(date) - 3, k;
    for (k = len < room ? len : room; k && k < len && ((unsigned char)s[k] & 0xc0) == 0x80;) --k;
    for (unsigned i = 0; i < k; ++i) /* " Mixtape ", the date and " 99" fit after it */
        base[i] = strchr("/\\:*?\"<>|", s[i]) || (unsigned char)s[i] < ' ' ? '-' : s[i];
    while (k && (base[k - 1] == ' ' || base[k - 1] == '.')) --k;
    base[k] = 0;
    for (int i = 1; i < 100; ++i) {
        if (i == 1)
            snprintf(out, size, "%s Mixtape %.10s", base, date);
        else
            snprintf(out, size, "%s Mixtape %.10s %d", base, date, i);
        snprintf(file, fsize, PLAYLISTS "/%s.m3u", out);
        if (access(R(file), 0)) return;
    }
}

/* The adds of the request Q2 Pod hasn't answered yet into out: it takes a request only when
 * none is running (and runs it once nothing plays), so a newer file would replace one it hasn't
 * taken. An add it already ran only says "exists" again. */
static size_t carried(char *out, size_t room) {
    char done[32] = "", old[8192];
    size_t n = 0, k;
    FILE *f = fopen(R(LIBRARY ".done"), "rb");
    if (f && fscanf(f, "%31s", done) != 1) done[0] = 0;
    if (f) fclose(f);
    f = fopen(R(LIBRARY), "rb");
    k = f ? fread(old, 1, sizeof old - 1, f) : 0;
    if (f) fclose(f);
    old[k] = 0;
    char *l = strchr(old, '\n'), *e;
    if (!l || (*l = 0, !strcmp(old, done))) return 0; /* none, or answered */
    for (++l; (e = strchr(l, '\n')); l = e + 1)
        if (!strncmp(l, "add ", 4) && n + (size_t)(e - l) + 1 < room)
            memcpy(out + n, l, (size_t)(e - l) + 1), n += (size_t)(e - l) + 1;
    return n;
}

/* 1 when it is saved and Q2 Pod is asked to add it (or told to the user to). */
static int act_save(rep_t *r, const char *ctx) {
    char *t, name[100], file[200], line[8704];
    int n = queue_text(r, ctx, &t), ok = 0;
    if (!n) {
        free(t);
        return 0;
    }
    playlist_name(name, sizeof name, file, sizeof file);
    mkdir(R(PLAYLISTS), 0755);
    if (!put_file(R(file), t, (size_t)n))
        snprintf(r->msg, sizeof r->msg, "Can't write to the card");
    else if (!has_cap("library"))
        ok = snprintf(r->msg, sizeof r->msg,
                      "Saved: Import Playlists adds \xe2\x80\x9c%.60s\xe2\x80\x9d", name);
    else {
        size_t k = (size_t)stamp(line, sizeof line);
        line[k++] = '\n';
        k += carried(line + k, sizeof line - k - sizeof file - 8);
        k += (size_t)snprintf(line + k, sizeof line - k, "add %s\n", file);
        if (put_file(R(LIBRARY), line, k))
            ok = snprintf(
                r->msg, sizeof r->msg,
                "\xe2\x80\x9c%.*s\xe2\x80\x9d joins Playlists once nothing plays and you've "
                "left the Library",
                cut(name, 44), name);
        else
            snprintf(r->msg, sizeof r->msg, "Can't ask Q2 Pod to add it");
    }
    free(t);
    return ok > 0;
}

/* ---- Pages -------------------------------------------------------------------------------- */

/* Today's Mix: the day (its number, so it changes at midnight) picks one of the top artists by
 * plays, and the mix is From an Artist's. Plays as last read, as the list pages have them. Its
 * row's title, subtitle and mix (day[32], sub[64], key[24]); 0 when there is none. */
static int today_row(char *day, char *sub, char *key) {
    time_t now = time(0);
    struct tm t = *localtime(&now);
    unsigned seed =
        lib_load(0) ? mx_day_artist(lib.v, lib.n, (int)((now + t.tm_gmtoff) / 86400)) : 0;
    const group_t *g = seed ? group_of(lib.artists, lib.nartists, seed) : 0;
    if (!g) return 0;
    strftime(day, 32, "Your mix for %A", &t);
    snprintf(sub, 64, "Like %.*s", cut(lib_str(g->name), 38), lib_str(g->name));
    snprintf(key, 24, "artist %08x", seed);
    return 1;
}

static void page_menu(rep_t *r) {
    char day[32], dsub[64], c[24];
    if (today_row(day, dsub, c)) row(r, "list", "mix", day, dsub, c);
    row(r, "list", "mix", "Shuffle", "Any songs from your Library", "shuffle");
    row(r, "list", "played", "Most Played", "Your most played songs", "");
    row(r, "list", "mix", "Forgotten Favourites", "Loved or played a lot, but not lately",
        "forgotten");
    row(r, "list", "mix", "Never Played", "Songs with no play counted", "never");
    row(r, "list", "mix", "Deep Cuts", "Unplayed songs by the artists you play most", "deep");
    row(r, "list", "songs", "From a Song", "Pick a song, hear its neighbours", "");
    row(r, "list", "albums", "From an Album", "Its sound, its era", "");
    row(r, "list", "artists", "From an Artist", "Their sound, and those near it", "");
    row(r, "list", "recent", "Recent Mixes", "Your last five mixes", "");
    row(r, "list", "online", "Online", "Similar Artists and ListenBrainz", "");
    row(r, "list", "options", "Options", "Scan Your Music, Mix Length", "");
}

/* Options: Scan Your Music, with the scan's progress, and Mix Length. */
static void page_options(rep_t *r) {
    scan_t s;
    char a[16], b[16], sub[96] = "How each song sounds, for the sound mixes", len[24];
    int scanning = scanner > 0 && scan_read(&s);
    if (scanning && !strcmp(s.phase, "listen"))
        snprintf(sub, sizeof sub, "Listening: %s of %s", commas(s.done, a), commas(s.total, b));
    else if (scanning)
        snprintf(sub, sizeof sub, "Checking your songs\xe2\x80\xa6");
    row(r, "list", "scan", "Scan Your Music", sub, "");
    snprintf(len, sizeof len, "%d minutes", length_min);
    row(r, "list", "lengths", "Mix Length", len, "");
}

/* Online: Similar Artists, which needs no account, and ListenBrainz, its own page. */
static void page_online(rep_t *r) {
    row(r, "list", "mix", "Similar Artists", "Artists like your most played, from your plays",
        "lastfm");
    row(r, "list", "listenbrainz", "ListenBrainz", "Its picks for you, from your card", "");
}

/* Recent Mixes: the last five mixes made, newest first; Centre on one opens it again. */
/* Recent Mixes' entry i's row: title[160], sub[64] and its mix, key[24]. */
static void recent_row(const recent_t *e, int i, char *title, char *sub, char *key) {
    char day[16];
    time_t when = (time_t)e->when;
    tape_name(title, 160, e->key, e->name);
    strftime(day, sizeof day, "%Y-%m-%d", localtime(&when));
    snprintf(sub, 64, "%d song%s \xc2\xb7 %s", e->n, e->n == 1 ? "" : "s", day);
    snprintf(key, 24, "recent %d", i);
}

static void page_recent(rep_t *r) {
    recent_t m[RECENT_MAX];
    int n = recent_read(m);
    if (!n) info(r, "No mixes made yet", "");
    for (int i = 0; i < n; ++i) {
        char title[160], sub[64], c[24];
        recent_row(&m[i], i, title, sub, c);
        row(r, "list", "mix", title, sub, c);
    }
}

/* Mix Length's page: a row a length, the one chosen marked. */
static void page_lengths(rep_t *r) {
    for (unsigned i = 0; i < sizeof LENGTHS / sizeof *LENGTHS; ++i) {
        char t[24], c[8];
        snprintf(t, sizeof t, "%d minutes", LENGTHS[i]);
        snprintf(c, sizeof c, "%d", LENGTHS[i]);
        row(r, "action", "length", t, LENGTHS[i] == length_min ? "Chosen" : "", c);
    } /* asked again after each choice, so the mark moves at once */
}

static void act_length(rep_t *r, const char *ctx) {
    int m = atoi(ctx);
    char t[8];
    if (!length_ok(m) || m == length_min) return;
    length_min = m, mx.key[0] = 0; /* every mix made again at its next open */
    int k = snprintf(t, sizeof t, "%d\n", m);
    mkdir(R(APP_DIR), 0755);
    if (!put_file(R(LENGTH), t, (size_t)k))
        snprintf(r->msg, sizeof r->msg, "Can't write to the card");
}

static void page_groups(rep_t *r, int artists, const char *cursor) {
    if (!lib_load(0)) {
        info(r, "No Library yet: run Update Library", "");
        return;
    }
    int off = atoi(cursor), n = artists ? lib.nartists : lib.nalbums;
    const group_t *g = artists ? lib.artists : lib.albums;
    if (!off) row(r, "search", "", "Search", "", "");
    if (!n) info(r, artists ? "No artists are tagged" : "No albums are tagged", "");
    int i = off;
    for (char c[24]; i < n && r->count < ROWS; ++i) {
        snprintf(c, sizeof c, "%s %08x", artists ? "artist" : "album", g[i].hash);
        row(r, "list", "mix", lib_str(g[i].name), lib_str(g[i].artist), c);
    }
    if (i < n)
        snprintf(r->cursor, sizeof r->cursor, "%d", i), snprintf(r->msg, sizeof r->msg, "pages");
}

/* A song's row: its title, its artist (and note) as the subtitle, a press making a mix like it. */
static void song_row(rep_t *r, void *db, const song_t *s, const char *note) {
    char path[1024], title[128], artist[128], sub[300], c[24];
    if (!song_text(db, s->id, path, sizeof path, title, sizeof title, artist, sizeof artist))
        return;
    snprintf(sub, sizeof sub, "%s%s%s", artist, artist[0] && note[0] ? " \xc2\xb7 " : "", note);
    snprintf(c, sizeof c, "song %u", s->id);
    row(r, "list", "mix", title, sub, c);
}

/* From a Song: every song of the Library, a window of ROWS from the cursor (an index into lib.v,
 * which is in id order), Search first. ponytail: in the Library's order, not by title; Search
 * finds one by name. */
static void page_songs(rep_t *r, const char *cursor) {
    if (!lib_load(0)) {
        info(r, "No Library yet: run Update Library", "");
        return;
    }
    int off = atoi(cursor), i = off;
    void *db = db_open();
    if (!off) row(r, "search", "", "Search", "", "");
    for (; i < lib.n && r->count < ROWS; ++i) song_row(r, db, &lib.v[i], "");
    if (db) db_close(db);
    if (i < lib.n)
        snprintf(r->cursor, sizeof r->cursor, "%d", i), snprintf(r->msg, sizeof r->msg, "pages");
}

static int by_plays(const void *a, const void *b) {
    const song_t *x = &lib.v[*(const int *)a], *y = &lib.v[*(const int *)b];
    return x->plays != y->plays ? (int)y->plays - (int)x->plays : x->recency - y->recency;
}

/* The songs with a count, into lib.v, the most played first (the newest first among equals), and
 * their number in *n; 0 without the memory. Freed by the caller. */
static int *most_played(int *n) {
    int *o = malloc((size_t)(lib.n + 1) * sizeof *o);
    *n = 0;
    for (int i = 0; o && i < lib.n; ++i)
        if (lib.v[i].plays) o[(*n)++] = i;
    if (o) qsort(o, (size_t)*n, sizeof *o, by_plays);
    return o;
}

/* Most Played: the songs with a count, the most played first, a window of ROWS from the cursor.
 * Q2 Pod keeps 512 counts, read again for the first window only, so the later ones follow the
 * same order. */
static void page_played(rep_t *r, const char *cursor) {
    if (!lib_load(!atoi(cursor))) {
        info(r, "No Library yet: run Update Library", "");
        return;
    }
    int off = atoi(cursor), n, *o = most_played(&n);
    if (!o) return;
    if (!n) info(r, "Play some music first", "This list is made from play counts");
    void *db = db_open();
    int i = off;
    for (char note[24]; i < n && r->count < ROWS; ++i)
        snprintf(note, sizeof note, "%u play%s", lib.v[o[i]].plays,
                 lib.v[o[i]].plays > 1 ? "s" : ""),
            song_row(r, db, &lib.v[o[i]], note);
    if (db) db_close(db);
    free(o);
    if (i < n)
        snprintf(r->cursor, sizeof r->cursor, "%d", i), snprintf(r->msg, sizeof r->msg, "pages");
}

typedef struct {
    rep_t *r;
    void *db;
    const char *text;
} find_t;
/* A song whose title has the text, listed while the rows last (db_page's row callback). */
static int song_found(void *ctx, void *st) {
    find_t *f = ctx;
    int at = lib_find((unsigned)col_i(st, 0));
    const char *title = col_s(st, 1);
    if (at >= 0 && strcasestr(title[0] && strcmp(title, "(null)") ? title : col_s(st, 2), f->text))
        song_row(f->r, f->db, &lib.v[at], "");
    return f->r->count >= ROWS;
}

static void page_search(rep_t *r, const char *text) {
    if (!lib_load(0)) {
        info(r, "No Library yet: run Update Library", "");
        return;
    }
    char c[24];
    int albums = 0, room = ROWS - SONG_ROWS; /* artists leave albums half of their room */
    for (int i = 0; i < lib.nalbums && albums < room / 2; ++i)
        albums += strcasestr(lib_str(lib.albums[i].name), text) ||
                  strcasestr(lib_str(lib.albums[i].artist), text);
    for (int i = 0; i < lib.nartists && r->count < room - albums; ++i)
        if (strcasestr(lib_str(lib.artists[i].name), text))
            snprintf(c, sizeof c, "artist %08x", lib.artists[i].hash),
                row(r, "list", "mix", lib_str(lib.artists[i].name), "Artist", c);
    for (int i = 0; i < lib.nalbums && r->count < room; ++i)
        if (strcasestr(lib_str(lib.albums[i].name), text) ||
            strcasestr(lib_str(lib.albums[i].artist), text))
            snprintf(c, sizeof c, "album %08x", lib.albums[i].hash),
                row(r, "list", "mix", lib_str(lib.albums[i].name), lib_str(lib.albums[i].artist),
                    c);
    void *db = db_open();
    unsigned last = 0;
    find_t f = { r, db, text };
    if (db)
        db_page(db,
                "select id,name,filename from songtable where id>? and " MUSIC_SQL
                " order by id limit 500",
                &last, song_found, &f),
            db_close(db);
    if (!r->count) info(r, "Nothing has that name", "");
}

static void page_scan(rep_t *r) {
    scan_t s;
    char a[16], b[16], sub[96];
    int ok = scan_read(&s);
    reap();
    if (scanner > 0) {
        int listen = ok && !strcmp(s.phase, "listen");
        snprintf(sub, sizeof sub, "%s of %s", commas(s.done, a), commas(s.total, b));
        const char *title = listen ? "Listening" : "Checking your songs";
        if (has_cap("progress")) {
            char pml[16];
            snprintf(pml, sizeof pml, "%d", s.total ? (int)(1000LL * s.done / s.total) : 0);
            row6(r, "progress", "", title, s.total ? sub : "", "", pml);
        } else
            info(r, title, s.total ? sub : "");
        if (listen && s.left >= 0) {
            long m = (s.left + 59) / 60;
            if (m >= 60)
                snprintf(sub, sizeof sub, "About %ld h %ld min left", m / 60, m % 60);
            else
                snprintf(sub, sizeof sub, "About %ld min left", m);
            info(r, sub, "Keep the Q2 charging for a big library");
        }
        row(r, "action", "scanstop", "Stop Listening", "What's been heard is kept", "");
        snprintf(r->msg, sizeof r->msg, "refresh");
        return;
    }
    int heard = 0, n = lib_load(1);
    for (int i = 0; i < n; ++i) heard += profs_find(&lib.profs, lib.v[i].pkey) != 0; /* or tried */
    snprintf(sub, sizeof sub, "%s of %s", commas(heard, a), commas(n, b));
    info(r, "Songs heard", sub);
    info(r, "Heard songs make the sound mixes", "From a Song, Album or Artist, More Like This");
    static const char *const ENDS[] = { [END_CARD] = "Stopped: the card went away",
                                        [END_FFMPEG] = "Stopped: this Q2 has no ffmpeg",
                                        [END_LIBRARY] = "Stopped: the Library was updating",
                                        [END_NEWER] = "Stopped: update Mixtape first" };
    if (ok && !strcmp(s.phase, "end") && s.left > 0 && s.left <= END_NEWER && ENDS[s.left])
        info(r, ENDS[s.left], "");
    if (n)
        row(r, "action", "scanstart", heard < n ? "Listen Now" : "Listen for New Songs",
            "30 s from the middle of each song not heard yet", "");
    else
        info(r, "No Library yet: run Update Library", "");
    info(r, "A computer is quicker", "See github.com/DiamondBond/q2-mixtape");
}

/* ListenBrainz's page: its username, then its picks once there is one. */
static void page_account(rep_t *r) {
    char user[80];
    account(user, sizeof user);
    if (has_cap("field"))
        row(r, "field", "lbuser", "Username:", user[0] ? user : "Not set", "");
    else
        info(r, "Update Q2 Pod to enter a username", "");
    if (user[0])
        row(r, "list", "mix", "Recommendations", "Its picks for you, from your card",
            "listenbrainz");
}

/* The library's song at path, by its key in memory (songtable has no index on paths); -1 for
 * none. */
static int song_at(const char *path) {
    unsigned long long key = prof_key(path);
    for (int i = 0; i < lib.n; ++i)
        if (lib.v[i].pkey == key) return i;
    return -1;
}

/* Now Playing's ⋯ while a Mixtape plays (q2app's more=): mixes like the song playing, its album
 * and its artist. */
static void page_more(rep_t *r) {
    char path[1024] = "", c[24], t[300];
    FILE *f = fopen(R(PLAYING), "rb");
    if (f && fgets(path, sizeof path, f)) path[strcspn(path, "\r\n")] = 0;
    if (f) fclose(f);
    int at = path[0] && lib_load(0) ? song_at(path) : -1;
    unsigned id = at >= 0 ? lib.v[at].id : 0;
    char title[128] = "", artist[128] = "", p[1024];
    void *db = at >= 0 ? db_open() : 0;
    if (db)
        song_text(db, id, p, sizeof p, title, sizeof title, artist, sizeof artist), db_close(db);
    if (at < 0) {
        info(r, "Nothing from the Library is playing", "");
        return;
    }
    const song_t *s = &lib.v[at];
    const group_t *al = group_of(lib.albums, lib.nalbums, s->album),
                  *ar = group_of(lib.artists, lib.nartists, s->artist);
    snprintf(c, sizeof c, "song %u", id);
    snprintf(t, sizeof t, "Like \xe2\x80\x9c%s\xe2\x80\x9d", title);
    row(r, "list", "mix", t, "Songs that sound like this one", c);
    if (al) {
        snprintf(c, sizeof c, "album %08x", al->hash),
            snprintf(t, sizeof t, "From %s", lib_str(al->name));
        row(r, "list", "mix", t, "Songs that sound like its album", c);
    }
    if (ar) {
        snprintf(c, sizeof c, "artist %08x", ar->hash),
            snprintf(t, sizeof t, "From %s", lib_str(ar->name));
        row(r, "list", "mix", t, "Songs that sound like the artist's", c);
    }
}

static void handle(char **a, int n, rep_t *r) {
    const char *op = n > 1 ? a[1] : "", *x = n > 2 ? a[2] : "";
    snprintf(r->status, sizeof r->status, "ok");
    if (!strcmp(op, "menu"))
        page_menu(r);
    else if (!strcmp(op, "mix"))
        page_mix(r, x);
    else if (!strcmp(op, "albums") || !strcmp(op, "artists"))
        page_groups(r, op[1] == 'r', x);
    else if (!strcmp(op, "songs"))
        page_songs(r, x);
    else if (!strcmp(op, "played"))
        page_played(r, x);
    else if (!strcmp(op, "search"))
        page_search(r, x);
    else if (!strcmp(op, "scan"))
        page_scan(r);
    else if (!strcmp(op, "lengths"))
        page_lengths(r);
    else if (!strcmp(op, "length"))
        act_length(r, x);
    else if (!strcmp(op, "online"))
        page_online(r);
    else if (!strcmp(op, "options"))
        page_options(r);
    else if (!strcmp(op, "recent"))
        page_recent(r);
    else if (!strcmp(op, "listenbrainz"))
        page_account(r);
    else if (!strcmp(op, "lbuser")) {
        if (!account_set(x)) {
            snprintf(r->status, sizeof r->status, "error");
            snprintf(r->msg, sizeof r->msg, "Can't write to the card");
        } else {
            if (!strcmp(mx.key, "listenbrainz"))
                mx.key[0] = 0; /* the last user's mix: asked again when opened */
            page_account(r);
        }
    } else if (!strcmp(op, "more"))
        page_more(r);
    else if (!strcmp(op, "play"))
        act_play(r, x);
    else if (!strcmp(op, "strike"))
        act_strike(r, x);
    else if (!strcmp(op, "reroll"))
        act_reroll(r, x);
    else if (!strcmp(op, "save"))
        act_save(r, x);
    else if (!strcmp(op, "scanstart")) {
        if (lib_load(0)) scan_start();
    } else if (!strcmp(op, "scanstop"))
        scan_stop();
    else
        snprintf(r->status, sizeof r->status, "unsupported");
}

/* ---- The mix verb ------------------------------------------------------------------------- */

/* q2-mixtape mix: the mixes for another card app (Deck), as JSON on stdout, made by what the pages
 * use (README's For other apps). It may run while the app does and shares only the card's files
 * with it: a new mix goes into Recent Mixes and a save into Playlists as the pages' do, each file
 * written whole. The app's socket, covers, queue and state are left alone. */

static void jstr(const char *s) {
    putchar('"');
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            printf("\\%c", c);
        else if (c < ' ')
            printf("\\u%04x", c);
        else
            putchar(c);
    }
    putchar('"');
}

/* A song: songtable's id, its path on the card ("" when it isn't there), title, artist, length
 * in seconds (0 unknown) and, for Most Played, its plays. */
static void song_json(unsigned id, const char *path, const char *title, const char *artist, int sec,
                      int plays) {
    printf("{\"id\":%u,\"path\":", id), jstr(path);
    printf(",\"title\":"), jstr(title), printf(",\"artist\":"), jstr(artist);
    printf(",\"sec\":%d", sec);
    if (plays) printf(",\"plays\":%d", plays);
    putchar('}');
}

static void mix_json(void) {
    char name[160];
    tape_name(name, sizeof name, mx.key, mx.name);
    printf("{\"key\":"), jstr(mx.key), printf(",\"name\":"), jstr(mx.len ? name : "");
    printf(",\"said\":"), jstr(mx.len ? "" : mx.said), printf(",\"songs\":[");
    for (int i = 0; i < mx.len; ++i)
        fputs(i ? "," : "", stdout), song_json(mx.id[i], mx.row[i].path, mx.row[i].title,
                                               mx.row[i].artist, mx.row[i].sec, 0);
    printf("]}\n");
}

/* The menu's rows that change: Your mix for the day, Recent Mixes, the accounts set, and how many
 * of the Library's songs are heard. */
static void menu_json(void) {
    char day[32], sub[64], key[24], title[160], user[80];
    recent_t m[RECENT_MAX];
    int n = recent_read(m), songs = lib_load(1), heard = 0;
    for (int i = 0; i < songs; ++i) heard += profs_find(&lib.profs, lib.v[i].pkey) != 0;
    printf("{\"today\":");
    if (today_row(day, sub, key))
        printf("{\"name\":"), jstr(day), printf(",\"sub\":"), jstr(sub), printf(",\"key\":"),
            jstr(key), putchar('}');
    else
        printf("null");
    printf(",\"recent\":[");
    for (int i = 0; i < n; ++i) {
        recent_row(&m[i], i, title, sub, key);
        printf("%s{\"name\":", i ? "," : ""), jstr(title), printf(",\"sub\":"), jstr(sub);
        printf(",\"key\":"), jstr(key), putchar('}');
    }
    account(user, sizeof user);
    /* Similar Artists needs no account, so it is always on the menu */
    printf("],\"lastfm\":true,\"listenbrainz\":%s,\"heard\":%d,\"songs\":%d}\n",
           user[0] ? "true" : "false", heard, songs);
}

static void played_json(void) {
    int n = 0, k = 0, *o = lib_load(1) ? most_played(&n) : 0;
    void *db = n ? db_open() : 0;
    printf("{\"key\":\"played\",\"name\":\"Most Played\",\"said\":");
    jstr(!lib.n ? "No Library yet: run Update Library"
         : !o   ? "Not enough memory"
         : !n   ? "Play some music first"
                : "");
    printf(",\"songs\":[");
    for (int i = 0; db && i < n; ++i) {
        char path[1024], title[128], artist[128];
        const song_t *s = &lib.v[o[i]];
        if (song_text(db, s->id, path, sizeof path, title, sizeof title, artist, sizeof artist))
            fputs(k++ ? "," : "", stdout), song_json(s->id, path, title, artist, s->sec, s->plays);
    }
    printf("]}\n");
    if (db) db_close(db);
    free(o);
}

static int usage(void) {
    fputs("usage: q2-mixtape mix [played | MIX [reroll | save ID...]]\n"
          "MIX: shuffle, forgotten, never, deep, lastfm, listenbrainz, recent N,\n"
          "     song ID|PATH, album HEX|PATH, artist HEX|PATH\n",
          stderr);
    return 2;
}

/* argv: what follows "mix". The menu with nothing; a mix made, as its page makes it; with reroll
 * and its songs' ids, that mix re-rolled (nothing struck); with save, saved as its page saves it.
 * A song's path for song, album or artist makes the mix from it, its album or its artist, as More
 * Like This does. */
int mix_main(int argc, char **argv) {
    static rep_t r;
    char key[48], gen[16];
    unsigned ids[MX_MAX], h;
    int i = 1, n = 0;
    length_read();
    if (!argc) return menu_json(), 0;
    if (argc == 1 && !strcmp(argv[0], "played")) return played_json(), 0;
    const char *kind = argv[0];
    int seed = !strcmp(kind, "song") || !strcmp(kind, "album") || !strcmp(kind, "artist");
    if (!seed && strcmp(kind, "recent"))
        snprintf(key, sizeof key, "%s", kind);
    else if (argc < 2)
        return usage();
    else if (i = 2, seed && argv[1][0] == '/') {
        int at = lib_load(1) ? song_at(argv[1]) : -1;
        const song_t *s = at >= 0 ? &lib.v[at] : 0;
        unsigned artist = s ? (s->artist ? s->artist : s->album_artist) : 0;
        if (!s || (kind[1] == 'r' && !artist)) {
            snprintf(mx.said, sizeof mx.said, "%s",
                     !lib.n ? "No Library yet: run Update Library"
                     : !s   ? "That song isn't in the Library now"
                            : "That artist isn't in the Library now");
            return mix_json(), 0;
        }
        if (kind[0] == 's')
            snprintf(key, sizeof key, "song %u", s->id);
        else
            snprintf(key, sizeof key, "%s %08x", kind, kind[1] == 'l' ? s->album : artist);
    } else
        snprintf(key, sizeof key, "%s %s", kind, argv[1]);
    if (key[0] == 'r' ? key[7] < '0' || key[7] > '9' : kind_of(key, &h) < 0) return usage();
    const char *op = i < argc ? argv[i++] : "";
    for (char *e; i < argc && n < MX_MAX; ++i, ++n)
        if (!(ids[n] = (unsigned)strtoul(argv[i], &e, 10)) || *e) return usage();
    if (i < argc || (*op && ((strcmp(op, "reroll") && strcmp(op, "save")) || !n || key[0] == 'r')))
        return usage();
    if (!*op) {
        if (key[0] == 'r')
            recall(atoi(key + 7));
        else if (craft(key, 0), mx.pending) { /* the answer, then the mix */
            pthread_join(nw.t, 0), nw.running = 0;
            craft(key, 0);
        }
        return mix_json(), 0;
    }
    int k = kind_of(key, &h);
    if (k >= MIX_SIMILAR && op[0] == 'r') { /* this process has no picks to re-roll from */
        char user[80] = "", names[SIM_TOP][96];
        int n = 0;
        if (k == MIX_LB) {
            account(user, sizeof user);
            net_listenbrainz(user, &mx.net);
        } else if (lib_load(1) && (n = similar_names(names)))
            net_similar(names, n, &mx.net);
    }
    snprintf(gen, sizeof gen, "%d", ++mx.gen);
    if (!reopen(key, ids, n)) {
        if (op[0] == 's')
            return printf("{\"saved\":false,\"said\":"), jstr(mx.said), printf("}\n"), 0;
        craft(key, 1); /* a song gone: a new mix, as the page's Re-roll makes then */
    } else if (op[0] == 's')
        return printf("{\"saved\":%s,\"said\":", act_save(&r, gen) ? "true" : "false"), jstr(r.msg),
               printf("}\n"), 0;
    else
        act_reroll(&r, gen);
    return mix_json(), 0;
}

/* ---- The socket --------------------------------------------------------------------------- */

static int unescape(char *s) {
    char *o = s;
    for (; *s; ++o) {
        if (*s != '%') {
            *o = *s++;
            continue;
        }
        unsigned v;
        if (sscanf(s + 1, "%2x", &v) != 1 || !s[1] || !s[2] || !v) return 0;
        *o = (char)v, s += 3;
    }
    *o = 0;
    return 1;
}

static void serve_one(int fd) {
    static char req[REQ_MAX + 1];
    static rep_t r;
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int n = 0;
    for (int got; n < REQ_MAX && (got = (int)read(fd, req + n, (size_t)(REQ_MAX - n))) > 0;)
        n += got;
    req[n] = 0;
    r.n = r.count = 0, r.status[0] = r.msg[0] = r.cursor[0] = 0;
    char *a[16], *line = !strncmp(req, "Q2SPOT/1\n", 9) ? req + 9 : 0;
    int k = 0;
    if (line) {
        line[strcspn(line, "\n")] = 0;
        for (char *s = line; s && k < 16;) a[k++] = strsep(&s, "\t");
        for (int i = 0; i < k; ++i)
            if (!unescape(a[i])) k = 0;
    }
    if (k >= 2)
        handle(a, k, &r);
    else
        snprintf(r.status, sizeof r.status, "bad");
    char head[512], m[300], cu[64], id[32] = "0";
    if (k) snprintf(id, sizeof id, "%.20s", a[0]);
    int mn = esc(m, sizeof m, r.msg, 120), cn = esc(cu, sizeof cu, r.cursor, 24);
    m[mn < 0 ? 0 : mn] = 0, cu[cn < 0 ? 0 : cn] = 0;
    int h = snprintf(head, sizeof head, "Q2SPOT/1\n%s\t%s\t%s\t%s\n", id, r.status, m, cu);
    if (write(fd, head, (size_t)h) == h && r.n) {
        for (int at = 0, w; at < r.n; at += w)
            if ((w = (int)write(fd, r.rows + at, (size_t)(r.n - at))) <= 0) break;
    }
    close(fd);
}

int serve(void) {
    struct sigaction sa = { 0 };
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sockaddr_un addr = { AF_UNIX, "" };
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", R(SOCK));
    unlink(addr.sun_path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&addr, sizeof addr) || listen(s, 4)) return 1;
    hold(0);
    length_read();
    time_t last = time(0);
    int idle = IDLE_S;
#ifdef HOST /* the checks wait seconds, not minutes */
    if (getenv("MIXTAPE_IDLE_S")) idle = atoi(getenv("MIXTAPE_IDLE_S"));
#endif
    while (!quit) {
        struct pollfd p = { s, POLLIN, 0 };
        int k = poll(&p, 1, 1000);
        reap();
        if (k > 0) {
            int fd = accept(s, 0, 0);
            if (fd >= 0) serve_one(fd), last = time(0);
        }
        if (time(0) - last > idle && scanner <= 0 && !(nw.running && !nw.done)) break;
    }
    covers_stop();
    covers_clear();
    scan_stop();
    close(s);
    unlink(addr.sun_path);
    unlink(R(STATE));
    /* Stopped, not idle, where the firmware doesn't list playkept: Q2 Pod started again (back from
     * Rockbox) would take a .play left behind for a new one and play the old mix. Idle, or with
     * playkept, it stays, as Q2 Pod writes .playing (More Like This) only while it is there.
     * ponytail: without playkept, after a stop that Q2 Pod outlives (USB storage, Stop Streaming
     * Services) More Like This keeps the song of the stop, and Q2 Pod restarted by a crash still
     * plays the old mix; firmware with playkept fixes both. */
    if (quit && !has_cap("playkept")) unlink(R(PLAY));
    return 0;
}
