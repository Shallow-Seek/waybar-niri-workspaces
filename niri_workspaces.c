// Waybar CFFI module: niri workspaces with one icon per app and a count badge
// when an app has several windows in the same workspace. Empty workspaces are
// hidden unless focused, and a line separates workspaces on different monitors.
// See README.md for build steps and configuration.
#include <gio/gdesktopappinfo.h>
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>

// --- Waybar CFFI ABI v2 (resources/custom_modules/cffi_example) ---
typedef struct wbcffi_module wbcffi_module;
typedef struct {
  wbcffi_module *obj;
  const char *waybar_version;
  GtkContainer *(*get_root_widget)(wbcffi_module *);
  void (*queue_update)(wbcffi_module *);
} wbcffi_init_info;
typedef struct {
  const char *key;
  const char *value;
} wbcffi_config_entry;
const size_t wbcffi_version = 2;

typedef struct {
  GtkWidget *box;
  int icon_size;
  gboolean all_outputs;
  char *output;  // name of the monitor this bar is on, once known
  GCancellable *cancel;
  GSocketConnection *conn;
  GDataInputStream *events;
  guint refresh_id, reconnect_id;
  GHashTable *icons;  // app_id -> GIcon
  char *shown;        // signature of the state on screen
} Mod;

typedef struct {
  char *app_id;
  GArray *ids;  // guint64 window ids, in layout order
  int focused;  // index into ids, or -1
  GtkWidget *widget;
} Group;

static void group_free(gpointer p) {
  Group *g = p;
  g_free(g->app_id);
  g_array_unref(g->ids);
  g_free(g);
}

// --- niri IPC ---
static GSocketConnection *niri_connect(void) {
  const char *path = g_getenv("NIRI_SOCKET");
  if (!path) return NULL;
  GSocketClient *client = g_socket_client_new();
  g_socket_client_set_timeout(client, 1);
  GSocketAddress *addr = g_unix_socket_address_new(path);
  GSocketConnection *c =
      g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), NULL, NULL);
  g_object_unref(addr);
  g_object_unref(client);
  return c;
}

static gboolean niri_send(GSocketConnection *c, const char *req) {
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(c));
  return g_output_stream_write_all(out, req, strlen(req), NULL, NULL, NULL) &&
         g_output_stream_write_all(out, "\n", 1, NULL, NULL, NULL);
}

// Sends one request and returns the parsed reply (or NULL).
static JsonParser *niri_request(const char *req) {
  GSocketConnection *c = niri_connect();
  if (!c) return NULL;
  JsonParser *parser = NULL;
  if (niri_send(c, req)) {
    GDataInputStream *in =
        g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(c)));
    char *line = g_data_input_stream_read_line(in, NULL, NULL, NULL);
    if (line) {
      parser = json_parser_new();
      if (!json_parser_load_from_data(parser, line, -1, NULL)) g_clear_object(&parser);
      g_free(line);
    }
    g_object_unref(in);
  }
  g_object_unref(c);
  return parser;
}

static void niri_action(char *req) {
  JsonParser *p = niri_request(req);
  if (p) g_object_unref(p);
  g_free(req);
}

// Reply is {"Ok":{"<key>":[...]}}
static JsonArray *reply_array(JsonParser *p, const char *key) {
  JsonNode *root = p ? json_parser_get_root(p) : NULL;
  if (!root || !JSON_NODE_HOLDS_OBJECT(root)) return NULL;
  JsonNode *ok = json_object_get_member(json_node_get_object(root), "Ok");
  if (!ok || !JSON_NODE_HOLDS_OBJECT(ok)) return NULL;
  JsonNode *arr = json_object_get_member(json_node_get_object(ok), key);
  return arr && JSON_NODE_HOLDS_ARRAY(arr) ? json_node_get_array(arr) : NULL;
}

static gboolean has(JsonObject *o, const char *k) {
  return json_object_has_member(o, k) && !json_object_get_null_member(o, k);
}
static const char *str(JsonObject *o, const char *k) {
  return has(o, k) ? json_object_get_string_member(o, k) : "";
}
static gboolean flag(JsonObject *o, const char *k) {
  return has(o, k) && json_object_get_boolean_member(o, k);
}

