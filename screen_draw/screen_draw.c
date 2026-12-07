#include "core/skapi.h"
#include <math.h>
#include <stdlib.h>

#define MAX_POINTS 16384 * 4
#define MAX_STROKES 512
#define MAX_ARROWS 256

#define OPTIONS_W 300
#define OPTIONS_H 40
#define OPTIONS_X sk_monitor_geometry().w / 2 - OPTIONS_W / 1.5
#define OPTIONS_Y 30

typedef struct {
  int offset;
  int count;
  int radius;
  ColorRef color;
} Stroke;

typedef struct {
  int x0, y0, x1, y1;
  int radius;
  ColorRef color;
} Arrow;

typedef struct {
  int bx, by, px, py;
} ArrowHead;

static Arrow arrows[MAX_ARROWS];
static int arrow_count;
static bool arrow_dragging;
static int arrow_start_x, arrow_start_y, arrow_cur_x, arrow_cur_y;

typedef enum {
  STATE_PEN,
  STATE_RECT,
  STATE_ARROW,
} State;

static SkWidget *widget;
static bool active;
static SkPos points[MAX_POINTS];
static Stroke strokes[MAX_STROKES];
static int point_count;
static int stroke_count;
static bool drawing;
static int last_x = -99999;
static int last_y = -99999;
static int radius = 4;
static int origin_x;
static int origin_y;
static bool rect_dragging = false;
static int rect_start_x = 0;
static int rect_start_y = 0;
static int rect_cur_x = 0;
static int rect_cur_y = 0;
static State draw_state = STATE_PEN;

static bool stroke_begin(void) {
  if (stroke_count >= MAX_STROKES || point_count >= MAX_POINTS)
    return false;
  strokes[stroke_count].offset = point_count;
  strokes[stroke_count].count = 0;
  strokes[stroke_count].radius = radius;
  strokes[stroke_count].color = SK_RED;
  stroke_count++;
  return true;
}

static int point_in_options(int x, int y) {
  return (x >= OPTIONS_X && x <= OPTIONS_X + OPTIONS_W &&
          y >= OPTIONS_Y && y <= OPTIONS_Y + OPTIONS_H);
}

static void stroke_push_point(Stroke *s, int x, int y) {
  if (!s || point_count >= MAX_POINTS || point_in_options(x, y))
    return;
  points[point_count].x = x;
  points[point_count].y = y;
  point_count++;
  s->count++;
}

static void stroke_add_point(int x, int y) {
  if (!stroke_count || point_count >= MAX_POINTS)
    return;
  Stroke *s = &strokes[stroke_count - 1];
  if (s->count == 0) {
    stroke_push_point(s, x, y);
    return;
  }
  SkPos *last = &points[s->offset + s->count - 1];
  int x0 = (int)last->x;
  int y0 = (int)last->y;
  int dx = x - x0;
  int dy = y - y0;
  int adx = dx < 0 ? -dx : dx;
  int ady = dy < 0 ? -dy : dy;
  int steps = adx > ady ? adx : ady;
  int step_px = s->radius > 1 ? (s->radius + 1) / 2 : 1;
  if (step_px < 1)
    step_px = 1;
  if (steps < step_px) {
    if (adx == 0 && ady == 0)
      return;
    stroke_push_point(s, x, y);
    return;
  }
  for (int i = step_px; i <= steps; i += step_px) {
    int px = x0 + (dx * i) / steps;
    int py = y0 + (dy * i) / steps;
    stroke_push_point(s, px, py);
    if (point_count >= MAX_POINTS)
      return;
  }
  if (point_count > 0) {
    SkPos *tail = &points[point_count - 1];
    if ((int)tail->x != x || (int)tail->y != y)
      stroke_push_point(s, x, y);
  }
}

static void rect_bounds(int *out_x, int *out_y, int *out_w, int *out_h) {
  int x0 = rect_start_x < rect_cur_x ? rect_start_x : rect_cur_x;
  int y0 = rect_start_y < rect_cur_y ? rect_start_y : rect_cur_y;
  int x1 = rect_start_x > rect_cur_x ? rect_start_x : rect_cur_x;
  int y1 = rect_start_y > rect_cur_y ? rect_start_y : rect_cur_y;
  *out_x = x0;
  *out_y = y0;
  *out_w = x1 - x0;
  *out_h = y1 - y0;
}

