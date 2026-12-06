#include "core/skapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BROWSER_MAX_ITEMS 4096

typedef struct {
  char name[256];
  char *path;
  bool is_dir;
} BrowserEntry;

static BrowserEntry *browser_entries;
static size_t browser_count;
static size_t browser_capacity;
static const char *browser_items[BROWSER_MAX_ITEMS];
static char browser_dir[MAX_PATH];
static bool browser_open;

typedef struct {
  char *text;
  size_t len;
  size_t cap;
  size_t cursor;
  size_t sel_start;
  size_t sel_end;
  int scroll_y;
  char *path;
  bool dirty;
} Editor;

static Editor ed;

static bool editor_selected(Editor *e) { return e->sel_start != e->sel_end; }

static void editor_clear_selection(Editor *e) {
  e->sel_start = e->cursor;
  e->sel_end = e->cursor;
}

static bool editor_reserve(Editor *e, size_t extra) {
  size_t need = e->len + extra + 1;
  if (need <= e->cap)
    return true;
  size_t cap = e->cap ? e->cap : 64;
  while (cap < need)
    cap *= 2;
  char *text = (char *)realloc(e->text, cap);
  if (!text)
    return false;
  e->text = text;
  e->cap = cap;
  return true;
}

static bool editor_set_text(Editor *e, const char *text, size_t len) {
  if (!editor_reserve(e, len))
    return false;
  memcpy(e->text, text ? text : "", len);
  e->len = len;
  e->text[e->len] = '\0';
  e->cursor = e->len;
  editor_clear_selection(e);
  e->scroll_y = 0;
  return true;
}

static void editor_delete_range(Editor *e, size_t start, size_t end) {
  if (start >= end || end > e->len)
    return;
  memmove(e->text + start, e->text + end, e->len - end + 1);
  e->len -= end - start;
  e->cursor = start;
  editor_clear_selection(e);
  e->dirty = true;
}

static bool editor_insert(Editor *e, const char *s, size_t n) {
  if (!s || n == 0)
    return true;
  if (editor_selected(e)) {
    size_t start = e->sel_start < e->sel_end ? e->sel_start : e->sel_end;
    size_t end = e->sel_start < e->sel_end ? e->sel_end : e->sel_start;
    editor_delete_range(e, start, end);
  }
  if (!editor_reserve(e, n))
    return false;
  memmove(e->text + e->cursor + n, e->text + e->cursor, e->len - e->cursor + 1);
  memcpy(e->text + e->cursor, s, n);
  e->len += n;
  e->cursor += n;
  editor_clear_selection(e);
  e->dirty = true;
  return true;
}

static void editor_backspace(Editor *e) {
  if (editor_selected(e)) {
    size_t start = e->sel_start < e->sel_end ? e->sel_start : e->sel_end;
    size_t end = e->sel_start < e->sel_end ? e->sel_end : e->sel_start;
    editor_delete_range(e, start, end);
    return;
  }
  if (e->cursor == 0)
    return;
  size_t start = e->cursor - 1;
  editor_delete_range(e, start, e->cursor);
}

static void editor_delete_forward(Editor *e) {
  if (editor_selected(e)) {
    size_t start = e->sel_start < e->sel_end ? e->sel_start : e->sel_end;
    size_t end = e->sel_start < e->sel_end ? e->sel_end : e->sel_start;
    editor_delete_range(e, start, end);
    return;
  }
  if (e->cursor >= e->len)
    return;
  editor_delete_range(e, e->cursor, e->cursor + 1);
}

static void editor_move_left(Editor *e) {
  if (e->cursor > 0)
    e->cursor--;
  editor_clear_selection(e);
}

static void editor_move_right(Editor *e) {
  if (e->cursor < e->len)
    e->cursor++;
  editor_clear_selection(e);
}

static void editor_set_path(Editor *e, const char *path) {
  free(e->path);
  e->path = NULL;
  if (path) {
    size_t n = strlen(path);
    e->path = (char *)malloc(n + 1);
    if (e->path) {
      memcpy(e->path, path, n + 1);
    }
  }
}