// --- icons ---
static GIcon *find_icon(Mod *m, const char *app_id) {
  GIcon *icon = g_hash_table_lookup(m->icons, app_id);
  if (icon) return icon;

  char *file = g_strconcat(app_id, ".desktop", NULL);
  GDesktopAppInfo *info = *app_id ? g_desktop_app_info_new(file) : NULL;
  g_free(file);
  if (!info) {
    GList *all = g_app_info_get_all();
    for (GList *l = all; l && !info; l = l->next) {
      const char *wm = g_desktop_app_info_get_startup_wm_class(l->data);
      if (wm && !g_ascii_strcasecmp(wm, app_id)) info = g_object_ref(l->data);
    }
    g_list_free_full(all, g_object_unref);
  }
  if (info) {
    icon = g_app_info_get_icon(G_APP_INFO(info));
    if (icon) g_object_ref(icon);
    g_object_unref(info);
  }
  if (!icon)
    icon = g_themed_icon_new(
        *app_id && gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), app_id)
            ? app_id
            : "application-x-executable");
  g_hash_table_insert(m->icons, g_strdup(app_id), icon);
  return icon;
}

// --- UI ---
static void add_class(GtkWidget *w, const char *c) {
  gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

// GtkButton's input window covers its children, so find the icon by position.
static gboolean on_press(GtkWidget *button, GdkEventButton *ev, gpointer data) {
  (void)data;
  if (ev->type != GDK_BUTTON_PRESS || ev->button != 1) return FALSE;
  GPtrArray *groups = g_object_get_data(G_OBJECT(button), "groups");
  for (guint i = 0; i < groups->len; i++) {
    Group *g = groups->pdata[i];
    int x, y;
    if (!gtk_widget_translate_coordinates(button, g->widget, (int)ev->x, (int)ev->y, &x, &y))
      continue;
    if (x < 0 || x >= gtk_widget_get_allocated_width(g->widget)) continue;
    // Clicking an app that is already focused moves on to its next window.
    guint next = (guint)(g->focused + 1) % g->ids->len;
    niri_action(g_strdup_printf("{\"Action\":{\"FocusWindow\":{\"id\":%" G_GUINT64_FORMAT "}}}",
                                g_array_index(g->ids, guint64, next)));
    return TRUE;
  }
  guint64 *ws = g_object_get_data(G_OBJECT(button), "ws");
  niri_action(g_strdup_printf(
      "{\"Action\":{\"FocusWorkspace\":{\"reference\":{\"Id\":%" G_GUINT64_FORMAT "}}}}", *ws));
  return TRUE;
}

static gint cmp_ws(gconstpointer a, gconstpointer b) {
  JsonObject *x = *(JsonObject **)a, *y = *(JsonObject **)b;
  int c = strcmp(str(x, "output"), str(y, "output"));
  if (c) return c;
  gint64 i = json_object_get_int_member(x, "idx"), j = json_object_get_int_member(y, "idx");
  return (i > j) - (i < j);
}

// Column/row position; floating windows go last.
static void win_pos(JsonObject *w, gint64 *col, gint64 *row) {
  *col = *row = G_MAXINT64;
  if (!has(w, "layout")) return;
  JsonObject *l = json_object_get_object_member(w, "layout");
  if (!has(l, "pos_in_scrolling_layout")) return;
  JsonArray *p = json_object_get_array_member(l, "pos_in_scrolling_layout");
  *col = json_array_get_int_element(p, 0);
  *row = json_array_get_int_element(p, 1);
}

static gint cmp_win(gconstpointer a, gconstpointer b) {
  JsonObject *x = *(JsonObject **)a, *y = *(JsonObject **)b;
  gint64 c1, r1, c2, r2;
  win_pos(x, &c1, &r1);
  win_pos(y, &c2, &r2);
  if (c1 != c2) return c1 < c2 ? -1 : 1;
  if (r1 != r2) return r1 < r2 ? -1 : 1;
  gint64 i = json_object_get_int_member(x, "id"), j = json_object_get_int_member(y, "id");
  return (i > j) - (i < j);
}

static GPtrArray *sorted(JsonArray *arr, GCompareFunc cmp) {
  GPtrArray *out = g_ptr_array_new();
  for (guint i = 0; i < json_array_get_length(arr); i++)
    g_ptr_array_add(out, json_array_get_object_element(arr, i));
  g_ptr_array_sort(out, cmp);
  return out;
}

static gboolean has_windows(JsonObject *ws, GPtrArray *wins) {
  gint64 id = json_object_get_int_member(ws, "id");
  for (guint i = 0; i < wins->len; i++) {
    JsonObject *w = wins->pdata[i];
    if (has(w, "workspace_id") && json_object_get_int_member(w, "workspace_id") == id) return TRUE;
  }
  return FALSE;
}

static GtkWidget *make_workspace(Mod *m, JsonObject *ws, GPtrArray *wins) {
  guint64 id = (guint64)json_object_get_int_member(ws, "id");
  GPtrArray *groups = g_ptr_array_new_with_free_func(group_free);
  gboolean urgent = flag(ws, "is_urgent");

  for (guint i = 0; i < wins->len; i++) {
    JsonObject *w = wins->pdata[i];
    if (!has(w, "workspace_id") ||
        (guint64)json_object_get_int_member(w, "workspace_id") != id)
      continue;
    const char *app = str(w, "app_id");
    Group *g = NULL;
    for (guint k = 0; k < groups->len && !g; k++)
      if (!strcmp(((Group *)groups->pdata[k])->app_id, app)) g = groups->pdata[k];
    if (!g) {
      g = g_new0(Group, 1);
      g->app_id = g_strdup(app);
      g->ids = g_array_new(FALSE, FALSE, sizeof(guint64));
      g->focused = -1;
      g_ptr_array_add(groups, g);
    }
    if (flag(w, "is_focused")) g->focused = (int)g->ids->len;
    urgent |= flag(w, "is_urgent");
    guint64 wid = (guint64)json_object_get_int_member(w, "id");
    g_array_append_val(g->ids, wid);
  }

  GtkWidget *button = gtk_button_new();
  gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_container_add(GTK_CONTAINER(button), row);
  for (guint i = 0; i < groups->len; i++) {
    Group *g = groups->pdata[i];
    g->widget = gtk_overlay_new();
    add_class(g->widget, "niri-taskbar-btn");
    if (g->focused >= 0) add_class(g->widget, "focused");
    GtkWidget *img = gtk_image_new_from_gicon(find_icon(m, g->app_id), GTK_ICON_SIZE_MENU);
    gtk_image_set_pixel_size(GTK_IMAGE(img), m->icon_size);
    gtk_container_add(GTK_CONTAINER(g->widget), img);
    if (g->ids->len > 1) {
      gtk_widget_set_margin_end(img, 5);  // room for the badge to overhang
      char *n = g_strdup_printf("%u", g->ids->len);
      GtkWidget *badge = gtk_label_new(n);
      g_free(n);
      add_class(badge, "count");
      gtk_widget_set_halign(badge, GTK_ALIGN_END);
      gtk_widget_set_valign(badge, GTK_ALIGN_START);
      gtk_overlay_add_overlay(GTK_OVERLAY(g->widget), badge);
    }
    gtk_box_pack_start(GTK_BOX(row), g->widget, FALSE, FALSE, 0);
  }

  add_class(button, "niri-workspace");
  if (flag(ws, "is_focused")) add_class(button, "focused");
  if (flag(ws, "is_active")) add_class(button, "active");
  if (urgent) add_class(button, "urgent");
  if (!groups->len) add_class(button, "empty");
  g_object_set_data_full(G_OBJECT(button), "groups", groups, (GDestroyNotify)g_ptr_array_unref);
  g_object_set_data_full(G_OBJECT(button), "ws", g_memdup2(&id, sizeof id), g_free);
  g_signal_connect(button, "button-press-event", G_CALLBACK(on_press), NULL);
  return button;
}

// Everything the widgets depend on. Window titles are deliberately left out.
static char *signature(GPtrArray *spaces, GPtrArray *wins) {
  GString *s = g_string_new(NULL);
  for (guint i = 0; i < spaces->len; i++) {
    JsonObject *w = spaces->pdata[i];
    g_string_append_printf(s, "%" G_GINT64_FORMAT "@%s:%d%d%d;",
                           json_object_get_int_member(w, "id"), str(w, "output"),
                           flag(w, "is_focused"), flag(w, "is_active"), flag(w, "is_urgent"));
  }
  for (guint i = 0; i < wins->len; i++) {
    JsonObject *w = wins->pdata[i];
    g_string_append_printf(
        s, "%" G_GINT64_FORMAT "@%" G_GINT64_FORMAT ":%s:%d%d;",
        json_object_get_int_member(w, "id"),
        has(w, "workspace_id") ? json_object_get_int_member(w, "workspace_id") : -1,
        str(w, "app_id"), flag(w, "is_focused"), flag(w, "is_urgent"));
  }
  return g_string_free(s, FALSE);
}

// GTK 3 does not expose monitor names, so match by position with niri's outputs.
static gboolean find_output(Mod *m) {
  if (m->output) return TRUE;
  GdkWindow *win = gtk_widget_get_window(gtk_widget_get_toplevel(m->box));
  GdkMonitor *mon = win ? gdk_display_get_monitor_at_window(gdk_window_get_display(win), win) : NULL;
  if (!mon) return FALSE;
  GdkRectangle geo;
  gdk_monitor_get_geometry(mon, &geo);

  JsonParser *p = niri_request("\"Outputs\"");
  JsonNode *root = p ? json_parser_get_root(p) : NULL;
  JsonObject *o = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
  o = o && has(o, "Ok") ? json_object_get_object_member(o, "Ok") : NULL;
  o = o && has(o, "Outputs") ? json_object_get_object_member(o, "Outputs") : NULL;
  GList *names = o ? json_object_get_members(o) : NULL;
  for (GList *l = names; l && !m->output; l = l->next) {
    JsonObject *out = json_object_get_object_member(o, l->data);
    if (!has(out, "logical")) continue;  // disabled
    JsonObject *pos = json_object_get_object_member(out, "logical");
    if (json_object_get_int_member(pos, "x") == geo.x &&
        json_object_get_int_member(pos, "y") == geo.y)
      m->output = g_strdup(l->data);
  }
  g_list_free(names);
  if (p) g_object_unref(p);
  return m->output != NULL;
}

static gboolean refresh(gpointer data) {
  Mod *m = data;
  if (!m->all_outputs && !find_output(m)) {  // the bar is not on screen yet
    m->refresh_id = g_timeout_add(200, refresh, m);
    return G_SOURCE_REMOVE;
  }
  m->refresh_id = 0;
  JsonParser *pw = niri_request("\"Workspaces\""), *pn = niri_request("\"Windows\"");
  JsonArray *aw = reply_array(pw, "Workspaces"), *an = reply_array(pn, "Windows");
  if (aw && an) {
    GPtrArray *spaces = sorted(aw, cmp_ws), *wins = sorted(an, cmp_win);
    char *sig = signature(spaces, wins);
    // Rebuilding needlessly (e.g. on title changes) would disturb open tooltips.
    if (g_strcmp0(sig, m->shown)) {
      GList *old = gtk_container_get_children(GTK_CONTAINER(m->box));
      for (GList *l = old; l; l = l->next) gtk_widget_destroy(l->data);
      g_list_free(old);
      const char *output = NULL;  // monitor of the last workspace shown
      for (guint i = 0; i < spaces->len; i++) {
        JsonObject *ws = spaces->pdata[i];
        if (!m->all_outputs && strcmp(m->output, str(ws, "output"))) continue;
        if (!flag(ws, "is_focused") && !has_windows(ws, wins)) continue;
        if (output && strcmp(output, str(ws, "output"))) {
          GtkWidget *line = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
          add_class(line, "monitor-separator");
          gtk_box_pack_start(GTK_BOX(m->box), line, FALSE, FALSE, 0);
        }
        output = str(ws, "output");
        gtk_box_pack_start(GTK_BOX(m->box), make_workspace(m, ws, wins), FALSE, FALSE, 0);
      }
      gtk_widget_show_all(m->box);
      g_free(m->shown);
      m->shown = g_steal_pointer(&sig);
    }
    g_free(sig);
    g_ptr_array_unref(spaces);
    g_ptr_array_unref(wins);
  }
  if (pw) g_object_unref(pw);
  if (pn) g_object_unref(pn);
  return G_SOURCE_REMOVE;
}

static void queue_refresh(Mod *m) {
  if (!m->refresh_id) m->refresh_id = g_timeout_add(30, refresh, m);
}

// --- event stream ---
static gboolean start_events(gpointer data);

static void on_line(GObject *src, GAsyncResult *res, gpointer data) {
  GError *err = NULL;
  char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(src), res, NULL, &err);
  if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {  // module is gone
    g_error_free(err);
    g_free(line);
    return;
  }
  Mod *m = data;
  if (!line) {  // disconnected: retry
    g_clear_error(&err);
    g_clear_object(&m->events);
    g_clear_object(&m->conn);
    if (!m->reconnect_id) m->reconnect_id = g_timeout_add_seconds(2, start_events, m);
    return;
  }
  if (g_str_has_prefix(line, "{\"Workspace") ||
      (g_str_has_prefix(line, "{\"Window") &&
       !g_str_has_prefix(line, "{\"WindowFocusTimestampChanged")))
    queue_refresh(m);
  g_free(line);
  g_data_input_stream_read_line_async(m->events, G_PRIORITY_DEFAULT, m->cancel, on_line, m);
}

