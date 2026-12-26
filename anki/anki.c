#include <skald.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <time.h>

#define ANKI_TEXT_CAP 8192
#define ANKI_DECK_NAME 256
#define ANKI_LEARN_STEP_1 60
#define ANKI_LEARN_STEP_2 600
#define ANKI_START_FACTOR 2500
#define ANKI_MIN_FACTOR 1300
#define ANKI_SUB_COLOR sk_color_lerp(COLOR_BG, SK_WHITE, 0.62f)

typedef struct {
  long long id;
  char name[ANKI_DECK_NAME];
  int due;
} AnkiDeck;

typedef struct {
  long long id;
  long long due;
  long long due_ts;
  long long ivl;
  long long factor;
  int queue;
  int reps;
  int lapses;
  int odid;
  int cloze;
  char *flds;
} AnkiCard;

typedef enum { ANKI_VIEW_DECKS, ANKI_VIEW_CARD, ANKI_VIEW_INFO } AnkiView;

typedef enum { ANKI_SIDE_QUESTION, ANKI_SIDE_ANSWER } AnkiSide;

static AnkiView g_view = ANKI_VIEW_DECKS;
static AnkiSide g_side = ANKI_SIDE_QUESTION;
static bool g_focus_mode;
static bool g_big_mode;
static bool g_open_settings_applied;
static SkRect g_normal_bounds;
static SkTimer g_session_timer;
static double g_today_ms;
static int g_today_reviewed;
static int g_today_again;
static int g_today_day;
static long long g_crt = 0;

static void stats_save(void);
static void stats_check_day(void);
static void anki_toggle_big_mode(void);

static void anki_apply_open_settings(void) {
  if (g_open_settings_applied)
    return;
  g_open_settings_applied = true;
  if (sk_config_setting_get_bool("anki.open_fullscreened"))
    anki_toggle_big_mode();
  if (sk_config_setting_get_bool("anki.open_hidden"))
    g_focus_mode = true;
}

static AnkiDeck *g_decks;
static const char **g_deck_items;
static int g_deck_count;
static int g_deck_cap;

static AnkiCard *g_cards;
static int g_card_count;
static int g_card_cap;
static int g_card_pos;
static char g_deck_name[ANKI_DECK_NAME];

static SkTimer g_answer_timer;
static char g_qtext[ANKI_TEXT_CAP];
static char g_atext[ANKI_TEXT_CAP];
static char g_abody[ANKI_TEXT_CAP];

#define ANKI_CLOZE_SEGS 128
static SkTextSegment g_cloze_segs[ANKI_CLOZE_SEGS];
static int g_cloze_seg_count;
static char g_cloze_pool[ANKI_TEXT_CAP];
static size_t g_cloze_pool_len;
static long long g_last_revlog_ms;
static bool g_revlog_init;

static bool anki_db_path(char *out, size_t n) {
  const char *home = sk_path_user();
  if (!home || !home[0])
    return false;
#if defined(_WIN32)
  snprintf(out, n, "%s/AppData/Roaming/Anki2/User 1/collection.anki2", home);
#elif defined(__APPLE__)
  snprintf(out, n,
           "%s/Library/Application Support/Anki2/User 1/collection.anki2",
           home);
#else
  snprintf(out, n, "%s/.local/share/Anki2/User 1/collection.anki2", home);
#endif
  return true;
}

static bool db_open(const char *path, int flags, sqlite3 **out) {
  *out = NULL;
  if (sk_sqlite3_open_v2(path, out, flags, NULL) != SQLITE_OK) {
    if (*out)
      sk_sqlite3_close(*out);
    *out = NULL;
    return false;
  }
  return true;
}

static void load_crt(sqlite3 *db) {
  sqlite3_stmt *st = NULL;
  if (sk_sqlite3_prepare_v2(db, "SELECT crt FROM col;", -1, &st, NULL) !=
      SQLITE_OK)
    return;
  if (sk_sqlite3_step(st) == SQLITE_ROW)
    g_crt = (long long)sk_sqlite3_column_int64(st, 0);
  sk_sqlite3_finalize(st);
}

static long long due_to_ts(long long now, int queue, long long due) {
  if (queue == 1 || queue == 3)
    return due;
  if (queue == 2) {
    if (g_crt > 0 && due >= 0 && due < g_crt)
      return g_crt + due * 86400;
    return due;
  }
  return now;
}

static void free_decks(void) {
  free(g_decks);
  free(g_deck_items);
  g_decks = NULL;
  g_deck_items = NULL;
  g_deck_count = 0;
  g_deck_cap = 0;
}

static void free_cards(void) {
  for (int i = 0; i < g_card_count; i++)
    free(g_cards[i].flds);
  free(g_cards);
  g_cards = NULL;
  g_card_count = 0;
  g_card_cap = 0;
  g_card_pos = 0;
}

static bool decks_reserve(int needed) {
  if (needed <= g_deck_cap)
    return true;
  int cap = g_deck_cap ? g_deck_cap * 2 : 32;
  while (cap < needed)
    cap *= 2;
  AnkiDeck *d = realloc(g_decks, (size_t)cap * sizeof(*d));
  if (!d)
    return false;
  g_decks = d;
  const char **it = realloc(g_deck_items, (size_t)cap * sizeof(*it));
  if (!it)
    return false;
  g_deck_items = it;
  g_deck_cap = cap;
  return true;
}

static bool cards_reserve(int needed) {
  if (needed <= g_card_cap)
    return true;
  int cap = g_card_cap ? g_card_cap * 2 : 64;
  while (cap < needed)
    cap *= 2;
  AnkiCard *c = realloc(g_cards, (size_t)cap * sizeof(*c));
  if (!c)
    return false;
  g_cards = c;
  g_card_cap = cap;
  return true;
}

static int deck_cmp(const void *a, const void *b) {
  const AnkiDeck *da = (const AnkiDeck *)a;
  const AnkiDeck *db = (const AnkiDeck *)b;
  return strcmp(da->name, db->name);
}

static void load_decks(void) {
  free_decks();
  char path[1024];
  if (!anki_db_path(path, sizeof(path))) {
    fprintf(stderr, "anki: could not resolve the home directory\n");
    return;
  }
  sqlite3 *db = NULL;
  if (!db_open(path, SQLITE_OPEN_READONLY, &db)) {
    fprintf(stderr, "anki: could not open collection '%s'\n", path);
    return;
  }
  load_crt(db);
  long long now = (long long)time(NULL);

  sqlite3_stmt *st = NULL;
  if (sk_sqlite3_prepare_v2(db, "SELECT id, name FROM decks;", -1, &st, NULL) ==
      SQLITE_OK) {
    while (sk_sqlite3_step(st) == SQLITE_ROW) {
      const unsigned char *raw = sk_sqlite3_column_text(st, 1);
      if (!raw)
        continue;
      const char *name = (const char *)raw;
      if (strchr(name, '\x1f') || strstr(name, "::"))
        continue;
      if (!decks_reserve(g_deck_count + 1))
        break;
      AnkiDeck *d = &g_decks[g_deck_count++];
      memset(d, 0, sizeof(*d));
      d->id = (long long)sk_sqlite3_column_int64(st, 0);
      snprintf(d->name, sizeof(d->name), "%s", name);
    }
    sk_sqlite3_finalize(st);
  } else {
    fprintf(stderr, "anki: deck query failed: %s\n", sk_sqlite3_errmsg(db));
  }

  st = NULL;
  if (sk_sqlite3_prepare_v2(db,
                            "SELECT did, due, queue, odid, odue FROM cards "
                            "WHERE queue >= 0;",
                            -1, &st, NULL) == SQLITE_OK) {
    while (sk_sqlite3_step(st) == SQLITE_ROW) {
      long long did = (long long)sk_sqlite3_column_int64(st, 0);
      long long due = (long long)sk_sqlite3_column_int64(st, 1);
      int queue = (int)sk_sqlite3_column_int64(st, 2);
      long long odid = (long long)sk_sqlite3_column_int64(st, 3);
      long long odue = (long long)sk_sqlite3_column_int64(st, 4);
      for (int i = 0; i < g_deck_count; i++) {
        if (g_decks[i].id == did) {
          if (due_to_ts(now, queue, odid != 0 ? odue : due) <= now)
            g_decks[i].due++;
          break;
        }
      }
    }
    sk_sqlite3_finalize(st);
  } else {
    fprintf(stderr, "anki: due-count query failed: %s\n",
            sk_sqlite3_errmsg(db));
  }
  if (g_deck_count > 1)
    qsort(g_decks, (size_t)g_deck_count, sizeof(*g_decks), deck_cmp);
  for (int i = 0; i < g_deck_count; i++)
    g_deck_items[i] = g_decks[i].name;
  sk_sqlite3_close(db);
}