static bool editor_load_file(Editor *e, const char *path) {
  if (!path || !path[0])
    return false;
  char *data = sk_file_read(path);
  if (!data)
    return false;
  size_t len = strlen(data);
  bool ok = editor_set_text(e, data, len);
  free(data);
  if (!ok)
    return false;
  editor_set_path(e, path);
  e->dirty = false;
  return true;
}

static bool editor_save_file(Editor *e) {
  if (!e->path || !e->path[0])
    return false;
  if (!sk_file_write(e->path, e->text ? e->text : ""))
    return false;
  e->dirty = false;
  return true;
}

static void browser_clear(void) {
  for (size_t i = 0; i < browser_count; i++)
    free(browser_entries[i].path);
  browser_count = 0;
}

static bool browser_add(const char *name, const char *path, bool is_dir) {
  if (!name || !name[0] || !path || browser_count >= BROWSER_MAX_ITEMS)
    return false;
  for (size_t i = 0; i < browser_count; i++)
    if (strcmp(browser_entries[i].name, name) == 0)
      return false;
  if (browser_count == browser_capacity) {
    size_t cap = browser_capacity ? browser_capacity * 2 : 64;
    BrowserEntry *entries =
        (BrowserEntry *)realloc(browser_entries, cap * sizeof(*entries));
    if (!entries)
      return false;
    browser_entries = entries;
    browser_capacity = cap;
  }
  BrowserEntry *e = &browser_entries[browser_count];
  snprintf(e->name, sizeof(e->name), "%s", name);
  e->path = (char *)malloc(strlen(path) + 1);
  if (!e->path)
    return false;
  strcpy(e->path, path);
  e->is_dir = is_dir;
  browser_count++;
  return true;
}

static int browser_cmp(const void *a, const void *b) {
  const BrowserEntry *x = (const BrowserEntry *)a;
  const BrowserEntry *y = (const BrowserEntry *)b;
  if (x->is_dir != y->is_dir)
    return x->is_dir ? -1 : 1;
  return strcmp(x->name, y->name);
}

static void browser_parent_dir(const char *path, char *out, size_t cap) {
  if (!path || !path[0]) {
    snprintf(out, cap, ".");
    return;
  }
  size_t n = strlen(path);
  while (n > 1 && (path[n - 1] == '/' || path[n - 1] == '\\'))
    n--;
  size_t cut = n;
  while (cut > 0 && path[cut - 1] != '/' && path[cut - 1] != '\\')
    cut--;
  if (cut == 0) {
    snprintf(out, cap, "%c", path[0] == '/' || path[0] == '\\' ? path[0] : '.');
    return;
  }
  if (cut == 1 && (path[0] == '/' || path[0] == '\\')) {
    snprintf(out, cap, "%c", path[0]);
    return;
  }
  size_t end = cut;
  while (end > 1 && (path[end - 1] == '/' || path[end - 1] == '\\'))
    end--;
  snprintf(out, cap, "%.*s", (int)end, path);
}

static void browser_scan(void) {
  browser_clear();
  char parent[MAX_PATH];
  browser_parent_dir(browser_dir, parent, sizeof(parent));
  if (strcmp(parent, browser_dir) != 0)
    browser_add("..", parent, true);

  SkListOfFiles files = sk_dir_scan(.dir_path = browser_dir, .max_depth = 2,
                                    .strip_extension = false);
  size_t dir_len = strlen(browser_dir);
  for (size_t i = 0; i < files.count; i++) {
    const char *full = files.files[i].path;
    if (!full || strncmp(full, browser_dir, dir_len) != 0)
      continue;
    const char *rel = full + dir_len;
    while (*rel == '/' || *rel == '\\')
      rel++;
    const char *sep = rel;
    while (*sep && *sep != '/' && *sep != '\\')
      sep++;
    size_t name_len = (size_t)(sep - rel);
    if (name_len == 0 || name_len >= 256)
      continue;
    char name[256];
    memcpy(name, rel, name_len);
    name[name_len] = '\0';
    browser_add(name, full, *sep != '\0');
  }
  sk_file_list_free(&files);
  if (browser_count > 1)
    qsort(browser_entries, browser_count, sizeof(*browser_entries),
          browser_cmp);
}