static gboolean start_events(gpointer data) {
  Mod *m = data;
  m->conn = niri_connect();
  if (!m->conn || !niri_send(m->conn, "\"EventStream\"")) {
    g_clear_object(&m->conn);
    if (!m->reconnect_id) m->reconnect_id = g_timeout_add_seconds(2, start_events, m);
    return G_SOURCE_CONTINUE;
  }
  m->reconnect_id = 0;
  g_socket_set_timeout(g_socket_connection_get_socket(m->conn), 0);  // idle is normal
  m->events = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(m->conn)));
  g_data_input_stream_read_line_async(m->events, G_PRIORITY_DEFAULT, m->cancel, on_line, m);
  queue_refresh(m);
  return G_SOURCE_REMOVE;
}

// --- Waybar entry points ---
void *wbcffi_init(const wbcffi_init_info *info, const wbcffi_config_entry *cfg, size_t n) {
  Mod *m = g_new0(Mod, 1);
  m->icon_size = 18;
  for (size_t i = 0; i < n; i++) {
    if (!strcmp(cfg[i].key, "icon-size") && atoi(cfg[i].value) > 0)
      m->icon_size = atoi(cfg[i].value);
    else if (!strcmp(cfg[i].key, "all-outputs"))
      m->all_outputs = g_str_has_prefix(cfg[i].value, "true");
  }
  m->icons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
  m->cancel = g_cancellable_new();
  m->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_name(m->box, "workspaces");
  add_class(m->box, "module");
  gtk_container_add(info->get_root_widget(info->obj), m->box);
  start_events(m);
  return m;
}

void wbcffi_deinit(void *p) {
  Mod *m = p;
  g_cancellable_cancel(m->cancel);
  if (m->refresh_id) g_source_remove(m->refresh_id);
  if (m->reconnect_id) g_source_remove(m->reconnect_id);
  gtk_widget_destroy(m->box);
  g_clear_object(&m->events);
  g_clear_object(&m->conn);
  g_object_unref(m->cancel);
  g_hash_table_unref(m->icons);
  g_free(m->shown);
  g_free(m->output);
  g_free(m);
}

void wbcffi_update(void *p) { (void)p; }
void wbcffi_refresh(void *p, int sig) { (void)p; (void)sig; }
void wbcffi_doaction(void *p, const char *name) { (void)p; (void)name; }