static int card_cmp(const void *a, const void *b) {
  const AnkiCard *ca = (const AnkiCard *)a;
  const AnkiCard *cb = (const AnkiCard *)b;
  if (ca->due_ts < cb->due_ts)
    return -1;
  if (ca->due_ts > cb->due_ts)
    return 1;
  if (ca->due < cb->due)
    return -1;
  if (ca->due > cb->due)
    return 1;
  if (ca->id < cb->id)
    return -1;
  if (ca->id > cb->id)
    return 1;
  return 0;
}

static void load_cards(const char *deck_name) {
  free_cards();
  g_deck_name[0] = '\0';
  snprintf(g_deck_name, sizeof(g_deck_name), "%s", deck_name ? deck_name : "");
  char path[1024];
  if (!anki_db_path(path, sizeof(path))) {
    fprintf(stderr, "anki: could not resolve the home directory\n");
    return;
  }
  sqlite3 *db = NULL;
  if (!db_open(path, SQLITE_OPEN_READONLY, &db)) {
    fprintf(stderr, "anki: could not open collection '%s'\n", path);
    return;
  }
  load_crt(db);

  long long deck_id = 0;
  bool found = false;
  sqlite3_stmt *st = NULL;
  if (sk_sqlite3_prepare_v2(db, "SELECT id, name FROM decks;", -1, &st, NULL) ==
      SQLITE_OK) {
    while (sk_sqlite3_step(st) == SQLITE_ROW) {
      const unsigned char *name = sk_sqlite3_column_text(st, 1);
      if (name && strcmp((const char *)name, g_deck_name) == 0) {
        deck_id = (long long)sk_sqlite3_column_int64(st, 0);
        found = true;
        break;
      }
    }
    sk_sqlite3_finalize(st);
  } else {
    fprintf(stderr, "anki: deck lookup failed: %s\n", sk_sqlite3_errmsg(db));
  }
  if (!found) {
    sk_sqlite3_close(db);
    return;
  }

  long long now = (long long)time(NULL);
  st = NULL;
  if (sk_sqlite3_prepare_v2(
          db,
          "SELECT c.id, n.flds, c.due, c.queue, c.ivl, c.factor, "
          "c.reps, c.lapses, c.odid, c.odue FROM notes n JOIN "
          "cards c ON n.id = c.nid WHERE c.did = ? AND "
          "c.queue >= 0;",
          -1, &st, NULL) == SQLITE_OK) {
    sk_sqlite3_bind_int64(st, 1, deck_id);
    while (sk_sqlite3_step(st) == SQLITE_ROW) {
      int queue = (int)sk_sqlite3_column_int64(st, 3);
      long long odid = (long long)sk_sqlite3_column_int64(st, 8);
      long long odue = (long long)sk_sqlite3_column_int64(st, 9);
      long long due =
          odid != 0 ? odue : (long long)sk_sqlite3_column_int64(st, 2);
      long long ts = due_to_ts(now, queue, due);
      if (ts > now)
        continue;
      const unsigned char *flds = sk_sqlite3_column_text(st, 1);
      if (!flds)
        continue;
      if (!cards_reserve(g_card_count + 1))
        break;
      AnkiCard *c = &g_cards[g_card_count++];
      memset(c, 0, sizeof(*c));
      c->id = (long long)sk_sqlite3_column_int64(st, 0);
      c->due = due;
      c->due_ts = ts;
      c->ivl = (long long)sk_sqlite3_column_int64(st, 4);
      c->factor = (long long)sk_sqlite3_column_int64(st, 5);
      c->queue = queue;
      c->reps = (int)sk_sqlite3_column_int64(st, 6);
      c->lapses = (int)sk_sqlite3_column_int64(st, 7);
      c->odid = (int)odid;
      c->cloze = strstr((const char *)flds, "{{c") != NULL;
      size_t flen = strlen((const char *)flds) + 1;
      c->flds = malloc(flen);
      if (!c->flds) {
        g_card_count--;
        continue;
      }
      memcpy(c->flds, flds, flen);
    }
    sk_sqlite3_finalize(st);
  } else {
    fprintf(stderr, "anki: card query failed: %s\n", sk_sqlite3_errmsg(db));
  }
  sk_sqlite3_close(db);
  if (g_card_count > 1)
    qsort(g_cards, (size_t)g_card_count, sizeof(*g_cards), card_cmp);
}

static void append_n(const char *s, size_t n, char *out, size_t cap,
                     size_t *o) {
  for (size_t i = 0; i < n && *o + 1 < cap; i++)
    out[(*o)++] = s[i];
}

static bool ci_starts(const char *s, size_t n, const char *prefix) {
  size_t len = strlen(prefix);
  if (n < len)
    return false;
  for (size_t i = 0; i < len; i++) {
    unsigned char a = (unsigned char)s[i];
    unsigned char b = (unsigned char)prefix[i];
    if (tolower(a) != tolower(b))
      return false;
  }
  return true;
}

static bool tag_is_break(const char *t, size_t n) {
  size_t k = 0;
  while (k < n && (t[k] == '/' || isspace((unsigned char)t[k])))
    k++;
  if (k >= n)
    return false;
  static const char *const breaks[] = {"br", "p",  "div", "li", "tr",
                                       "ul", "ol", "h1",  "h2", "h3",
                                       "h4", "h5", "h6"};
  for (size_t i = 0; i < sizeof(breaks) / sizeof(breaks[0]); i++) {
    size_t len = strlen(breaks[i]);
    if (ci_starts(t + k, n - k, breaks[i]) &&
        (k + len >= n || !isalnum((unsigned char)t[k + len])))
      return true;
  }
  return false;
}

static void cloze_append(const char *inner, size_t n, bool answer, char *out,
                         size_t cap, size_t *o) {
  size_t p = 0;
  while (p < n && (inner[p] == 'c' || inner[p] == 'C'))
    p++;
  while (p < n && isdigit((unsigned char)inner[p]))
    p++;
  size_t sep1 = SIZE_MAX;
  for (size_t i = p; i + 1 < n; i++) {
    if (inner[i] == ':' && inner[i + 1] == ':') {
      sep1 = i + 2;
      break;
    }
  }
  size_t sep2 = SIZE_MAX;
  if (sep1 != SIZE_MAX) {
    for (size_t i = sep1; i + 1 < n; i++) {
      if (inner[i] == ':' && inner[i + 1] == ':') {
        sep2 = i;
        break;
      }
    }
  }
  if (answer) {
    size_t start = sep1 != SIZE_MAX ? sep1 : p;
    size_t end = sep2 != SIZE_MAX ? sep2 : n;
    append_n(inner + start, end - start, out, cap, o);
  } else if (sep2 != SIZE_MAX && sep2 + 2 < n) {
    append_n(inner + sep2 + 2, n - sep2 - 2, out, cap, o);
  } else {
    append_n("...", 3, out, cap, o);
  }
}

static bool anki_prev_is(const char *out, size_t o, const char *ch) {
  size_t n = strlen(ch);
  return o >= n && memcmp(out + o - n, ch, n) == 0;
}

static void anki_emit(const char *s, size_t n, char *out, size_t *o,
                      size_t cap) {
  if (n == 0 || !s || !*s)
    return;
  bool is_norm = (n == strlen("‖") && memcmp(s, "‖", n) == 0);
  bool is_bar = is_norm || (n == 1 && s[0] == '|');
  if (is_bar) {
    size_t p = *o;
    while (p > 0 && out[p - 1] == ' ')
      p--;
    bool prev_norm = anki_prev_is(out, p, "‖");
    bool prev_bar = prev_norm || (p > 0 && out[p - 1] == '|');
    if (prev_bar) {
      if (is_norm && !prev_norm && p > 0 && out[p - 1] == '|') {
        out[p - 1] = '\0';
        *o = p - 1;
        /* fall through to emit norm */
      } else {
        *o = p;
        return;
      }
    } else {
      *o = p;
    }
  }
  if (*s == ' ' && *o > 0 && out[*o - 1] == ' ')
    return;
  while (n > 0 && *o + 1 < cap && *s) {
    out[(*o)++] = *s++;
    n--;
  }
}

static bool anki_group(const char *src, size_t len, size_t i, size_t *start,
                       size_t *end) {
  if (i >= len || src[i] != '{')
    return false;
  int depth = 1;
  for (size_t j = i + 1; j < len; j++) {
    if (src[j] == '{') {
      depth++;
    } else if (src[j] == '}') {
      if (--depth == 0) {
        *start = i + 1;
        *end = j;
        return true;
      }
    }
  }
  return false;
}