static BrowserEntry *browser_find(const char *name) {
  if (!name)
    return NULL;
  for (size_t i = 0; i < browser_count; i++)
    if (strcmp(browser_entries[i].name, name) == 0)
      return &browser_entries[i];
  return NULL;
}

static void browser_refresh(PromptState *state) {
  browser_scan();
  int count = browser_count < BROWSER_MAX_ITEMS ? (int)browser_count
                                                : BROWSER_MAX_ITEMS;
  for (int i = 0; i < count; i++)
    browser_items[i] = browser_entries[i].name;
  sk_listbox_populate(.lb = state->lb, .filter = state->eb->filter,
                      .items = browser_items, .count = count);
}

static void browser_render(PromptState *state) {
  sk_text_draw(.text = browser_dir, .x = 12, .y = 8, .font_size = FontSize,
               .color = RGB(137, 180, 250));
  sk_line_draw(.x1 = 0, .y1 = 38, .x2 = state->width, .y2 = 38,
               .color = COLOR_BORDER);
  if (!sk_listbox_begin(.lb = state->lb, .item_height = FontSize * 2, .x = 0,
                        .y = 40, .w = state->width, .h = state->height - 40))
    return;
  SkListItemCtx ctx;
  while (sk_listbox_next(&ctx)) {
    BrowserEntry *entry = browser_find(ctx.text);
    unsigned long color = COLOR_TEXT;
    if (entry && entry->is_dir)
      color = RGB(137, 180, 250);
    char label[280];
    snprintf(label, sizeof(label), "%s%s", ctx.text ? ctx.text : "",
             entry && entry->is_dir ? "/" : "");
    sk_text_draw(.text = label, .x = ctx.x + 8, .y = ctx.y + 6,
                 .font_size = FontSize, .color = color);
  }
  sk_listbox_end();
}

static bool browser_enter(PromptState *state) {
  BrowserEntry *entry = browser_find(state->lb->selected_text);
  if (!entry)
    return false;
  if (entry->is_dir) {
    snprintf(browser_dir, sizeof(browser_dir), "%s", entry->path);
    browser_refresh(state);
    return false;
  }
  editor_load_file(&ed, entry->path);
  return true;
}

static void browser_close(void) { browser_open = false; }

static void editor_open(void) {
  if (browser_open)
    return;
  if (ed.path && ed.path[0])
    browser_parent_dir(ed.path, browser_dir, sizeof(browser_dir));
  else {
    char *cwd = sk_path_working_dir();
    snprintf(browser_dir, sizeof(browser_dir), "%s", cwd ? cwd : ".");
    free(cwd);
  }
  browser_open = true;
  sk_prompt_sub(.title = "Open File", .refresh = browser_refresh,
                .enter = browser_enter, .render = browser_render,
                .on_close = browser_close, .no_separators = true);
}

static bool editor_save_as(Editor *e) {
  char *path = sk_popup(.title = "Save file", .placeholder = "File path");
  if (!path || !path[0]) {
    free(path);
    return false;
  }
  editor_set_path(e, path);
  free(path);
  return editor_save_file(e);
}

static void editor_cursor_pos(Editor *e, int *line, int *col) {
  int l = 1, c = 1;
  for (size_t i = 0; i < e->cursor && e->text; i++) {
    if (e->text[i] == '\n') {
      l++;
      c = 1;
    } else {
      c++;
    }
  }
  *line = l;
  *col = c;
}

