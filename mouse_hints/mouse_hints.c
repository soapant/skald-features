#include <stdbool.h>
#include <string.h>
#include "core/skapi.h"

#define NAME "mouse_hints"
#define GRID_COLS 41
#define GRID_ROWS 41
#define HINT_KEYS "abcdefghijklmnopqrstuvwxyz"
#define FONT_SIZE 13
#define MAX_HINTS 4096

static const ColorRef FG_COLOR = RGB(225, 228, 236);
static const ColorRef MATCH_COLOR = RGB(130, 170, 255);

typedef struct {
  char label[4];
  int x;
  int y;
} Hint;

static Hint hints[MAX_HINTS];
static int hint_count;
static char typed[32];
static size_t typed_len;
static bool active;
static SkWidget *widget;

static void label_at(int index, char out[4]) {
  int n = (int)strlen(HINT_KEYS);
  if (n <= 0 || index <= 0) {
    out[0] = '\0';
    return;
  }

  int rem = index - 1;
  int len = 1;
  int block = n;
  while (rem >= block && len < 3) {
    rem -= block;
    len++;
    block *= n;
  }

  out[len] = '\0';
  for (int i = len - 1; i >= 0; i--) {
    out[i] = HINT_KEYS[rem % n];
    rem /= n;
  }
}

static void build_hints(void) {
  hint_count = 0;
  int sw = sk_screen_width();
  int sh = sk_screen_height();
  int cols = GRID_COLS > 1 ? GRID_COLS : 1;
  int rows = GRID_ROWS > 1 ? GRID_ROWS : 1;
  int cell_w = sw / cols;
  int cell_h = sh / rows;
  if (cell_w < 1)
    cell_w = 1;
  if (cell_h < 1)
    cell_h = 1;

  int count = cols * rows;
  if (count > MAX_HINTS)
    count = MAX_HINTS;

  for (int row = 0; row < rows; row++) {
    for (int col = 0; col < cols; col++) {
      if (hint_count >= count)
        break;
      int x = col * cell_w;
      int y = row * cell_h;
      label_at(hint_count + 1, hints[hint_count].label);
      hints[hint_count].x = x + 30;
      hints[hint_count].y = y;
      hint_count++;
    }
  }
}

static bool is_match(const Hint *hint) {
  return typed_len == 0 ||
         strncmp(hint->label, typed, typed_len) == 0;
}

static void finish(int target_x, int target_y, bool has_target) {
  active = false;
  typed_len = 0;
  typed[0] = '\0';
  if (widget) {
    sk_widget_destroy(widget);
    widget = NULL;
  }
  if (has_target) {
    sk_mouse_click_at_rel(SK_POS(target_x, target_y));
  }
}

static void handle_key(const SkWidgetKey *key) {
  if (!key || !key->down || key->repeat)
    return;
  if (key->mods & (SK_CTRL | SK_ALT | SK_SUPER))
    return;
  if (key->vk == VK_ESCAPE) {
    finish(0, 0, false);
    return;
  }
  if (key->vk == VK_BACK) {
    if (typed_len > 0)
      typed[--typed_len] = '\0';
    return;
  }
  if (key->vk == VK_RETURN) {
    if (typed_len > 0) {
      for (int i = 0; i < hint_count; i++) {
        if (strcmp(hints[i].label, typed) == 0) {
          finish(hints[i].x, hints[i].y, true);
          return;
        }
      }
    }
    return;
  }
  if (key->vk < 'A' || key->vk > 'Z')
    return;
  char ch = (char)(key->vk - 'A' + 'a');
  if (!strchr(HINT_KEYS, ch))
    return;
  if (typed_len + 1 >= sizeof(typed))
    return;

  typed[typed_len++] = ch;
  typed[typed_len] = '\0';

  int match_count = 0;
  int match_x = 0;
  int match_y = 0;
  for (int i = 0; i < hint_count; i++) {
    if (!is_match(&hints[i]))
      continue;
    match_count++;
    match_x = hints[i].x;
    match_y = hints[i].y;
  }
  if (match_count == 0) {
    typed_len = 0;
    typed[0] = '\0';
  } else if (match_count == 1) {
    finish(match_x, match_y, true);
  }
}

static void draw_hints(void) {
  for (int i = 0; i < hint_count; i++) {
    const Hint *hint = &hints[i];
    ColorRef color = is_match(hint) ? MATCH_COLOR : FG_COLOR;
    sk_draw_text(.text = hint->label, .x = hint->x,
                 .y = hint->y, .color = color,
                 .align = "LEFT",
                 .font_size = FONT_SIZE);
  }

  if (typed_len > 0) {
    sk_draw_text_centered(.text = typed, .x = 0, .y = 4,
                          .w = sk_screen_width(), .h = FONT_SIZE + 8,
                          .color = MATCH_COLOR, .font_size = FONT_SIZE + 2);
  }
}

static void render(SkWidgetState *state) {
  if (!state || !state->widget)
    return;
  while (active) {
    SkWidgetKey key;
    if (!sk_widget_poll_key(state->widget, &key))
       break;
    handle_key(&key);
  }
  if (active)
    draw_hints();
}

static void activate(void) {
  if (active)
    return;
  build_hints();
  typed_len = 0;
  typed[0] = '\0';
  active = true;
  widget = sk_widget(.name = NAME, .x = sk_screen_width() / 2,
                     .y = sk_screen_height() / 2,
                     .w = sk_screen_width(),
                     .h = sk_screen_height(), .fps = 15,
                     .capture_keys = true, .render = render,.no_bg=true);
}

SKALD_FEATURE_INIT { sk_feature_add(.display_name = "Mouse Hints", .on_action = activate); }