static bool anki_latex_symbol(const char *cmd, size_t len, const char **out) {
  static const struct {
    const char *cmd;
    const char *val;
  } syms[] = {
      {"alpha", "α"},
      {"beta", "β"},
      {"gamma", "γ"},
      {"delta", "δ"},
      {"epsilon", "ε"},
      {"zeta", "ζ"},
      {"eta", "η"},
      {"theta", "θ"},
      {"iota", "ι"},
      {"kappa", "κ"},
      {"lambda", "λ"},
      {"mu", "μ"},
      {"nu", "ν"},
      {"xi", "ξ"},
      {"pi", "π"},
      {"rho", "ρ"},
      {"sigma", "σ"},
      {"tau", "τ"},
      {"upsilon", "υ"},
      {"phi", "φ"},
      {"chi", "χ"},
      {"psi", "ψ"},
      {"omega", "ω"},
      {"Gamma", "Γ"},
      {"Delta", "Δ"},
      {"Theta", "Θ"},
      {"Lambda", "Λ"},
      {"Xi", "Ξ"},
      {"Pi", "Π"},
      {"Sigma", "Σ"},
      {"Phi", "Φ"},
      {"Psi", "Ψ"},
      {"Omega", "Ω"},
      {"infty", "∞"},
      {"times", "×"},
      {"cdot", "·"},
      {"pm", "±"},
      {"mp", "∓"},
      {"leq", "≤"},
      {"geq", "≥"},
      {"neq", "≠"},
      {"approx", "≈"},
      {"equiv", "≡"},
      {"sim", "∼"},
      {"propto", "∝"},
      {"sum", "Σ"},
      {"prod", "Π"},
      {"int", "∫"},
      {"oint", "∮"},
      {"partial", "∂"},
      {"nabla", "∇"},
      {"sqrt", "√"},
      {"rightarrow", "→"},
      {"leftarrow", "←"},
      {"leftrightarrow", "↔"},
      {"Rightarrow", "⇒"},
      {"Leftarrow", "⇐"},
      {"to", "→"},
      {"hbar", "ℏ"},
      {"ell", "ℓ"},
      {"Re", "ℜ"},
      {"Im", "ℑ"},
      {"forall", "∀"},
      {"exists", "∃"},
      {"in", "∈"},
      {"notin", "∉"},
      {"subset", "⊂"},
      {"supset", "⊃"},
      {"cup", "∪"},
      {"cap", "∩"},
      {"emptyset", "∅"},
      {"angle", "∠"},
      {"perp", "⊥"},
      {"parallel", "∥"},
      {"lVert", "‖"},
      {"rVert", "‖"},
      {"Vert", "‖"},
      {"vert", "|"},
      {"lvert", "|"},
      {"rvert", "|"},
      {"langle", "⟨"},
      {"rangle", "⟩"},
      {"lfloor", "⌊"},
      {"rfloor", "⌋"},
      {"lceil", "⌈"},
      {"rceil", "⌉"},
      {"mid", "|"},
      {"cdots", "⋯"},
      {"ldots", "…"},
      {"dots", "…"},
      {"times", "×"},
      {"deg", "°"},
      {"pow", "^"},
      {"hat", "^"},
      {"vec", "^"},
      {"overline", "^"},
      {"quad", " "},
      {"qquad", "  "},
  };

  for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
    if (strlen(syms[i].cmd) == len && strncmp(cmd, syms[i].cmd, len) == 0) {
      *out = syms[i].val;
      return true;
    }
  }
  return false;
}

static void clean_copy_n(const char *src, size_t len, char *out, size_t cap,
                         size_t *o, int cloze_mode, int depth);

static void clean_group(const char *src, size_t start, size_t end, char *out,
                        size_t cap, size_t *o, int cloze_mode, int depth) {
  if (depth < 8)
    clean_copy_n(src + start, end - start, out, cap, o, cloze_mode, depth + 1);
  else
    anki_emit(src + start, end - start, out, o, cap);
}

static void clean_copy_n(const char *src, size_t len, char *out, size_t cap,
                         size_t *o, int cloze_mode, int depth) {
  for (size_t i = 0; i < len && *o + 1 < cap;) {
    if (cloze_mode && i + 1 < len && src[i] == '{' && src[i + 1] == '{') {
      size_t j = i + 2;
      while (j + 1 < len && !(src[j] == '}' && src[j + 1] == '}'))
        j++;
      if (j + 1 < len) {
        cloze_append(src + i + 2, j - i - 2, cloze_mode == 2, out, cap, o);
        i = j + 2;
        continue;
      }
    }
    if (src[i] == '[' && i + 7 <= len && strncmp(src + i, "[sound:", 7) == 0) {
      const char *end = strchr(src + i, ']');
      i = end ? (size_t)(end - src) + 1 : len;
      continue;
    }
    if (src[i] == '<') {
      size_t j = i + 1;
      while (j < len && src[j] != '>')
        j++;
      if (j < len) {
        if (tag_is_break(src + i + 1, j - i - 1) && *o + 1 < cap)
          out[(*o)++] = '\n';
        i = j + 1;
        continue;
      }
    }
    if (src[i] == '&') {
      static const char *const names[] = {"nbsp;", "amp;",  "lt;",
                                          "gt;",   "quot;", "amp;"};
      static const char vals[] = {' ', '&', '<', '>', '"', '&'};
      bool matched = false;
      for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        size_t nl = strlen(names[k]);
        if (i + 1 + nl <= len && strncmp(src + i + 1, names[k], nl) == 0) {
          out[(*o)++] = vals[k];
          i += 1 + nl;
          matched = true;
          break;
        }
      }
      if (matched)
        continue;
    }
    if (src[i] == '$') {
      i++;
      continue;
    }
    if ((src[i] == '^' || src[i] == '_') && i + 1 < len) {
      if (src[i + 1] == '{') {
        size_t start = 0, end = 0;
        if (anki_group(src, len, i + 1, &start, &end)) {
          if (*o + 1 < cap)
            out[(*o)++] = src[i];
          clean_group(src, start, end, out, cap, o, cloze_mode, depth);
          i = end + 1;
          continue;
        }
      } else {
        unsigned char nc = (unsigned char)src[i + 1];
        if (isalnum(nc) || nc == '+' || nc == '-' || nc == '(' || nc == ')') {
          if (*o + 1 < cap)
            out[(*o)++] = src[i];
          out[(*o)++] = src[i + 1];
          i += 2;
          continue;
        }
      }
    }
    if (src[i] == '\\' && i + 1 < len) {
      char c = src[i + 1];
      if (c == '(' || c == ')' || c == '[' || c == ']') {
        i += 2;
        continue;
      }
      if (c == '\\') {
        if (*o + 1 < cap)
          out[(*o)++] = '\n';
        i += 2;
        continue;
      }
      if (c == ',' || c == ';' || c == '!' || c == ' ') {
        if (*o + 1 < cap)
          out[(*o)++] = ' ';
        i += 2;
        continue;
      }
      if (c == '|') {
        anki_emit("‖", strlen("‖"), out, o, cap);
        i += 2;
        continue;
      }
      if (c == '{' || c == '}' || c == '%' || c == '_' ||
          c == '&' || c == '#' || c == '$') {
        if (*o + 1 < cap)
          out[(*o)++] = c;
        i += 2;
        continue;
      }
      if (isalpha((unsigned char)c)) {
        size_t j = i + 1;
        while (j < len && isalpha((unsigned char)src[j]))
          j++;
        size_t clen = j - i - 1;
        const char *name = src + i + 1;
        size_t start = 0, end = 0;
        if ((clen == 5 && strncmp(name, "begin", 5) == 0) ||
            (clen == 3 && strncmp(name, "end", 3) == 0)) {
          while (j < len && src[j] != '}')
            j++;
          i = j < len ? j + 1 : len;
          continue;
        }
        if ((clen == 4 && strncmp(name, "frac", 4) == 0) ||
            (clen == 5 && (strncmp(name, "dfrac", 5) == 0 ||
                           strncmp(name, "tfrac", 5) == 0 ||
                           strncmp(name, "cfrac", 5) == 0))) {
          if (anki_group(src, len, j, &start, &end)) {
            size_t start2 = 0, end2 = 0;
            size_t next = end + 1;
            if (anki_group(src, len, next, &start2, &end2)) {
              clean_group(src, start, end, out, cap, o, cloze_mode, depth);
              if (*o + 1 < cap)
                out[(*o)++] = '/';
              clean_group(src, start2, end2, out, cap, o, cloze_mode, depth);
              i = end2 + 1;
              continue;
            }
          }
        }
        if (clen == 4 && strncmp(name, "sqrt", 4) == 0) {
          if (j < len && src[j] == '[') {
            size_t k = j + 1;
            while (k < len && src[k] != ']')
              k++;
            if (k < len)
              j = k + 1;
          }
          if (anki_group(src, len, j, &start, &end)) {
            anki_emit("√", strlen("√"), out, o, cap);
            bool paren = false;
            for (size_t k = start; k < end; k++) {
              if (src[k] == '+' || src[k] == '-' || src[k] == '/' ||
                  src[k] == '*' || src[k] == '=' || src[k] == ' ') {
                paren = true;
                break;
              }
            }
            if (paren && *o + 1 < cap)
              out[(*o)++] = '(';
            clean_group(src, start, end, out, cap, o, cloze_mode, depth);
            if (paren && *o + 1 < cap)
              out[(*o)++] = ')';
            i = end + 1;
            continue;
          }
        }
        if (clen == 4 && strncmp(name, "text", 4) == 0 ||
            clen == 6 && (strncmp(name, "mathbf", 6) == 0 ||
                          strncmp(name, "mathit", 6) == 0 ||
                          strncmp(name, "mathrm", 6) == 0) ||
            clen == 7 && strncmp(name, "mathcal", 7) == 0 ||
            clen == 12 && strncmp(name, "operatorname", 12) == 0 ||
            clen == 10 && strncmp(name, "textnormal", 10) == 0) {
          if (anki_group(src, len, j, &start, &end)) {
            clean_group(src, start, end, out, cap, o, cloze_mode, depth);
            i = end + 1;
            continue;
          }
        }
        if (clen == 3 && strncmp(name, "vec", 3) == 0 ||
            clen == 3 && strncmp(name, "hat", 3) == 0 ||
            clen == 4 && strncmp(name, "over", 4) == 0 ||
            clen == 4 && strncmp(name, "wide", 4) == 0 ||
            clen == 9 && strncmp(name, "overline", 9) == 0 ||
            clen == 9 && strncmp(name, "underline", 9) == 0 ||
            clen == 8 && strncmp(name, "overhat", 8) == 0 ||
            clen == 10 && strncmp(name, "widetilde", 10) == 0 ||
            clen == 7 && strncmp(name, "widehat", 7) == 0) {
          if (anki_group(src, len, j, &start, &end)) {
            clean_group(src, start, end, out, cap, o, cloze_mode, depth);
            i = end + 1;
            continue;
          }
        }
        if (clen == 4 && strncmp(name, "left", 4) == 0 ||
            clen == 5 && strncmp(name, "right", 5) == 0) {
          if (j < len && (src[j] == '.' || src[j] == '|' || src[j] == '(' ||
                          src[j] == ')' || src[j] == '[' || src[j] == ']' ||
                          src[j] == '{' || src[j] == '}')) {
            char delim = src[j++];
            if (delim == '|')
              anki_emit("|", 1, out, o, cap);
            else if (delim != '.')
              anki_emit(&delim, 1, out, o, cap);
          } else if (j < len && src[j] == '\\' && j + 1 < len &&
                     (src[j + 1] == '|' || src[j + 1] == '{' ||
                      src[j + 1] == '}' || src[j + 1] == '\\')) {
            char delim = src[j + 1];
            if (delim == '|')
              anki_emit("‖", strlen("‖"), out, o, cap);
            else
              anki_emit(&delim, 1, out, o, cap);
            j += 2;
          } else if (j < len && src[j] == '\\' && j + 1 < len &&
                     isalpha((unsigned char)src[j + 1])) {
            size_t k = j + 1;
            while (k < len && isalpha((unsigned char)src[k]))
              k++;
            size_t dlen = k - (j + 1);
            const char *dname = src + j + 1;
            const char *dval = NULL;
            if ((dlen == 5 && strncmp(dname, "lVert", 5) == 0) ||
                (dlen == 5 && strncmp(dname, "rVert", 5) == 0) ||
                (dlen == 4 && strncmp(dname, "Vert", 4) == 0))
              dval = "‖";
            else if ((dlen == 5 && strncmp(dname, "lvert", 5) == 0) ||
                     (dlen == 5 && strncmp(dname, "rvert", 5) == 0) ||
                     (dlen == 4 && strncmp(dname, "vert", 4) == 0))
              dval = "|";
            else if ((dlen == 6 && strncmp(dname, "langle", 6) == 0))
              dval = "⟨";
            else if ((dlen == 6 && strncmp(dname, "rangle", 6) == 0))
              dval = "⟩";
            else if (dlen == 6 && strncmp(dname, "lfloor", 6) == 0)
              dval = "⌊";
            else if (dlen == 6 && strncmp(dname, "rfloor", 6) == 0)
              dval = "⌋";
            else if (dlen == 5 && strncmp(dname, "lceil", 5) == 0)
              dval = "⌈";
            else if (dlen == 5 && strncmp(dname, "rceil", 5) == 0)
              dval = "⌉";
            if (dval)
              anki_emit(dval, strlen(dval), out, o, cap);
            j = k;
          }
          i = j;
          continue;
        }
        const char *val = NULL;
        if (anki_latex_symbol(name, clen, &val)) {
          anki_emit(val, strlen(val), out, o, cap);
          if (j < len && src[j] == ' ')
            j++;
          i = j;
          continue;
        }
        anki_emit(name, clen, out, o, cap);
        if (j < len && src[j] == ' ')
          j++;
        i = j;
        continue;
      }
    }
    if (src[i] == '|') {
      anki_emit("|", 1, out, o, cap);
      i++;
      continue;
    }
    out[(*o)++] = src[i++];
  }
  out[*o] = '\0';
}