static void rect_commit(void) {
  int x, y, w, h;
  rect_bounds(&x, &y, &w, &h);
  if (w <= 0 || h <= 0)
    return;
  if (!stroke_begin())
    return;
  stroke_add_point(x, y);
  stroke_add_point(x + w, y);
  stroke_add_point(x + w, y + h);
  stroke_add_point(x, y + h);
  stroke_add_point(x, y);
}

static bool arrow_head(int x0, int y0, int x1, int y1, int rad, ArrowHead *out) {
  double dx = (double)(x1 - x0);
  double dy = (double)(y1 - y0);
  double len = sqrt(dx * dx + dy * dy);
  if (len < 2.0 || !out)
    return false;
  double ux = dx / len;
  double uy = dy / len;
  int head = rad * 4 + 8;
  if ((double)head > len)
    head = (int)len;
  if (head < 6)
    head = 6;
  int half = head / 2;
  out->bx = x1 - (int)(ux * head);
  out->by = y1 - (int)(uy * head);
  out->px = (int)(-uy * half);
  out->py = (int)(ux * half);
  return true;
}

static void arrow_draw(const Arrow *a) {
  ArrowHead h;
  if (!a || !arrow_head(a->x0, a->y0, a->x1, a->y1, a->radius, &h))
    return;
  float thickness = (float)(a->radius * 2);
  sk_line_draw(.x1 = a->x0, .y1 = a->y0, .x2 = h.bx, .y2 = h.by,
               .color = a->color, .thickness = thickness);
  sk_triangle_draw(.x1 = a->x1, .y1 = a->y1, .x2 = h.bx + h.px,
                   .y2 = h.by + h.py, .x3 = h.bx - h.px, .y3 = h.by - h.py,
                   .color = a->color, .filled = true);
}

static void arrow_commit(void) {
  if (arrow_count >= MAX_ARROWS)
    return;
  if (arrow_start_x == arrow_cur_x && arrow_start_y == arrow_cur_y)
    return;
  Arrow *a = &arrows[arrow_count++];
  a->x0 = arrow_start_x;
  a->y0 = arrow_start_y;
  a->x1 = arrow_cur_x;
  a->y1 = arrow_cur_y;
  a->radius = radius;
  a->color = SK_RED;
}

static void clear_drawing(void) {
  point_count = 0;
  stroke_count = 0;
  arrow_count = 0;
  drawing = false;
  rect_dragging = false;
  rect_start_x = 0;
  rect_start_y = 0;
  rect_cur_x = 0;
  rect_cur_y = 0;
  arrow_dragging = false;
  arrow_start_x = 0;
  arrow_start_y = 0;
  arrow_cur_x = 0;
  arrow_cur_y = 0;
  last_x = -99999;
  last_y = -99999;
}

static void stop_drawing(void) {
  SkWidget *w = widget;
  active = false;
  widget = NULL;
  clear_drawing();
  if (w)
    sk_widget_destroy(w);
}

static void render_options(SkWidgetState *state) {
  sk_rect_draw(.x=OPTIONS_X,.y=OPTIONS_Y,.w=OPTIONS_W,.h=OPTIONS_H,.color=sk_color_lerp(COLOR_BG,SK_BLACK,0.4f),.radius=4,.filled=true);
  sk_checkbox_place(.name="pen",.x=OPTIONS_X + 5,.y=OPTIONS_Y + 5,.w=30,.h=30,.radius=2,.image="/pen.png");
  sk_checkbox_place(.name="rect",.x=OPTIONS_X + 45,.y=OPTIONS_Y + 5,.w=30,.h=30,.radius=2,.image="/rectangle.png");
  sk_checkbox_place(.name="arrow",.x=OPTIONS_X + 85,.y=OPTIONS_Y + 5,.w=30,.h=30,.radius=2,.image="/arrow.png");
}

