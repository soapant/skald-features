#include "core/skapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libterm/term_api.h"

typedef TermSession *(*term_create_fn)(int, int);
typedef void (*term_destroy_fn)(TermSession *);
typedef int (*term_rows_fn)(TermSession *);
typedef int (*term_cols_fn)(TermSession *);
typedef void (*term_resize_fn)(TermSession *, int, int);
typedef int (*term_feed_fn)(TermSession *, const char *, int);
typedef int (*term_cell_fn)(TermSession *, int, int, TermCell *);
typedef int (*term_cursor_fn)(TermSession *, int *, int *, int *);
typedef int (*term_spawn_fn)(TermSession *, const char *);
typedef int (*term_wait_fn)(TermSession *, int);
typedef int (*term_read_fn)(TermSession *, char *, int);
typedef int (*term_send_fn)(TermSession *, const char *, int);
typedef int (*term_alive_fn)(TermSession *);
typedef void (*term_kill_fn)(TermSession *);
typedef const char *(*term_error_fn)(TermSession *);

static SkLibrary g_lib;
static term_create_fn p_create;
static term_destroy_fn p_destroy;
static term_resize_fn p_resize;
static term_feed_fn p_feed;
static term_cell_fn p_cell;
static term_cursor_fn p_cursor;
static term_spawn_fn p_spawn;
static term_wait_fn p_wait;
static term_read_fn p_read;
static term_send_fn p_send;
static term_alive_fn p_alive;
static term_kill_fn p_kill;
static term_error_fn p_error;
static TermSession *g_session;
static int g_active;
static void term_handle_key(SkKeyEvent ev);
static void term_poll_keys(void);

#define RESOLVE(field, type, name)                                             \
  p_##field = (type)sk_library_symbol(g_lib, name)

static bool term_load_library(void) {
  if (g_lib)
    return p_create && p_spawn && p_cell;
  char *dir = sk_path_feature("terminal");
  if (!dir)
    return false;
  static const char *names[] = {"libterm.so", "term.dll", "libterm.dylib"};
  bool ok = false;
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
    if (n < 0 || (size_t)n >= sizeof(path))
      continue;
    g_lib = sk_library_open(path);
    if (!g_lib)
      continue;
    RESOLVE(create, term_create_fn, "term_create");
    RESOLVE(destroy, term_destroy_fn, "term_destroy");
    RESOLVE(resize, term_resize_fn, "term_resize");
    RESOLVE(feed, term_feed_fn, "term_feed");
    RESOLVE(cell, term_cell_fn, "term_cell");
    RESOLVE(cursor, term_cursor_fn, "term_cursor");
    RESOLVE(spawn, term_spawn_fn, "term_spawn");
    RESOLVE(wait, term_wait_fn, "term_wait");
    RESOLVE(read, term_read_fn, "term_read");
    RESOLVE(send, term_send_fn, "term_send");
    RESOLVE(alive, term_alive_fn, "term_alive");
    RESOLVE(kill, term_kill_fn, "term_kill");
    RESOLVE(error, term_error_fn, "term_error");
    ok = p_create && p_destroy && p_resize && p_feed && p_cell && p_cursor &&
         p_spawn && p_wait && p_read && p_send && p_alive && p_kill && p_error;
    if (ok)
      break;
    sk_library_close(g_lib);
    g_lib = NULL;
  }
  free(dir);
  return ok;
}

static void term_stop(void) {
  g_active = 0;
  if (g_session) {
    p_kill(g_session);
    p_destroy(g_session);
    g_session = NULL;
  }
}

static void term_start(void) {
  if (!term_load_library())
    return;
  term_stop();
  g_session = p_create(24, 80);
  if (!g_session)
    return;
  const char *shell = getenv("SHELL");
#if defined(_WIN32)
  if (!shell || !*shell)
    shell = getenv("COMSPEC");
  if (!shell || !*shell)
    shell = "cmd.exe";
#else
  if (!shell || !*shell)
    shell = "/bin/sh";
#endif
  if (!p_spawn(g_session, shell)) {
    term_stop();
    return;
  }
  sk_key_queue_clear();
}

static int utf8_encode(uint32_t cp, char *out) {
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  if (cp < 0x110000) {
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
  }
  out[0] = '?';
  return 1;
}

static void term_send_text(const char *text) {
  if (g_session)
    p_send(g_session, text, (int)strlen(text));
}