static void clean_copy(const char *src, char *out, size_t cap, size_t *o,
                       int cloze_mode) {
  clean_copy_n(src, strlen(src), out, cap, o, cloze_mode, 0);
}

static void build_text(const AnkiCard *card, bool answer, char *out,
                       size_t cap) {
  out[0] = '\0';
  if (!card || !card->flds)
    return;
  char f0[ANKI_TEXT_CAP];
  char f1[ANKI_TEXT_CAP];
  const char *sep = strchr(card->flds, '\x1f');
  size_t n0 = sep ? (size_t)(sep - card->flds) : strlen(card->flds);
  if (n0 >= sizeof(f0))
    n0 = sizeof(f0) - 1;
  memcpy(f0, card->flds, n0);
  f0[n0] = '\0';
  f1[0] = '\0';
  if (sep) {
    size_t n1 = strlen(sep + 1);
    if (n1 >= sizeof(f1))
      n1 = sizeof(f1) - 1;
    memcpy(f1, sep + 1, n1);
    f1[n1] = '\0';
  }
  size_t o = 0;
  clean_copy(f0, out, cap, &o, card->cloze ? (answer ? 2 : 1) : 0);
  if (!card->cloze && answer && f1[0]) {
    if (o + 2 < cap) {
      out[o++] = '\n';
      out[o++] = '\n';
      out[o] = '\0';
    }
    clean_copy(f1, out, cap, &o, 0);
  }
  out[o] = '\0';
}

static void build_answer_only(const AnkiCard *card, char *out, size_t cap) {
  out[0] = '\0';
  if (!card || !card->flds)
    return;
  const char *sep = strchr(card->flds, '\x1f');
  size_t n0 = sep ? (size_t)(sep - card->flds) : strlen(card->flds);
  if (n0 >= ANKI_TEXT_CAP)
    n0 = ANKI_TEXT_CAP - 1;
  char f0[ANKI_TEXT_CAP];
  memcpy(f0, card->flds, n0);
  f0[n0] = '\0';
  size_t o = 0;
  if (card->cloze) {
    clean_copy(f0, out, cap, &o, 2);
  } else if (sep) {
    char f1[ANKI_TEXT_CAP];
    size_t n1 = strlen(sep + 1);
    if (n1 >= sizeof(f1))
      n1 = sizeof(f1) - 1;
    memcpy(f1, sep + 1, n1);
    f1[n1] = '\0';
    clean_copy(f1, out, cap, &o, 0);
  }
  out[o] = '\0';
}

static void cloze_add_piece(const char *s, size_t len, ColorRef color) {
  if (g_cloze_seg_count >= ANKI_CLOZE_SEGS || !s || !len)
    return;
  char raw[ANKI_TEXT_CAP];
  char clean[ANKI_TEXT_CAP];
  size_t n = len < sizeof(raw) - 1 ? len : sizeof(raw) - 1;
  memcpy(raw, s, n);
  raw[n] = '\0';
  size_t o = 0;
  clean_copy(raw, clean, sizeof(clean), &o, 0);
  if (o == 0)
    return;
  if (o + 1 > sizeof(g_cloze_pool) - g_cloze_pool_len)
    return;
  memcpy(g_cloze_pool + g_cloze_pool_len, clean, o + 1);
  g_cloze_segs[g_cloze_seg_count].text = g_cloze_pool + g_cloze_pool_len;
  g_cloze_segs[g_cloze_seg_count].color = color;
  g_cloze_seg_count++;
  g_cloze_pool_len += o + 1;
}