static void render(SkWidgetState *state) {
  SkWidget *w = state ? state->widget : widget;
  if (!active || !w)
    return;
  render_options(state);
  if (sk_checkbox_clicked("pen")) draw_state = STATE_PEN;
  if (sk_checkbox_clicked("rect")) draw_state = STATE_RECT;
  if (sk_checkbox_clicked("arrow")) draw_state = STATE_ARROW;
  if (draw_state != STATE_RECT) rect_dragging = false;

  WidgetKey key;
  while (sk_widget_poll_key(w, &key)) {
    if (!key.down)
      continue;
    if (key.vk == 'C') {
      clear_drawing(); continue;
    }
  }

  SkPos m = sk_mouse_pos();
  int x = (int)m.x - origin_x;
  int y = (int)m.y - origin_y;
  SkMouseEvent me;
  while (sk_mouse_poll(&me)) {
    if (me.button == SK_MOUSE_LEFT) {
      x = (int)me.x - origin_x;
      y = (int)me.y - origin_y;
      if (point_in_options(x,y)) continue;
      switch (draw_state) {
          case STATE_PEN: {
              if (me.down && !drawing) {
                  if (stroke_begin()) {
                      drawing = true;
                      stroke_add_point(x, y);
                      last_x = x;
                      last_y = y;
                  }
              } else if (!me.down) {
                  drawing = false;
              }
              break;
          }
          case STATE_RECT: {
              if (me.down && !rect_dragging) {
                  rect_dragging = true;
                  rect_start_x = x;
                  rect_start_y = y;
                  rect_cur_x = x;
                  rect_cur_y = y;
              } else if (me.down) {
                  rect_cur_x = x;
                  rect_cur_y = y;
              } else if (rect_dragging) {
                  rect_cur_x = x;
                  rect_cur_y = y;
                  rect_dragging = false;
                  rect_commit();
              }
              break;
          }
          case STATE_ARROW: {
              if (me.down && !arrow_dragging) {
                  arrow_dragging = true;
                  arrow_start_x = x;
                  arrow_start_y = y;
                  arrow_cur_x = x;
                  arrow_cur_y = y;
              } else if (me.down) {
                  arrow_cur_x = x;
                  arrow_cur_y = y;
              } else if (arrow_dragging) {
                  arrow_cur_x = x;
                  arrow_cur_y = y;
                  arrow_dragging = false;
                  arrow_commit();
              }
              break;
          }
      }
    }
  }

  if (drawing && (x != last_x || y != last_y)) {
    stroke_add_point(x, y);
    last_x = x;
    last_y = y;
  }

  if (rect_dragging) {
    rect_cur_x = x;
    rect_cur_y = y;
  }
  if (arrow_dragging) {
    arrow_cur_x = x;
    arrow_cur_y = y;
  }

  for (int i = 0; i < stroke_count; i++) {
    Stroke *s = &strokes[i];
    for (int j = 0; j < s->count; j++) {
      SkPos *p = &points[s->offset + j];
      sk_circle_draw(.x = (int)p->x, .y = (int)p->y, .radius = s->radius,
                     .color = s->color, .filled = true);
    }
  }

  if (rect_dragging) {
    int rx, ry, rw, rh;
    rect_bounds(&rx, &ry, &rw, &rh);
    int pw = rw - radius * 2;
    int ph = rh - radius * 2;
    if (pw > 0 && ph > 0)
      sk_rect_draw(.x = rx + radius, .y = ry + radius, .w = pw, .h = ph,
                   .color = SK_RED, .filled = false, .border = false,
                   .thickness = radius * 2);
  }

  for (int i = 0; i < arrow_count; i++)
    arrow_draw(&arrows[i]);

  if (arrow_dragging) {
    Arrow preview = {.x0 = arrow_start_x,
                     .y0 = arrow_start_y,
                     .x1 = arrow_cur_x,
                     .y1 = arrow_cur_y,
                     .radius = radius,
                     .color = SK_RED};
    arrow_draw(&preview);
  }
}

static void toggle_drawing(void) {
  if (active) {
    stop_drawing();
    return;
  }
  clear_drawing();
  active = true;
  SkRect m = sk_monitor_geometry();
  sk_checkbox_set_clicked("pen",true);
  origin_x = (int)m.x;
  origin_y = (int)m.y;
  widget =
      sk_widget(.name = "screen_draw", .x = (int)m.x, .y = (int)m.y,
                .w = (int)m.w, .h = (int)m.h, .no_bg = true, .fps = 60,
                .capture_keys = true, .render = render, .monitor_name = "auto");
}

SKALD_FEATURE_INIT {
  sk_feature_add(.display_name = "Toggle Screen Drawing",
                 .on_action = toggle_drawing);
}