static bool editor_key(Editor *e, const SkKeyEvent *ev) {
  if (!ev || !ev->down || browser_open)
    return false;
  if ((ev->mods & SK_CTRL) && (ev->vk == SK_KEY_O || ev->vk == 'o')) {
    editor_open();
    return true;
  }
  if ((ev->mods & SK_CTRL) && (ev->mods & SK_SHIFT) &&
      (ev->vk == SK_KEY_S || ev->vk == 's')) {
    editor_save_as(e);
    return true;
  }
  if ((ev->mods & SK_CTRL) && (ev->vk == SK_KEY_S || ev->vk == 's')) {
    if (!e->path || !e->path[0])
      editor_save_as(e);
    else
      editor_save_file(e);
    return true;
  }
  if (ev->vk == SK_KEY_PRIOR) {
    e->scroll_y -= sk_text_height(FontSize) * 20;
    if (e->scroll_y < 0)
      e->scroll_y = 0;
    return true;
  }
  if (ev->vk == SK_KEY_NEXT) {
    e->scroll_y += sk_text_height(FontSize) * 20;
    return true;
  }
  if (ev->vk == SK_KEY_BACKSPACE) {
    editor_backspace(e);
    return true;
  }
  if (ev->vk == SK_KEY_DELETE) {
    editor_delete_forward(e);
    return true;
  }
  if (ev->vk == SK_KEY_RETURN) {
    editor_insert(e, "\n", 1);
    return true;
  }
  if (ev->vk == SK_KEY_TAB) {
    editor_insert(e, "  ", 2);
    return true;
  }
  if (ev->vk == SK_KEY_LEFT) {
    editor_move_left(e);
    return true;
  }
  if (ev->vk == SK_KEY_RIGHT) {
    editor_move_right(e);
    return true;
  }
  int ch = sk_key_last_char();
  if (ch >= 32 && ch < 127 && !(ev->mods & SK_CTRL) && !(ev->mods & SK_ALT)) {
    char c = (char)ch;
    editor_insert(e, &c, 1);
    return true;
  }
  return false;
}

static void editor_render(PromptState *state) {
  if (browser_open)
    return;
  SkKeyEvent ev;
  while (sk_key_poll(&ev))
    editor_key(&ed, &ev);

  int header_h = 44;
  int status_h = 30;
  int text_h = state->height - header_h - status_h;
  if (text_h < 1)
    text_h = 1;

  const char *path = ed.path && ed.path[0] ? ed.path : "(untitled)";
  sk_text_draw(.text = path, .x = 12, .y = 10, .font_size = FontSize,
               .color = RGB(137, 180, 250));
  if (ed.dirty)
    sk_text_draw(.text = "*", .x = 12 + (int)strlen(path) * FontSize / 2 + 8,
                 .y = 10, .font_size = FontSize, .color = RGB(249, 226, 175));
  sk_line_draw(.x1 = 0, .y1 = header_h, .x2 = state->width, .y2 = header_h,
               .color = COLOR_BORDER);

  sk_text_draw_scrolled(.name = "editor_text", .x = 0, .y = header_h,
                        .w = state->width, .h = text_h, .off_y = &ed.scroll_y,
                        .text = ed.text ? ed.text : "", .font_size = FontSize,
                        .color = COLOR_TEXT, .pad = 8, .wheel_px = 48,
                        .line_height = sk_text_height(FontSize) + 2);

  int line = 1, col = 1;
  editor_cursor_pos(&ed, &line, &col);
  char status[512];
  snprintf(
      status, sizeof(status),
      "Ctrl+O Open   Ctrl+S Save   Ctrl+Shift+S Save As   |   Ln %d, Col %d",
      line, col);
  int bottom = state->height - status_h;
  sk_line_draw(.x1 = 0, .y1 = bottom, .x2 = state->width, .y2 = bottom,
               .color = COLOR_BORDER);
  sk_text_draw(.text = status, .x = 12, .y = bottom, .font_size = FontSize - 2,
               .color = RGB(166, 227, 161));
}

static void editor_close(void) {
  browser_clear();
  free(browser_entries);
  browser_entries = NULL;
  browser_capacity = 0;
  free(ed.text);
  free(ed.path);
  ed.text = NULL;
  ed.path = NULL;
  ed.len = 0;
  ed.cap = 0;
  ed.cursor = 0;
  editor_clear_selection(&ed);
  ed.scroll_y = 0;
  ed.dirty = false;
}

static void editor_start(void) {
  editor_close();
  editor_set_text(&ed, "", 0);
  sk_prompt(.title = "Text Editor", .render = editor_render,
            .on_close = editor_close);
}

SKALD_FEATURE_INIT {
  sk_feature_add(.display_name = "Text Editor", .on_action = editor_start);
}