static void build_cloze_segments(const AnkiCard *card) {
  g_cloze_seg_count = 0;
  g_cloze_pool_len = 0;
  if (!card || !card->flds)
    return;
  const char *sep = strchr(card->flds, '\x1f');
  size_t n0 = sep ? (size_t)(sep - card->flds) : strlen(card->flds);
  if (n0 > ANKI_TEXT_CAP - 1)
    n0 = ANKI_TEXT_CAP - 1;
  char f0[ANKI_TEXT_CAP];
  memcpy(f0, card->flds, n0);
  f0[n0] = '\0';

  size_t pos = 0;
  while (pos < n0) {
    const char *open = strstr(f0 + pos, "{{c");
    if (!open) {
      cloze_add_piece(f0 + pos, n0 - pos, ANKI_SUB_COLOR);
      break;
    }
    size_t start = (size_t)(open - f0);
    if (start > pos)
      cloze_add_piece(f0 + pos, start - pos, ANKI_SUB_COLOR);
    const char *close = strstr(open, "}}");
    if (!close) {
      cloze_add_piece(f0 + start, n0 - start, ANKI_SUB_COLOR);
      break;
    }
    size_t inner_len = (size_t)(close - (open + 2));
    const char *inner = open + 2;
    size_t p = 0;
    while (p < inner_len && (inner[p] == 'c' || inner[p] == 'C'))
      p++;
    while (p < inner_len && isdigit((unsigned char)inner[p]))
      p++;
    size_t sep1 = SIZE_MAX;
    size_t sep2 = SIZE_MAX;
    for (size_t i = p; i + 1 < inner_len; i++) {
      if (inner[i] == ':' && inner[i + 1] == ':') {
        sep1 = i + 2;
        break;
      }
    }
    if (sep1 != SIZE_MAX) {
      for (size_t i = sep1; i + 1 < inner_len; i++) {
        if (inner[i] == ':' && inner[i + 1] == ':') {
          sep2 = i;
          break;
        }
      }
    }
    size_t astart = sep1 != SIZE_MAX ? sep1 : p;
    size_t aend = sep2 != SIZE_MAX ? sep2 : inner_len;
    if (aend > astart)
      cloze_add_piece(inner + astart, aend - astart, 0);
    pos = (size_t)(close - f0) + 2;
  }
}

static int measure_main_text(int max_w, int line_h, int fs, bool cloze_answer,
                             bool is_question) {
  if (cloze_answer)
    return sk_text_draw_wrapped(.segments = g_cloze_segs,
                                .count = g_cloze_seg_count, .y = 0,
                                .max_width = max_w, .line_height = line_h,
                                .font_size = fs, .measure_only = true);

  int height = sk_text_draw_wrapped(.text = g_qtext, .y = 0, .max_width = max_w,
                                    .line_height = line_h, .font_size = fs,
                                    .measure_only = true);
  if (!is_question && g_abody[0])
    height +=
        fs + sk_text_draw_wrapped(.text = g_abody, .y = 0, .max_width = max_w,
                                  .line_height = line_h, .font_size = fs,
                                  .measure_only = true);
  return height;
}

static void init_revlog_id(sqlite3 *db) {
  if (g_revlog_init)
    return;
  g_revlog_init = true;
  sqlite3_stmt *st = NULL;
  if (sk_sqlite3_prepare_v2(db, "SELECT MAX(id) FROM revlog;", -1, &st, NULL) ==
      SQLITE_OK) {
    if (sk_sqlite3_step(st) == SQLITE_ROW)
      g_last_revlog_ms = (long long)sk_sqlite3_column_int64(st, 0);
    sk_sqlite3_finalize(st);
  }
}

static void grade_card(int grade, double elapsed_ms) {
  if (!g_cards || g_card_pos < 0 || g_card_pos >= g_card_count)
    return;
  AnkiCard *c = &g_cards[g_card_pos];
  char path[1024];
  if (!anki_db_path(path, sizeof(path)))
    return;
  sqlite3 *db = NULL;
  if (!db_open(path, SQLITE_OPEN_READWRITE, &db))
    return;
  load_crt(db);
  init_revlog_id(db);

  long long ivl = c->ivl;
  long long factor = c->factor > 0 ? c->factor : ANKI_START_FACTOR;
  int reps = c->reps + 1;
  int lapses = c->lapses;
  int queue = c->queue;
  sqlite3_stmt *cur = NULL;
  if (sk_sqlite3_prepare_v2(
          db,
          "SELECT ivl, factor, reps, lapses, queue, odid FROM "
          "cards WHERE id = ?;",
          -1, &cur, NULL) == SQLITE_OK) {
    sk_sqlite3_bind_int64(cur, 1, c->id);
    if (sk_sqlite3_step(cur) == SQLITE_ROW) {
      ivl = (long long)sk_sqlite3_column_int64(cur, 0);
      factor = (long long)sk_sqlite3_column_int64(cur, 1);
      reps = (int)sk_sqlite3_column_int64(cur, 2) + 1;
      lapses = (int)sk_sqlite3_column_int64(cur, 3);
      queue = (int)sk_sqlite3_column_int64(cur, 4);
      c->odid = (int)sk_sqlite3_column_int64(cur, 5);
    }
    sk_sqlite3_finalize(cur);
  }
  if (factor <= 0)
    factor = ANKI_START_FACTOR;
  int rtype = queue == 0 || queue == 1 ? 0 : (queue == 2 ? 1 : 2);
  long long now = (long long)time(NULL);
  long long today = g_crt > 0 ? (now - g_crt) / 86400 : 0;
  long long new_ivl;
  long long due_value;
  int new_queue;

  if (rtype != 1) {
    int learning_queue = queue == 0 ? 1 : queue;
    if (grade == 1) {
      new_queue = learning_queue;
      new_ivl = -ANKI_LEARN_STEP_1;
      due_value = now + ANKI_LEARN_STEP_1;
    } else if (grade == 2) {
      long long step = ANKI_LEARN_STEP_2;
      new_queue = learning_queue;
      new_ivl = -step;
      due_value = now + step;
    } else {
      new_queue = 2;
      if (grade == 4) {
        factor += 150;
        new_ivl = 4;
      } else {
        new_ivl = 1;
      }
      due_value = today + new_ivl;
    }
  } else if (grade == 1) {
    lapses++;
    factor -= 200;
    if (factor < ANKI_MIN_FACTOR)
      factor = ANKI_MIN_FACTOR;
    new_queue = 3;
    new_ivl = -ANKI_LEARN_STEP_1;
    due_value = now + ANKI_LEARN_STEP_1;
  } else {
    double mult;
    if (grade == 2) {
      factor -= 150;
      mult = 1.2;
    } else {
      mult = (double)factor / 1000.0;
      if (grade == 4) {
        factor += 150;
        mult *= 1.3;
      }
    }
    if (factor < ANKI_MIN_FACTOR)
      factor = ANKI_MIN_FACTOR;
    long long base = ivl > 0 ? ivl : 1;
    new_ivl = (long long)(base * mult);
    if (new_ivl < 1)
      new_ivl = 1;
    new_queue = 2;
    due_value = today + new_ivl;
  }

  if (sk_sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) {
    fprintf(stderr, "anki: cannot begin transaction: %s\n",
            sk_sqlite3_errmsg(db));
    sk_sqlite3_close(db);
    return;
  }

  char sql[256];
  snprintf(sql, sizeof(sql),
           "UPDATE cards SET ivl=?, factor=?, reps=?, lapses=?, queue=?, "
           "%s=?, mod=? WHERE id=?;",
           c->odid != 0 ? "odue" : "due");
  sqlite3_stmt *st = NULL;
  bool ok = sk_sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK;
  if (ok) {
    sk_sqlite3_bind_int64(st, 1, new_ivl);
    sk_sqlite3_bind_int64(st, 2, factor);
    sk_sqlite3_bind_int64(st, 3, reps);
    sk_sqlite3_bind_int64(st, 4, lapses);
    sk_sqlite3_bind_int64(st, 5, new_queue);
    sk_sqlite3_bind_int64(st, 6, due_value);
    sk_sqlite3_bind_int64(st, 7, now);
    sk_sqlite3_bind_int64(st, 8, c->id);
    ok = sk_sqlite3_step(st) == SQLITE_DONE;
    sk_sqlite3_finalize(st);
  }
  if (!ok)
    fprintf(stderr, "anki: card update failed: %s\n", sk_sqlite3_errmsg(db));

  long long rid = now * 1000;
  if (rid <= g_last_revlog_ms)
    rid = g_last_revlog_ms + 1;
  g_last_revlog_ms = rid;
  long long ms = elapsed_ms;
  if (ms < 0)
    ms = 0;
  if (ms > 86400000)
    ms = 86400000;
  st = NULL;
  if (ok &&
      sk_sqlite3_prepare_v2(db,
                            "INSERT INTO revlog (id, cid, usn, ease, ivl, "
                            "lastIvl, factor, time, type) VALUES "
                            "(?,?,?,?,?,?,?,?,?);",
                            -1, &st, NULL) == SQLITE_OK) {
    sk_sqlite3_bind_int64(st, 1, rid);
    sk_sqlite3_bind_int64(st, 2, c->id);
    sk_sqlite3_bind_int64(st, 3, -1);
    sk_sqlite3_bind_int64(st, 4, grade);
    sk_sqlite3_bind_int64(st, 5, new_ivl);
    sk_sqlite3_bind_int64(st, 6, ivl);
    sk_sqlite3_bind_int64(st, 7, factor);
    sk_sqlite3_bind_int64(st, 8, ms);
    sk_sqlite3_bind_int64(st, 9, rtype);
    ok = sk_sqlite3_step(st) == SQLITE_DONE;
    sk_sqlite3_finalize(st);
  }
  if (!ok)
    fprintf(stderr, "anki: revlog insert failed: %s\n", sk_sqlite3_errmsg(db));

  st = NULL;
  if (ok && sk_sqlite3_prepare_v2(db, "UPDATE col SET mod=?;", -1, &st, NULL) ==
                SQLITE_OK) {
    sk_sqlite3_bind_int64(st, 1, now);
    ok = sk_sqlite3_step(st) == SQLITE_DONE;
    sk_sqlite3_finalize(st);
  }
  if (!ok)
    fprintf(stderr, "anki: collection update failed: %s\n",
            sk_sqlite3_errmsg(db));

  if (!ok || sk_sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
    sk_sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    fprintf(stderr, "anki: transaction failed: %s\n", sk_sqlite3_errmsg(db));
    sk_sqlite3_close(db);
    return;
  }
  sk_sqlite3_close(db);

  c->queue = new_queue;
  c->ivl = new_ivl;
  c->factor = factor;
  c->reps = reps;
  c->lapses = lapses;
  c->due = due_value;
  c->due_ts = due_to_ts(now, new_queue, due_value);
}

