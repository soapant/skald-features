#ifndef TERM_API_H
#define TERM_API_H

#include <stdint.h>

#if defined(_WIN32)
#define TERM_API __declspec(dllexport)
#else
#define TERM_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TermSession TermSession;

typedef struct {
  uint32_t cp;
  uint32_t fg;
  uint32_t bg;
  unsigned bold : 1;
  unsigned underline : 1;
  unsigned italic : 1;
  unsigned reverse : 1;
} TermCell;

TERM_API TermSession *term_create(int rows, int cols);
TERM_API void term_destroy(TermSession *s);
TERM_API int term_rows(TermSession *s);
TERM_API int term_cols(TermSession *s);
TERM_API void term_resize(TermSession *s, int rows, int cols);
TERM_API int term_feed(TermSession *s, const char *bytes, int len);
TERM_API int term_cell(TermSession *s, int row, int col, TermCell *out);
TERM_API int term_cursor(TermSession *s, int *row, int *col, int *visible);

TERM_API int term_spawn(TermSession *s, const char *shell);
TERM_API int term_wait(TermSession *s, int timeout_ms);
TERM_API int term_read(TermSession *s, char *buf, int cap);
TERM_API int term_send(TermSession *s, const char *bytes, int len);
TERM_API void term_winsize(TermSession *s, int rows, int cols);
TERM_API int term_alive(TermSession *s);
TERM_API void term_kill(TermSession *s);
TERM_API const char *term_error(TermSession *s);

#ifdef __cplusplus
}
#endif

#endif