static void term_handle_key(SkKeyEvent ev) {
  if (!g_active || !g_session || !ev.down)
    return;
  int vk = ev.vk;
  bool shift = (ev.mods & SK_SHIFT) != 0;
  bool ctrl = (ev.mods & SK_CTRL) != 0;
  bool alt = (ev.mods & SK_ALT) != 0;
  char buf[16];
  int n = 0;

  if (vk >= SK_KEY_A && vk <= SK_KEY_Z) {
    buf[n++] = ctrl ? (char)(vk - SK_KEY_A + 1) : (char)(shift ? vk : vk + 32);
  } else if (vk >= SK_KEY_0 && vk <= SK_KEY_9) {
    static const char shifted[] = ")!@#$%^&*(";
    buf[n++] = shift ? shifted[vk - SK_KEY_0] : (char)vk;
  } else if (vk >= SK_KEY_F1 && vk <= SK_KEY_F12) {
    static const char *fkeys[] = {
        "\x1bOP",   "\x1bOQ",   "\x1bOR",   "\x1bOS",   "\x1b[15~", "\x1b[17~",
        "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~"};
    const char *seq = fkeys[vk - SK_KEY_F1];
    term_send_text(seq);
    return;
  } else {
    switch (vk) {
    case SK_KEY_ENTER:
      buf[n++] = '\r';
      break;
    case SK_KEY_TAB:
      buf[n++] = '\t';
      break;
    case SK_KEY_BACKSPACE:
      buf[n++] = 0x7f;
      break;
    case SK_KEY_ESCAPE:
      buf[n++] = 0x1b;
      break;
    case SK_KEY_UP:
      term_send_text("\x1b[A");
      return;
    case SK_KEY_DOWN:
      term_send_text("\x1b[B");
      return;
    case SK_KEY_RIGHT:
      term_send_text("\x1b[C");
      return;
    case SK_KEY_LEFT:
      term_send_text("\x1b[D");
      return;
    case SK_KEY_HOME:
      term_send_text("\x1b[H");
      return;
    case SK_KEY_END:
      term_send_text("\x1b[F");
      return;
    case SK_KEY_DELETE:
      term_send_text("\x1b[3~");
      return;
    case SK_KEY_PRIOR:
      term_send_text("\x1b[5~");
      return;
    case SK_KEY_NEXT:
      term_send_text("\x1b[6~");
      return;
    case SK_KEY_SPACE:
      buf[n++] = ' ';
      break;
    case SK_KEY_MINUS:
      buf[n++] = shift ? '_' : '-';
      break;
    case SK_KEY_PLUS:
      buf[n++] = shift ? '+' : '=';
      break;
    case SK_KEY_LBRACKET:
      buf[n++] = shift ? '{' : '[';
      break;
    case SK_KEY_RBRACKET:
      buf[n++] = shift ? '}' : ']';
      break;
    case SK_KEY_BACKSLASH:
      buf[n++] = shift ? '|' : '\\';
      break;
    case SK_KEY_SEMICOLON:
      buf[n++] = shift ? ':' : ';';
      break;
    case SK_KEY_APOSTROPHE:
      buf[n++] = shift ? '"' : '\'';
      break;
    case SK_KEY_GRAVE:
      buf[n++] = shift ? '~' : '`';
      break;
    case SK_KEY_COMMA:
      buf[n++] = shift ? '<' : ',';
      break;
    case SK_KEY_PERIOD:
      buf[n++] = shift ? '>' : '.';
      break;
    case SK_KEY_SLASH:
      buf[n++] = shift ? '?' : '/';
      break;
    default:
      return;
    }
  }
  if (alt && n > 0) {
    char out[17];
    out[0] = 0x1b;
    memcpy(out + 1, buf, (size_t)n);
    p_send(g_session, out, n + 1);
    return;
  }
  if (n > 0)
    p_send(g_session, buf, n);
}

static void term_poll_keys(void) {
  SkKeyEvent ev;
  while (sk_key_poll(&ev))
    term_handle_key(ev);
}

static void term_clear_prompt_buffer(PromptState *state) {
  if (!state || !state->eb || !state->eb->filter[0])
    return;
  state->eb->filter[0] = '\0';
  state->eb->cursor = 0;
  state->eb->sel_start = 0;
  state->eb->sel_end = 0;
}

static void term_refresh(PromptState *state) {
  (void)state;
  if (!g_active)
    term_start();
  g_active = g_session != NULL;
}