static AnkiDeck *find_deck(const char *name) {
  if (!name)
    return NULL;
  for (int i = 0; i < g_deck_count; i++) {
    if (strcmp(g_decks[i].name, name) == 0)
      return &g_decks[i];
  }
  return NULL;
}

static void drain_grade_keys(void) {
  sk_key_pressed(SK_KEY_SPACE);
  sk_key_pressed(SK_KEY_1);
  sk_key_pressed(SK_KEY_2);
  sk_key_pressed(SK_KEY_3);
  sk_key_pressed(SK_KEY_4);
}

static void reveal_card(void) {
  if (g_view != ANKI_VIEW_CARD || g_card_pos >= g_card_count)
    return;
  g_side = ANKI_SIDE_ANSWER;
  g_answer_timer = sk_timer_start();
  build_text(&g_cards[g_card_pos], true, g_atext, sizeof(g_atext));
  build_answer_only(&g_cards[g_card_pos], g_abody, sizeof(g_abody));
  if (g_cards[g_card_pos].cloze)
    build_cloze_segments(&g_cards[g_card_pos]);
  drain_grade_keys();
}

static void next_card(void) {
  if (g_card_pos >= g_card_count) {
    char name[ANKI_DECK_NAME];
    snprintf(name, sizeof(name), "%s", g_deck_name);
    load_cards(name);
    g_card_pos = 0;
    if (g_card_count == 0) {
      g_view = ANKI_VIEW_DECKS;
      load_decks();
      drain_grade_keys();
      return;
    }
  }
  g_side = ANKI_SIDE_QUESTION;
  build_text(&g_cards[g_card_pos], false, g_qtext, sizeof(g_qtext));
  drain_grade_keys();
}

static void copy_main_text(void) {
  if (g_view != ANKI_VIEW_CARD || !g_cards || g_card_pos < 0 ||
      g_card_pos >= g_card_count)
    return;

  const AnkiCard *card = &g_cards[g_card_pos];
  char buf[ANKI_TEXT_CAP];
  buf[0] = '\0';

  if (g_side == ANKI_SIDE_QUESTION) {
    snprintf(buf, sizeof(buf), "%s", g_qtext);
  } else if (card->cloze && g_cloze_seg_count > 0) {
    size_t o = 0;
    for (int i = 0; i < g_cloze_seg_count && o + 1 < sizeof(buf); i++) {
      const char *seg = g_cloze_segs[i].text;
      if (!seg)
        continue;
      size_t slen = strlen(seg);
      if (o + slen >= sizeof(buf))
        slen = sizeof(buf) - 1 - o;
      memcpy(buf + o, seg, slen);
      o += slen;
    }
    buf[o] = '\0';
  } else if (g_atext[0]) {
    snprintf(buf, sizeof(buf), "%s", g_atext);
  } else {
    snprintf(buf, sizeof(buf), "%s", g_abody);
  }

  if (buf[0]) {
    sk_clipboard_copy(buf);
    sk_message(.message = "Copied", .slot = BOTTOM_CENTER);
  }
}

static void handle_grade_keys(void) {
  if (sk_key_pressed(SK_KEY_C)) {
    copy_main_text();
  }
  if (g_view != ANKI_VIEW_CARD || g_card_pos >= g_card_count)
    return;
  if (g_side == ANKI_SIDE_QUESTION) {
    if (sk_key_pressed(SK_KEY_SPACE) || sk_button_clicked("show"))
      reveal_card();
    return;
  }
  int grade = 0;
  if (sk_key_pressed(SK_KEY_1) || sk_button_clicked("again"))
    grade = 1;
  else if (sk_key_pressed(SK_KEY_2) || sk_button_clicked("good"))
    grade = 2;
  else if (sk_key_pressed(SK_KEY_3) || sk_button_clicked("hard"))
    grade = 3;
  else if (sk_key_pressed(SK_KEY_4) || sk_button_clicked("easy"))
    grade = 4;
  else if (sk_key_pressed(SK_KEY_SPACE))
    grade = 3;
  if (grade == 0)
    return;

  stats_check_day();
  g_today_reviewed++;
  if (grade == 1)
    g_today_again++;
  stats_save();
  double elapsed = sk_timer_elapsed(g_answer_timer);
  grade_card(grade, elapsed);
  g_card_pos++;
  next_card();
  sk_focus_clear();
}

static void count_remaining(int *out_new, int *out_learning, int *out_due) {
  int new_count = 0;
  int learning = 0;
  int due = 0;
  for (int i = 0; i < g_card_count; i++) {
    int q = g_cards[i].queue;
    if (q == 0)
      new_count++;
    else if (q == 1 || q == 3)
      learning++;
    else if (q == 2)
      due++;
  }
  if (out_new)
    *out_new = new_count;
  if (out_learning)
    *out_learning = learning;
  if (out_due)
    *out_due = due;
}

static void predict_interval(const AnkiCard *c, int grade, char *out,
                             size_t n) {
  long long ivl = c->ivl;
  long long factor = c->factor > 0 ? c->factor : ANKI_START_FACTOR;
  int rtype = c->queue == 0 || c->queue == 1 ? 0 : (c->queue == 2 ? 1 : 2);
  long long new_ivl;

  if (rtype != 1) {
    if (grade == 1)
      new_ivl = -ANKI_LEARN_STEP_1;
    else if (grade == 2)
      new_ivl = -ANKI_LEARN_STEP_2;
    else if (grade == 4)
      new_ivl = 4;
    else
      new_ivl = 1;
  } else if (grade == 1) {
    new_ivl = -ANKI_LEARN_STEP_1;
  } else {
    double mult;
    if (grade == 2) {
      mult = 1.2;
    } else {
      mult = (double)factor / 1000.0;
      if (grade == 4)
        mult *= 1.3;
    }
    long long base = ivl > 0 ? ivl : 1;
    new_ivl = (long long)(base * mult);
    if (new_ivl < 1)
      new_ivl = 1;
  }

  if (new_ivl < 0) {
    long long sec = -new_ivl;
    if (sec < 60)
      snprintf(out, n, "%llds", sec);
    else if (sec < 3600)
      snprintf(out, n, "%lldm", sec / 60);
    else
      snprintf(out, n, "%lldh", sec / 3600);
  } else if (new_ivl < 30) {
    snprintf(out, n, "%lldd", new_ivl);
  } else if (new_ivl < 365) {
    snprintf(out, n, "%lldmo", new_ivl / 30);
  } else {
    snprintf(out, n, "%lldy", new_ivl / 365);
  }
}

static void anki_refresh(PromptState *state) {
  anki_apply_open_settings();
  if (!state || !state->lb)
    return;
  if (g_view != ANKI_VIEW_DECKS) {
    if (state->lb->item_count > 0)
      sk_listbox_populate(.lb = state->lb, .filter = NULL, .items = NULL,
                          .count = 0);
    return;
  }
  sk_listbox_populate(.lb = state->lb, .filter = state->eb->filter,
                      .items = g_deck_items, .count = g_deck_count);
}

static int stats_day_key(void) {
  time_t now = time(NULL);
  struct tm *local = localtime(&now);
  if (!local)
    return 0;
  return (local->tm_year + 1900) * 10000 + (local->tm_mon + 1) * 100 +
         local->tm_mday;
}

