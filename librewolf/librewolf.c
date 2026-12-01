#include "core/skapi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <dirent.h>

static char db_path[4096] = {0};
static char exec_name[64] = "librewolf";

static void browser_scan(void) {
  char path[1024];
#if defined(_WIN32)
  const char *appdata = getenv("APPDATA");
  if (appdata)
    snprintf(path, sizeof(path), "%s\\LibreWolf", appdata);
  else
    return;
#elif defined(__linux__)
  const char *home = getenv("HOME");
  if (!home)
    return;
  snprintf(path, sizeof(path), "%s/.config/librewolf", home);
#endif
  if (!sk_file_exists(path)) {
    return;
  }
  DIR *d = opendir(path);
  if (!d) {
    return;
  }
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (e->d_name[0] == '.')
      continue;
    char subdir[2048];
    snprintf(subdir, sizeof(subdir), "%s/%s", path, e->d_name);
    DIR *d2 = opendir(subdir);
    if (!d2)
      continue;
    struct dirent *e2;
    while ((e2 = readdir(d2)) != NULL) {
      if (e2->d_name[0] == '.')
        continue;
      char full[4096];
      snprintf(full, sizeof(full), "%s/%s/places.sqlite", subdir, e2->d_name);
      if (sk_file_exists(full)) {
        snprintf(db_path, sizeof(db_path), "%s", full);
        closedir(d2);
        closedir(d);
        return;
      }
      // also direct
      snprintf(full, sizeof(full), "%s/places.sqlite", subdir);
      if (sk_file_exists(full)) {
        snprintf(db_path, sizeof(db_path), "%s", full);
        closedir(d2);
        closedir(d);
        return;
      }
    }
    closedir(d2);
  }
  closedir(d);
}

static void open_browser(void) {
  char cmd[256];
  snprintf(cmd, sizeof(cmd), "%s", exec_name);
  sk_process_launch_detached(cmd);
}

static void open_private(void) {
  char cmd[256];
  snprintf(cmd, sizeof(cmd), "%s --private-window", exec_name);
  sk_process_launch_detached(cmd);
}

static void show_bookmarks(void) {
  if (!db_path[0]) {
    sk_message(.message = "LibreWolf places.sqlite not found.");
    return;
  }
  char buf[4096] = {0};
  size_t pos = 0;
  sqlite3 *db = NULL;
  if (sk_sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) !=
      SQLITE_OK) {
    if (db)
      sk_sqlite3_close(db);
    sk_message(.message = "Could not open DB.");
    return;
  }
  sqlite3_stmt *stmt = NULL;
  if (sk_sqlite3_prepare_v2(db,
                           "SELECT p.title, p.url FROM moz_bookmarks b JOIN "
                           "moz_places p ON b.fk=p.id WHERE b.type=1 LIMIT 20;",
                           -1, &stmt, NULL) == SQLITE_OK) {
    pos += snprintf(buf + pos, sizeof(buf) - pos, "LibreWolf bookmarks:\\n");
    while (sk_sqlite3_step(stmt) == SQLITE_ROW && pos < sizeof(buf) - 256) {
      const unsigned char *title = sk_sqlite3_column_text(stmt, 0);
      const unsigned char *url = sk_sqlite3_column_text(stmt, 1);
      pos += snprintf(buf + pos, sizeof(buf) - pos, " - %s (%s)\\n",
                      title ? (const char *)title : "(no title)",
                      url ? (const char *)url : "");
    }
    sk_sqlite3_finalize(stmt);
  }
  sk_sqlite3_close(db);
  if (pos == 0)
    snprintf(buf, sizeof(buf), "No bookmarks found.");
  sk_message(.message = buf);
  return;
}

SKALD_FEATURE_INIT {
  browser_scan();
  sk_cc_entry_add(.display_name = "Open LibreWolf Window",
                  .on_enter = (bool (*)(void))open_browser, .type = "Browser",
                  .icon = "/librewolf.png");
  sk_cc_entry_add(.display_name = "Open LibreWolf Private Window",
                  .on_enter = (bool (*)(void))open_private, .type = "Browser",
                  .icon = "/librewolf.png");
  sk_cc_entry_add(.display_name = "Show LibreWolf Bookmarks",
                  .on_enter = (bool (*)(void))show_bookmarks, .type = "Browser",
                  .icon = "/librewolf.png");
}