static bool term_enter(PromptState *state) {
  (void)state;
  if (!g_session || !p_alive(g_session)) {
    term_stop();
    sk_prompt_close();
    return false;
  }
  term_clear_prompt_buffer(state);
  return false;
}

static void term_render(PromptState *state) {
  if (!g_active || !g_session) {
    sk_text_draw(.text = "terminal unavailable", .x = 20, .y = 20);
    return;
  }
  term_poll_keys();

  term_clear_prompt_buffer(state);
  p_wait(g_session, 0);
  char chunk[8192];
  int got;
  while ((got = p_read(g_session, chunk, (int)sizeof(chunk))) > 0)
    p_feed(g_session, chunk, got);

  int cw = sk_text_width("M", FontSize);
  int ch = sk_text_height(FontSize);
  if (cw < 4)
    cw = 9;
  if (ch < 4)
    ch = 16;
  int cols = (state->width - 24) / cw;
  int rows = (state->height - 24) / ch;
  if (cols < 20)
    cols = 20;
  if (rows < 4)
    rows = 4;
  if (cols > 200)
    cols = 200;
  if (rows > 100)
    rows = 100;
  static int last_rows = -1, last_cols = -1;
  if (rows != last_rows || cols != last_cols) {
    p_resize(g_session, rows, cols);
    last_rows = rows;
    last_cols = cols;
  }

  int cr = 0, cc = 0, visible = 0;
  p_cursor(g_session, &cr, &cc, &visible);

  char line[4096];
  SkTextSegment segs[256];
  char glyph[8];
  for (int r = 0; r < rows; r++) {
    int seg_count = 0;
    size_t pos = 0;
    size_t run_start = 0;
    uint32_t run_color = 0;
    bool have_run = false;
    for (int c = 0; c < cols && pos + 10 < sizeof(line); c++) {
      TermCell cell;
      if (!p_cell(g_session, r, c, &cell))
        continue;
      int gl = utf8_encode(cell.cp, glyph);
      glyph[gl] = '\0';
      if (have_run && cell.fg != run_color) {
        line[pos++] = '\0';
        if (seg_count < (int)(sizeof(segs) / sizeof(segs[0]))) {
          segs[seg_count].text = line + run_start;
          segs[seg_count].color = run_color;
          seg_count++;
        }
        run_start = pos;
      }
      run_color = cell.fg;
      have_run = true;
      memcpy(line + pos, glyph, (size_t)gl + 1);
      pos += (size_t)gl;
    }
    if (have_run) {
      line[pos] = '\0';
      if (seg_count < (int)(sizeof(segs) / sizeof(segs[0]))) {
        segs[seg_count].text = line + run_start;
        segs[seg_count].color = run_color;
        seg_count++;
      }
    }
    for (int i = 0; i < seg_count; i++) {
      uint32_t c = segs[i].color;
      unsigned r_ch = (c >> 16) & 0xFFu;
      unsigned g_ch = (c >> 8) & 0xFFu;
      unsigned b_ch = c & 0xFFu;
      // printf("%u %u %u\n", r_ch, g_ch, b_ch);
      if (r_ch == 216 && g_ch == 216 && b_ch == 216)
        segs[i].color = COLOR_TEXT;
      if (r_ch == 0 && g_ch == 51 && b_ch == 255)
        segs[i].color = COLOR_SELECTION_HIGHLIGHT;
      if (r_ch == 0 && g_ch == 153 && b_ch == 0)
        segs[i].color = COLOR_BORDER;
    }
    sk_text_draw_segments(.segments = segs, .count = seg_count, .x = 12,
                          .y = 12 + r * ch);
  }

  if (visible && cr >= 0 && cr < rows && cc >= 0 && cc < cols) {
    sk_rect_draw(.x = 12 + cc * cw, .y = 12 + cr * ch + 2, .w = cw, .h = ch - 4,
                 .filled = true, .color = COLOR_CURSOR);
  }
}

static void term_on_close(void) {
  g_active = 0;
  sk_key_queue_clear();
  term_stop();
}

static void term_open(void) {
  sk_prompt(.title = "Terminal", .refresh = term_refresh, .render = term_render,
            .enter = term_enter, .on_close = term_on_close,
            .no_separators = true, .fps = 60);
}

SKALD_FEATURE_INIT {
  sk_cc_entry_add(.type = "Feature", .display_name = "Terminal",
                  .on_action = term_open);
}

SKALD_FEATURE_SHUTDOWN {
  term_stop();
  if (g_lib) {
    sk_library_close(g_lib);
    g_lib = NULL;
  }
}