static void stats_save(void) {
  char day[32], ms[64], reviewed[32], again[32];
  snprintf(day, sizeof(day), "%d", g_today_day);
  snprintf(ms, sizeof(ms), "%.0f", g_today_ms);
  snprintf(reviewed, sizeof(reviewed), "%d", g_today_reviewed);
  snprintf(again, sizeof(again), "%d", g_today_again);
  const char *lines[4] = {day, ms, reviewed, again};
  sk_store_replace_all(lines, 4);
}

static void stats_load(void) {
  SkStringList lines = sk_store_get_all();
  if (lines.count >= 4) {
    double ms = 0;
    sscanf(lines.items[0], "%d", &g_today_day);
    sscanf(lines.items[1], "%lf", &ms);
    sscanf(lines.items[2], "%d", &g_today_reviewed);
    sscanf(lines.items[3], "%d", &g_today_again);
    g_today_ms = ms;
  }
  sk_string_list_free(&lines);
  stats_check_day();
}

static void stats_check_day(void) {
  int day = stats_day_key();
  if (g_today_day == day)
    return;
  g_today_day = day;
  g_today_ms = 0;
  g_today_reviewed = 0;
  g_today_again = 0;
  stats_save();
}

static void stats_format_duration(double ms, char *out, size_t n) {
  long long total = ms > 0 ? (long long)(ms / 1000.0) : 0;
  long long hours = total / 3600;
  long long minutes = (total % 3600) / 60;
  long long seconds = total % 60;
  if (hours > 0)
    snprintf(out, n, "%lldh %lldm %llds", hours, minutes, seconds);
  else if (minutes > 0)
    snprintf(out, n, "%lldm %llds", minutes, seconds);
  else
    snprintf(out, n, "%llds", seconds);
}

static void anki_info_render(PromptState *state) {
  (void)state;
  stats_check_day();
  int fs = FontSize + 6 + (g_big_mode ? 10 : 0);
  int lh = fs + (g_big_mode ? 28 : 14);
  int y = 80 + (g_big_mode ? 40 : 0);
  int x = 20 + (g_big_mode ? 20 : 0);

  char time_buf[64], reviewed_buf[32], again_buf[32], pct_buf[32],
      per_card_buf[64];
  stats_format_duration(g_today_ms, time_buf, sizeof(time_buf));
  snprintf(reviewed_buf, sizeof(reviewed_buf), "%d", g_today_reviewed);
  snprintf(again_buf, sizeof(again_buf), "%d", g_today_again);
  int correct = g_today_reviewed > 0 ? (g_today_reviewed - g_today_again) *
                                           100 / g_today_reviewed
                                     : 0;
  snprintf(pct_buf, sizeof(pct_buf), "%d%%", correct);
  if (g_today_reviewed > 0)
    stats_format_duration(g_today_ms / g_today_reviewed, per_card_buf,
                          sizeof(per_card_buf));
  else
    snprintf(per_card_buf, sizeof(per_card_buf), "-");

  struct {
    const char *label;
    const char *value;
  } rows[] = {
      {"Time Spent:", time_buf},
      {"Cards Reviewed:", reviewed_buf},
      {"Again:", again_buf},
      {"Correct:", pct_buf},
      {"Time Per Card:", per_card_buf},
  };

  int title_fs = FontSize + 12 + (g_big_mode ? 12 : 0);
  int value_x = x + 320 + (g_big_mode ? 220 : 0);
  int panel_w = 480 + (g_big_mode ? 260 : 0);
  if (g_big_mode) {
    int label_w = sk_text_width("Today:", title_fs);
    int value_w = 0;
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      int w = sk_text_width(rows[i].label, fs);
      if (w > label_w)
        label_w = w;
      w = sk_text_width(rows[i].value, fs);
      if (w > value_w)
        value_w = w;
    }
    int want_x = x + label_w + 40;
    if (want_x > value_x)
      value_x = want_x;
    int want_w = value_x - x + value_w + 40;
    if (want_w > panel_w)
      panel_w = want_w;
  }
  sk_rect_draw(.x = x - 5, .y = y + 5, .w = panel_w,
               .h = 270 + (g_big_mode ? 180 : 0), .filled = true,
               .color = sk_color_lerp(COLOR_BG, SK_BLACK, 0.6f), .radius = 6);
  sk_text_draw(.text = "Today:", .x = x, .y = y, .font_size = title_fs,
               .color = sk_color_lerp(COLOR_BG, SK_BLUE, 0.5f),
               .align = "LEFT");
  y += lh + 10;

  for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    sk_text_draw(.text = rows[i].label, .x = x, .y = y, .font_size = fs,
                 .color = sk_color_lerp(COLOR_BG, SK_WHITE, 0.6f),
                 .align = "LEFT");
    sk_text_draw(.text = rows[i].value, .x = value_x, .y = y, .font_size = fs,
                 .align = "LEFT");
    y += lh;
  }
}

static void anki_go_to_decks(PromptState *state) {
  free_cards();
  load_decks();
  g_view = ANKI_VIEW_DECKS;
  sk_focus_clear();
  drain_grade_keys();
  memset(state->eb->filter, 0, sizeof(state->eb->filter));
  sk_refresh_request();
}

static void anki_toggle_big_mode(void) {
  if (!g_big_mode) {
    SkRect bounds = sk_prompt_bounds();
    if (bounds.w > 0 && bounds.h > 0)
      g_normal_bounds = bounds;
    SkRect m = sk_monitor_geometry();
    if (m.w > 0 && m.h > 0) {
      SkRect full = {.x = m.x, .y = m.y, .w = m.w, .h = m.h};
      ski_prompt_resize_animated(&full, 120);
    }
    g_big_mode = true;
  } else {
    if (g_normal_bounds.w > 0 && g_normal_bounds.h > 0)
      ski_prompt_resize_animated(&g_normal_bounds, 120);
    g_big_mode = false;
  }
  sk_refresh_request();
}

static void anki_render(PromptState *state) {
  if (!state)
    return;
  int top_btn_w = 100 + (g_big_mode ? 60 : 0);
  int top_btn_h = 40 + (g_big_mode ? 24 : 0);
  int top_btn_x = 24 + (g_big_mode ? 24 : 0);
  int top_btn_y = 24 + (g_big_mode ? 24 : 0);
  int btn_font = FontSize + (g_big_mode ? 8 : 0);
  handle_grade_keys();

  if (sk_key_pressed(SK_KEY_F)) {
    if (sk_key_shift_down()) {
      anki_toggle_big_mode();
      return;
    }
    if (g_view == ANKI_VIEW_CARD)
      g_focus_mode = !g_focus_mode;
  }
  if (g_view == ANKI_VIEW_INFO) {
    sk_button_place(.name = "decks", .text = "Decks", .x = top_btn_x,
                    .y = top_btn_y, .w = top_btn_w, .h = top_btn_h,
                    .font_size = btn_font);
    anki_info_render(state);
    if (sk_button_clicked("decks") || sk_key_pressed(SK_KEY_D)) {
      g_focus_mode = false;
      anki_go_to_decks(state);
      return;
    }
    return;
  }
  if (g_view == ANKI_VIEW_CARD) {
    if (sk_key_pressed(SK_KEY_I)) {
      g_view = ANKI_VIEW_INFO;
      g_focus_mode = false;
      sk_focus_clear();
      sk_refresh_request();
      return;
    }
    if (sk_key_pressed(SK_KEY_D)) {
      g_focus_mode = false;
      anki_go_to_decks(state);
      return;
    }
    if (!g_focus_mode) {
      sk_button_place(.name = "decks", .text = "Decks", .x = top_btn_x,
                      .y = top_btn_y, .w = top_btn_w, .h = top_btn_h,
                      .font_size = btn_font);
      sk_button_place(.name = "info", .text = "Info",
                      .x = top_btn_x + top_btn_w + 8, .y = top_btn_y,
                      .w = top_btn_w, .h = top_btn_h, .font_size = btn_font);
    }
    bool decks_clicked = sk_button_clicked("decks");
    bool info_clicked = sk_button_clicked("info");
    if (decks_clicked) {
      g_focus_mode = false;
      anki_go_to_decks(state);
      return;
    }
    if (info_clicked) {
      g_view = ANKI_VIEW_INFO;
      g_focus_mode = false;
      sk_focus_clear();
      sk_refresh_request();
      return;
    }
  }
  if (g_view == ANKI_VIEW_DECKS) {
    sk_editbox_place(.placeholder = "Decks");
    if (!sk_listbox_begin(.lb = state->lb,
                          .item_height = FontSize * (g_big_mode ? 3 : 2)))
      return;
    SkListItemCtx ctx;
    while (sk_listbox_next(&ctx)) {
      sk_text_draw(.text = ctx.text, .x = ctx.x + 12 + (g_big_mode ? 12 : 0),
                   .y = ctx.y + 4 + (g_big_mode ? 6 : 0),
                   .font_size = FontSize + (g_big_mode ? 8 : 0),
                   .align = "LEFT");
      const AnkiDeck *d = find_deck(ctx.text);
      if (d) {
        char count[64];
        snprintf(count, sizeof(count), "%d due", d->due);
        sk_text_draw(.text = count, .x = state->width - 16, .y = ctx.y + 4 + (g_big_mode ? 6 : 0),
                     .font_size = 23 + (g_big_mode ? 10 : 0), .align = "RIGHT",
                     .color = ANKI_SUB_COLOR);
      }
    }
    sk_listbox_end();
    return;
  }

  bool is_question = g_side == ANKI_SIDE_QUESTION;
  bool cloze_answer =
      !is_question && g_card_pos < g_card_count && g_cards[g_card_pos].cloze;
  int side_margin = 24 + (g_big_mode ? 24 : 0);
  int max_w = state->width - side_margin * 2;
  int top_margin = 16 + (g_big_mode ? 32 : 0);
  int bottom_margin = g_focus_mode ? 16 : (g_big_mode ? 190 : 130);
  int avail_h = state->height - top_margin - bottom_margin;
  if (avail_h < 40)
    avail_h = 40;
  int main_fs = FontSize + 16 + (g_focus_mode ? 10 : 0) + (g_big_mode ? 14 : 0);
  int text_h =
      measure_main_text(max_w, main_fs, main_fs, cloze_answer, is_question);
  while (text_h > avail_h && main_fs > 12) {
    main_fs -= 2;
    text_h =
        measure_main_text(max_w, main_fs, main_fs, cloze_answer, is_question);
  }
  int body_y = top_margin;
  if (text_h < avail_h)
    body_y += (avail_h - text_h) / 2;
  if (cloze_answer) {
    sk_text_draw_wrapped(.segments = g_cloze_segs, .count = g_cloze_seg_count,
                         .x = side_margin, .y = body_y, .max_width = max_w,
                         .line_height = main_fs, .font_size = main_fs,
                         .align = "LEFT");
  } else {
    int next_y =
        sk_text_draw_wrapped(.text = g_qtext, .x = side_margin, .y = body_y,
                             .max_width = max_w, .line_height = main_fs,
                             .font_size = main_fs, .color = ANKI_SUB_COLOR,
                             .align = "LEFT");
    if (!is_question && g_abody[0])
      sk_text_draw_wrapped(.text = g_abody, .x = side_margin,
                           .y = next_y + main_fs, .max_width = max_w,
                           .line_height = main_fs, .font_size = main_fs,
                           .color = COLOR_TEXT, .align = "LEFT");
  }
  if (!g_focus_mode) {
    if (g_side == ANKI_SIDE_ANSWER) {
      int bw = g_big_mode ? 220 : 100;
      int bh = g_big_mode ? 80 : 50;
      int gap = g_big_mode ? 40 : 50;
      int bx = g_big_mode ? (state->width - (4 * bw + 3 * gap)) / 2 : 154;
      int by = state->height - (g_big_mode ? bh + 40 : 76);
      const char *names[4] = {"again", "hard", "good", "easy"};
      char *labels[4] = {"Again", "Hard", "Good", "Easy"};
      for (int i = 0; i < 4; i++)
        sk_button_place(.name = names[i], .text = labels[i],
                        .x = bx + i * (bw + gap), .h = bh, .y = by, .w = bw,
                        .font_size = btn_font);

      char iv_again[16] = "", iv_hard[16] = "", iv_good[16] = "",
           iv_easy[16] = "";
      if (g_card_pos < g_card_count) {
        const AnkiCard *card = &g_cards[g_card_pos];
        predict_interval(card, 1, iv_again, sizeof(iv_again));
        predict_interval(card, 2, iv_hard, sizeof(iv_hard));
        predict_interval(card, 3, iv_good, sizeof(iv_good));
        predict_interval(card, 4, iv_easy, sizeof(iv_easy));
      }
      const char *ivs[4] = {iv_again, iv_hard, iv_good, iv_easy};
      int iv_font = FontSize + (g_big_mode ? 6 : 0);
      int iv_y = by - (g_big_mode ? 44 : 34);
      for (int i = 0; i < 4; i++) {
        int tw = sk_text_width(ivs[i], iv_font);
        sk_text_draw(.text = ivs[i], .x = bx + i * (bw + gap) + (bw - tw) / 2,
                     .y = iv_y, .font_size = iv_font, .align = "LEFT",
                     .color = ANKI_SUB_COLOR);
      }
    } else {
      int new_count = 0, learning = 0, due = 0;
      count_remaining(&new_count, &learning, &due);
      char new_buf[16], learning_buf[16], due_buf[16];
      snprintf(new_buf, sizeof(new_buf), "%d", new_count);
      snprintf(learning_buf, sizeof(learning_buf), "%d", learning);
      snprintf(due_buf, sizeof(due_buf), "%d", due);
      SkTextSegment segments[5] = {
          {new_buf, SK_BLUE},     {" + ", ANKI_SUB_COLOR},
          {learning_buf, SK_RED}, {" + ", ANKI_SUB_COLOR},
          {due_buf, SK_GREEN},
      };
      sk_text_draw_segments(.segments = segments, .count = 5,
                            .x = g_big_mode ? state->width / 2 : 435,
                            .y = state->height - (g_big_mode ? 170 : 108),
                            .font_size = 20 + (g_big_mode ? 10 : 0),
                            .color = ANKI_SUB_COLOR, .align = "CENTER");
      int show_w = g_big_mode ? 300 : 150;
      int show_h = g_big_mode ? 80 : 50;
      sk_button_place(.name = "show", .text = "Show Answer",
                      .x = (state->width - show_w) / 2, .h = show_h,
                      .w = show_w,
                      .y = state->height - (g_big_mode ? show_h + 40 : 76),
                      .font_size = btn_font);
    }
  }
}

static bool anki_enter(PromptState *state) {
  if (!state)
    return false;
  if (g_view == ANKI_VIEW_CARD) {
    reveal_card();
    return false;
  }
  if (g_view == ANKI_VIEW_INFO)
    return false;
  if (!sk_listbox_has_selection(state->lb) || !state->lb->selected_text)
    return false;
  const char *sel = state->lb->selected_text;
  load_cards(sel);
  g_view = ANKI_VIEW_CARD;
  g_card_pos = 0;
  if (g_card_count == 0) {
    sk_message(.message = "No due cards in this deck.", .slot = TOP_CENTER,
               .timeout = 2.0);
    g_view = ANKI_VIEW_DECKS;
    load_decks();
    return false;
  }
  g_side = ANKI_SIDE_QUESTION;
  build_text(&g_cards[0], false, g_qtext, sizeof(g_qtext));
  sk_editbox_main_set_text("");
  if (state->lb->item_count)
    sk_listbox_populate(.lb = state->lb, .filter = NULL, .items = NULL,
                        .count = 0);
  drain_grade_keys();
  return false;
}

static void anki_on_close(void) {
  stats_check_day();
  double ms = sk_timer_elapsed(g_session_timer);
  if (ms > 0)
    g_today_ms += ms;
  stats_save();
  g_view = ANKI_VIEW_DECKS;
  g_focus_mode = false;
  g_big_mode = false;
  g_open_settings_applied = false;
  free_cards();
  free_decks();
}

static void open_anki(void) {
  load_decks();
  g_big_mode = false;
  g_open_settings_applied = false;
  if (sk_process_running("anki")) {
    sk_message(.slot = TOP_CENTER,
               .message =
                   "Anki is currently running please close it and try again");
    return;
  }

  stats_check_day();
  g_session_timer = sk_timer_start();
  sk_prompt(.title = "Anki", .refresh = anki_refresh, .render = anki_render,
            .enter = anki_enter, .on_close = anki_on_close);
}

static void toggle_anki(void) {
  if (g_side == ANKI_SIDE_QUESTION) {
    reveal_card();
    sk_refresh_request();
    return;
  }
  double elapsed = sk_timer_elapsed(g_answer_timer);
  grade_card(3, elapsed);
  g_card_pos++;
  next_card();
  sk_refresh_request();
}

SKALD_FEATURE_SHUTDOWN {
  stats_save();
  free_cards();
  free_decks();
}

SKALD_FEATURE_INIT {
  SkSettingsEntry *anki =
      sk_settings_entry_add_spec(.name = "Anki", .icon = "/anki.png",
                                 .desc = "Configure Anki Settings");

  sk_settings_entry_add_checkbox(
      anki, .key = "anki.open_fullscreened", .title = "Open Fullscreened",
      .sub = "Makes anki always open in fullscreen mode");

  sk_settings_entry_add_checkbox(
      anki, .key = "anki.open_hidden", .title = "Open Hidden",
      .sub = "Makes anki always open in hidden mode with no buttons shown");

  stats_load();
  sk_hotkey_register(.hotkey = "Shift+Alt+E", .cb = toggle_anki,.blacklist={"Fornite","Zen"});
  sk_feature_add(.display_name = "Anki", .on_action = open_anki,
                 .icon = "/anki.png");
}
