/*
   FSearch - A fast file search utility
   Copyright © 2026 Christian Boxdörfer

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, see <http://www.gnu.org/licenses/>.
   */

#define G_LOG_DOMAIN "fsearch-application"

#include "fsearch.h"
#include "fsearch_config.h"
#include "fsearch_database.h"
#include "fsearch_database_exclude_manager.h"
#include "fsearch_database_include_manager.h"
#include "fsearch_database_index_properties.h"
#include "fsearch_database_info.h"
#include "fsearch_database_work.h"
#include "fsearch_desktop_shortcut.h"
#include "fsearch_file_utils.h"
#include "fsearch_preferences_dialog.h"
#include "fsearch_preview.h"
#include "fsearch_tray.h"
#include "fsearch_window.h"
#include "fsearch_autostart.h"
#include "fsearch_context_menu.h"
#include "fsearch_global_hotkey.h"
#include "fsearch_open_count.h"

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <gio/gmenumodel.h>
#include <glib-object.h>
#include <glib.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <gtk/gtkcssprovider.h>
#include <linux/limits.h>
#include <stdbool.h>
#include <stdlib.h> // realpath()：把符号链接（文件夹快捷方式）解析成真实路径
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

struct _FsearchApplication {
    GtkApplication parent;
    FsearchDatabase *db;
    FsearchConfig *config;

    char *option_search_term;
    char *option_search_in;   // --search-in=FOLDER：限定搜索根目录
    bool new_window;
    bool minimized;
    bool start_hidden;        // --hidden：后台启动（仅托盘 + 索引）

    guint file_manager_watch_id;
    bool has_file_manager_on_bus;

    FsearchDatabaseState db_state;

    uint32_t num_files;
    uint32_t num_folders;
};

static const char *fsearch_bus_name = "io.github.cboxdoerfer.FSearch";
static const char *fsearch_db_worker_bus_name = "io.github.cboxdoerfer.FSearchDatabaseWorker";
static const char *fsearch_object_path = "/io/github/cboxdoerfer/FSearch";

G_DEFINE_TYPE(FsearchApplication, fsearch_application, GTK_TYPE_APPLICATION)

static void
set_accels_for_escape(GApplication *app);

static void
apply_integration(FsearchApplication *self);

static void
on_global_hotkey_activated(void);

static gboolean
on_global_hotkey_present_idle(gpointer data);

static void
move_search_term_to_window(FsearchApplication *self, FsearchApplicationWindow *win) {
    if (!self->option_search_term) {
        return;
    }
    GtkEntry *entry = fsearch_application_window_get_search_entry(win);
    g_return_if_fail(entry);

    gtk_entry_set_text(entry, self->option_search_term);
    g_clear_pointer(&self->option_search_term, g_free);
}

static FsearchApplicationWindow *
get_first_application_window(FsearchApplication *self) {
    GList *windows = gtk_application_get_windows(GTK_APPLICATION(self));

    if (!windows || !FSEARCH_IS_APPLICATION_WINDOW(windows->data)) {
        return NULL;
    }

    return FSEARCH_APPLICATION_WINDOW(windows->data);
}

static GString *
get_application_version(void) {
    GString *version = g_string_new(PACKAGE_VERSION);
#ifdef BUILD_CHANNEL
    if (g_strcmp0(BUILD_CHANNEL, "other") != 0) {
        g_string_append(version, " (");
        g_string_append(version, BUILD_CHANNEL);
        g_string_append(version, ")");
    }
#endif
    return version;
}

static void
show_url(FsearchApplication *self, const char *url) {
    g_return_if_fail(url);
    g_return_if_fail(FSEARCH_IS_APPLICATION(self));

    FsearchApplicationWindow *window = get_first_application_window(self);
    if (!window) {
        return;
    }

    gtk_show_uri_on_window(GTK_WINDOW(window), url, GDK_CURRENT_TIME, NULL);
}

static void
action_forum_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "https://github.com/cboxdoerfer/fsearch/discussions/");
}

static void
action_bug_report_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "https://github.com/cboxdoerfer/fsearch/issues/");
}

static void
action_donate_github_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "https://github.com/sponsors/cboxdoerfer");
}

static void
action_donate_paypal_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "https://www.paypal.com/donate/?hosted_button_id=TTXBUD7PMZXN2");
}

static void
action_online_help_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "https://github.com/cboxdoerfer/fsearch/wiki/");
}

static void
action_help_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    show_url(app, "help:fsearch");
}

static void
action_about_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    g_assert(FSEARCH_IS_APPLICATION(app));
    FsearchApplicationWindow *window = get_first_application_window(app);
    if (!window) {
        return;
    }

    g_autoptr(GString) version = get_application_version();

    gtk_show_about_dialog(GTK_WINDOW(window),
                          "program-name",
                          PACKAGE_NAME,
                          "logo-icon-name",
                          "io.github.cboxdoerfer.FSearch",
                          "license-type",
                          GTK_LICENSE_GPL_2_0,
                          "copyright",
                          "Christian Boxdörfer",
                          "website",
                          "https://github.com/cboxdoerfer/fsearch",
                          "version",
                          version->str,
                          "translator-credits",
                          _("translator-credits"),
                          "comments",
                          _("A search utility focusing on performance and advanced features"),
                          NULL);
}

static void
action_quit_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    // 真正退出：标记强制退出，让窗口关闭按钮不再最小化到托盘
    fsearch_tray_set_force_quit(TRUE);
    // Close all open windows. This ensures that all refernces to the database will be dropped and the database
    // is properly finalized.
    GList *windows = gtk_application_get_windows(GTK_APPLICATION(app));
    for (GList *l = windows; l != NULL; l = l->next) {
        gtk_window_close(GTK_WINDOW(l->data));
    }
}

static void
on_preferences_dialog_response(GtkDialog *dialog, gint response_id, gpointer user_data) {
    FsearchApplication *self = FSEARCH_APPLICATION(user_data);
    FsearchPreferencesDialog *pref_dialog = FSEARCH_PREFERENCES_DIALOG(dialog);
    if (response_id == GTK_RESPONSE_OK) {
        FsearchConfigCompareResult config_diff = {.listview_config_changed = true, .search_config_changed = true};

        FsearchConfig *new_config = fsearch_preferences_dialog_get_config(pref_dialog);
        if (self->config) {
            config_diff = config_cmp(self->config, new_config);
            g_clear_pointer(&self->config, config_free);
        }
        self->config = new_config;

        config_save(self->config);

        // 应用集成设置（自启动 / 右键菜单 / 全局快捷键）
        apply_integration(self);

        if (config_diff.database_config_changed) {
            fsearch_database_cancel_scan(self->db);
            g_autoptr(FsearchDatabaseWork) work = fsearch_database_work_new_scan(self->config->includes,
                                                                                 self->config->excludes,
                                                                                 DATABASE_INDEX_PROPERTY_FLAG_DEFAULT);
            fsearch_database_queue_work(self->db, work);
        }

        g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", new_config->enable_dark_theme, NULL);

        GList *windows = gtk_application_get_windows(GTK_APPLICATION(self));
        for (GList *w = windows; w; w = w->next) {
            FsearchApplicationWindow *window = w->data;
            if (config_diff.search_config_changed) {
                fsearch_application_window_update_query_flags(window);
            }
            if (config_diff.listview_config_changed) {
                fsearch_application_window_update_listview_config(window);
            }
        }

        set_accels_for_escape(G_APPLICATION(self));
    }
}

static void
action_preferences_activated(GSimpleAction *action, GVariant *parameter, gpointer gapp) {
    g_assert(FSEARCH_IS_APPLICATION(gapp));
    FsearchApplication *self = FSEARCH_APPLICATION(gapp);

    const FsearchPreferencesDialogPage page = g_variant_get_uint32(parameter);

    GtkWindow *win_active = gtk_application_get_active_window(GTK_APPLICATION(self));
    if (!win_active) {
        return;
    }

    GtkWidget *pref = GTK_WIDGET(fsearch_preferences_dialog_new(win_active, self->config));
    fsearch_preferences_dialog_set_page(FSEARCH_PREFERENCES_DIALOG(pref), page);
    g_signal_connect(GTK_DIALOG(pref), "response", G_CALLBACK(on_preferences_dialog_response), self);
    gtk_dialog_run(GTK_DIALOG(pref));
    g_clear_pointer(&pref, gtk_widget_destroy);
}

static void
action_cancel_update_database_activated(GSimpleAction *action, GVariant *parameter, gpointer user_data) {
    FsearchApplication *self = FSEARCH_APPLICATION_DEFAULT;
    fsearch_database_cancel_scan(self->db);
}

static void
action_update_database_activated(GSimpleAction *action, GVariant *parameter, gpointer user_data) {
    FsearchApplication *self = FSEARCH_APPLICATION_DEFAULT;

    fsearch_database_cancel_scan(self->db);

    g_autoptr(FsearchDatabaseWork) work = fsearch_database_work_new_rescan();
    fsearch_database_queue_work(self->db, work);
}

static void
show_app_window(FsearchApplication *self, FsearchApplicationWindow *app_window, gboolean minimized) {
    g_return_if_fail(FSEARCH_IS_APPLICATION(self));
    g_return_if_fail(FSEARCH_IS_APPLICATION_WINDOW(app_window));

    move_search_term_to_window(self, app_window);
    fsearch_application_window_focus_search_entry(app_window);

    if (minimized) {
        gtk_widget_show(GTK_WIDGET(app_window));
        gtk_window_iconify(GTK_WINDOW(app_window));
    }
    else {
        gtk_window_present_with_time(GTK_WINDOW(app_window), gtk_get_current_event_time());
    }
}

static void
action_new_window_activated(GSimpleAction *action, GVariant *parameter, gpointer app) {
    FsearchApplicationWindow *app_window = fsearch_application_window_new(FSEARCH_APPLICATION(app));
    FsearchApplication *self = FSEARCH_APPLICATION(app);
    gboolean minimized = g_variant_get_boolean(parameter);

    show_app_window(self, app_window, minimized);
}

static void
fsearch_application_shutdown(GApplication *app) {
    g_assert(FSEARCH_IS_APPLICATION(app));
    FsearchApplication *self = FSEARCH_APPLICATION(app);

    fsearch_tray_shutdown();

    // 注销全局快捷键（移除 X11 抓取与根窗口事件过滤器）
    fsearch_global_hotkey_shutdown();

    for (GList *windows = gtk_application_get_windows(GTK_APPLICATION(app)); windows; windows = windows->next) {
        GtkWindow *window = windows->data;
        if (FSEARCH_IS_APPLICATION_WINDOW(window)) {
            fsearch_application_window_prepare_shutdown(window);
        }
    }

    if (self->file_manager_watch_id) {
        g_bus_unwatch_name(self->file_manager_watch_id);
        self->file_manager_watch_id = 0;
    }

    // close the preview
    fsearch_preview_call_close();

    // All windows have been closed by now, now we need to notify the windowing system about that
    // otherwise the windows would be stuck unresponsive during the rest of the shutdown process
    GdkDisplay *display = gdk_display_get_default();
    if (display) {
        gdk_display_sync(display);
    }

    // Notify the session manager that the database and config are saved, in order to prevent the system from getting
    // shut down.
    const guint inhibit_cookie = gtk_application_inhibit(GTK_APPLICATION(self),
                                                         NULL,
                                                         GTK_APPLICATION_INHIBIT_LOGOUT | GTK_APPLICATION_INHIBIT_SUSPEND,
                                                         _("Saving database and config…"));

    g_clear_object(&self->db); // blocks until the database is saved

    g_clear_pointer(&self->option_search_term, g_free);

    config_save(self->config);

    // 落盘历史打开次数记录
    fsearch_open_count_shutdown();

    // database and config have been written at this point.
    if (inhibit_cookie != 0) {
        gtk_application_uninhibit(GTK_APPLICATION(self), inhibit_cookie);
    }

    g_clear_pointer(&self->config, config_free);

    G_APPLICATION_CLASS(fsearch_application_parent_class)->shutdown(app);
}

static void
fsearch_application_finalize(GObject *object) {
    FsearchApplication *self = FSEARCH_APPLICATION(object);
    g_clear_pointer(&self->option_search_term, g_free);
    g_clear_pointer(&self->option_search_in, g_free);
    G_OBJECT_CLASS(fsearch_application_parent_class)->finalize(object);
}

static void
on_file_manager_name_appeared(GDBusConnection *connection, const gchar *name, const gchar *name_owner, gpointer user_data) {
    FsearchApplication *self = FSEARCH_APPLICATION_DEFAULT;
    g_return_if_fail(self);
    self->has_file_manager_on_bus = true;
}

static void
on_file_manager_name_vanished(GDBusConnection *connection, const gchar *name, gpointer user_data) {
    FsearchApplication *self = FSEARCH_APPLICATION_DEFAULT;
    g_return_if_fail(self);
    self->has_file_manager_on_bus = false;
}

static void
set_accel_for_action(GApplication *app, const char *action, const char *accel) {
    gtk_application_set_accels_for_action(GTK_APPLICATION(app), action, (const gchar *const[]){accel, NULL});
}

static void
set_accels_for_action(GApplication *app, const char *action, const gchar *const *accels) {
    gtk_application_set_accels_for_action(GTK_APPLICATION(app), action, accels);
}

static void
set_accels_for_escape(GApplication *app) {
    FsearchApplication *self = FSEARCH_APPLICATION(app);

    if (self->config->exit_on_escape) {
        set_accels_for_action(app, "win.hide_window", (const gchar *const[]){NULL});
        set_accels_for_action(app, "app.quit", (const gchar *const[]){"<control>q", "Escape", NULL});
    }
    else {
        set_accel_for_action(app, "win.hide_window", "Escape");
        set_accel_for_action(app, "app.quit", "<control>q");
    }
}

static void
on_database_scan_started(FsearchDatabase *db, gpointer user_data) {
    FsearchApplication *self = (FsearchApplication *)user_data;
    g_assert(FSEARCH_IS_APPLICATION(self));
    self->db_state = FSEARCH_DATABASE_STATE_SCANNING;
}

static void
on_database_load_started(FsearchDatabase *db, gpointer user_data) {
    FsearchApplication *self = (FsearchApplication *)user_data;
    g_assert(FSEARCH_IS_APPLICATION(self));
    self->db_state = FSEARCH_DATABASE_STATE_LOADING;
}

static void
on_database_update_finished(FsearchDatabase *db, FsearchDatabaseInfo *info, gpointer user_data) {
    FsearchApplication *self = (FsearchApplication *)user_data;
    g_assert(FSEARCH_IS_APPLICATION(self));
    self->num_files = fsearch_database_info_get_num_files(info);
    self->num_folders = fsearch_database_info_get_num_folders(info);
    self->db_state = FSEARCH_DATABASE_STATE_IDLE;
}

static void
on_database_load_finished(FsearchDatabase *db, FsearchDatabaseInfo *info, gpointer user_data) {
    FsearchApplication *self = (FsearchApplication *)user_data;
    g_assert(FSEARCH_IS_APPLICATION(self));

    on_database_update_finished(db, info, user_data);

    g_autoptr(FsearchDatabaseIncludeManager) db_includes = fsearch_database_info_get_include_manager(info);
    g_autoptr(FsearchDatabaseExcludeManager) db_excludes = fsearch_database_info_get_exclude_manager(info);

    const bool includes_changed = !fsearch_database_include_manager_equal(db_includes, self->config->includes);
    const bool excludes_changed = !fsearch_database_exclude_manager_equal(db_excludes, self->config->excludes);

    if (includes_changed || excludes_changed) {
        g_debug("[app] database config differs from config file, triggering rescan");
        fsearch_database_cancel_scan(self->db);
        g_autoptr(FsearchDatabaseWork) work = fsearch_database_work_new_scan(self->config->includes,
                                                                             self->config->excludes,
                                                                             DATABASE_INDEX_PROPERTY_FLAG_DEFAULT);
        fsearch_database_queue_work(self->db, work);
    }
}

static void
fsearch_application_startup(GApplication *app) {
    g_assert(FSEARCH_IS_APPLICATION(app));
    G_APPLICATION_CLASS(fsearch_application_parent_class)->startup(app);

    FsearchApplication *self = FSEARCH_APPLICATION(app);

    config_make_dir();

    char data_dir[PATH_MAX] = "";
    fsearch_file_utils_init_data_dir_path(data_dir, sizeof(data_dir));
    fsearch_file_utils_create_dir(data_dir);

    self->config = calloc(1, sizeof(FsearchConfig));
    g_assert(self->config);
    if (!config_load(self->config)) {
        config_load_default(self->config);
    }

    // 初始化历史打开次数记录（加载延迟到首次使用）
    fsearch_open_count_init();

    g_autofree char *db_file_path = g_build_filename(g_get_user_data_dir(), "fsearch", "fsearch.db", NULL);
    g_autoptr(GFile) db_file = g_file_new_for_path(db_file_path);
    self->db = fsearch_database_new(g_steal_pointer(&db_file), self->config->includes, self->config->excludes);
    self->db_state = FSEARCH_DATABASE_STATE_IDLE;

    g_signal_connect_object(self->db, "load-started", G_CALLBACK(on_database_load_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "load-finished", G_CALLBACK(on_database_load_finished), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "scan-started", G_CALLBACK(on_database_scan_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "scan-finished", G_CALLBACK(on_database_update_finished), self, G_CONNECT_AFTER);

    g_autoptr(FsearchDatabaseWork) work_load = fsearch_database_work_new_load();
    fsearch_database_queue_work(self->db, work_load);

    self->file_manager_watch_id = g_bus_watch_name(G_BUS_TYPE_SESSION,
                                                   "org.freedesktop.FileManager1",
                                                   G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                   on_file_manager_name_appeared,
                                                   on_file_manager_name_vanished,
                                                   NULL,
                                                   NULL);

    g_autoptr(GtkCssProvider) provider = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(provider, "/io/github/cboxdoerfer/fsearch/ui/shared.css");
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", self->config->enable_dark_theme, NULL);

    // 把自带图标目录加入图标主题搜索路径，并设置默认窗口图标：
    // 否则任务栏/标题栏的窗口图标会回退成主题默认的"齿轮"图标。
    // （托盘在 fsearch_tray_init 中也会做同样的 append，这里提前做并设置默认图标，
    //   确保窗口创建时（activate 阶段）就能按图标名解析到 fsearch 自己的图标。）
    {
        GtkIconTheme *theme = gtk_icon_theme_get_default();
        char buf[PATH_MAX] = "";
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            char *libexec_dir = g_path_get_dirname(buf);
            char *prefix = g_path_get_dirname(libexec_dir);
            char *icon_dir = g_build_filename(prefix, "share", "icons", NULL);
            gtk_icon_theme_append_search_path(theme, icon_dir);
            g_free(icon_dir);
            g_free(prefix);
            g_free(libexec_dir);
        }
        gtk_window_set_default_icon_name("io.github.cboxdoerfer.FSearch");
    }

    // 初始化系统托盘（点击关闭按钮时最小化到托盘依赖它）
    fsearch_tray_init();

    // 初始化全局唤起快捷键模块（X11 全局热键），并注册触发回调
    fsearch_global_hotkey_init();
    fsearch_global_hotkey_set_activate_callback(on_global_hotkey_activated);

    // 应用集成设置：开机自启动、右键菜单、全局快捷键
    apply_integration(self);

    if (self->config->show_menubar) {
        g_autoptr(GtkBuilder) menu_builder = gtk_builder_new_from_resource("/io/github/cboxdoerfer/fsearch/ui/"
                                                                           "menus.ui");
        GMenuModel *menu_model = G_MENU_MODEL(gtk_builder_get_object(menu_builder, "fsearch_main_menu"));
        gtk_application_set_menubar(GTK_APPLICATION(app), menu_model);
    }

    if (!self->config->show_menubar) {
        // When the menubar is shown, F10 is already set to open the first menu in the menubar.
        // So we only want to override the F10 action when the menu bar is hidden.
        set_accel_for_action(app, "win.toggle_app_menu", "F10");
    }
    set_accel_for_action(app, "win.toggle_focus", "Tab");
    set_accel_for_action(app, "win.focus_search", "<control>f");
    // Ctrl+N 为窗口级加速器：仅当 FSearch 窗口获得焦点（显示在前台）时才触发，
    // FSearch 不在前台时按键会传给当前聚焦的程序，不会拦截，因此可安全绑定。
    // 0.3.2 起 new_window 动作带一个 boolean 参数（true=最小化启动），故动作名需写全 "app.new_window(false)"。
    set_accel_for_action(app, "app.new_window(false)", "<control>n");
    set_accel_for_action(app, "win.select_all", "<control>a");
    set_accel_for_action(app, "win.match_case", "<control>i");
    set_accel_for_action(app, "win.search_mode", "<control>r");
    set_accel_for_action(app, "win.search_in_path", "<control>u");
    set_accel_for_action(app, "app.update_database", "<control><shift>r");
    set_accel_for_action(app, "app.preferences(uint32 0)", "<control>p");
    set_accel_for_action(app, "win.close_window", "<control>w");
    set_accel_for_action(app, "app.help", "F1");
    set_accels_for_escape(app);
}

static GActionEntry fsearch_app_entries[] = {
    {"new_window", action_new_window_activated, "b", NULL, NULL},
    {"about", action_about_activated, NULL, NULL, NULL},
    {"online_help", action_online_help_activated, NULL, NULL, NULL},
    {"help", action_help_activated, NULL, NULL, NULL},
    {"donate_paypal", action_donate_paypal_activated, NULL, NULL, NULL},
    {"donate_github", action_donate_github_activated, NULL, NULL, NULL},
    {"bug_report", action_bug_report_activated, NULL, NULL, NULL},
    {"forum", action_forum_activated, NULL, NULL, NULL},
    {"update_database", action_update_database_activated, NULL, NULL, NULL},
    {"cancel_update_database", action_cancel_update_database_activated, NULL, NULL, NULL},
    {"preferences", action_preferences_activated, "u", NULL, NULL},
    {"quit", action_quit_activated, NULL, NULL, NULL}};

static void
fsearch_application_init(FsearchApplication *app) {
    g_action_map_add_action_entries(G_ACTION_MAP(app), fsearch_app_entries, G_N_ELEMENTS(fsearch_app_entries), app);
}

// NOTE: Bump whenever we want to display a new welcome dialog
// Make sure to also update the content of the welcome dialog
#define FSEARCH_WELCOME_DIALOG_VERSION "0.3"

static int
version_compare(const char *a, const char *b) {
    g_auto(GStrv) version_a = g_strsplit(a ? a : "", ".", -1);
    g_auto(GStrv) version_b = g_strsplit(b ? b : "", ".", -1);
    const guint num_version_components_a = g_strv_length(version_a);
    const guint num_version_components_b = g_strv_length(version_b);

    for (guint i = 0; i < MAX(num_version_components_a, num_version_components_b); i++) {
        const long c_a = i < num_version_components_a ? strtol(version_a[i], NULL, 10) : 0;
        const long c_b = i < num_version_components_b ? strtol(version_b[i], NULL, 10) : 0;
        if (c_a != c_b) {
            return c_a < c_b ? -1 : 1;
        }
    }
    return 0;
}

static bool
should_show_welcome_dialog(void) {
    g_autofree gchar *state_dir = fsearch_file_utils_get_app_user_state_dir();

    // Ensure the state directory exists
    g_mkdir_with_parents(state_dir, 0700);

    g_autofree gchar *state_file = g_build_filename(state_dir, "fsearch.ini", NULL);

    g_autoptr(GKeyFile) key_file = g_key_file_new();
    bool should_show = false;

    // Try to load the existing INI file. If it fails, we assume it's the first run.
    if (g_key_file_load_from_file(key_file, state_file, G_KEY_FILE_NONE, NULL)) {
        g_autofree gchar *last_version = g_key_file_get_string(key_file, "State", "last_seen_version", NULL);

        // Only show if the user hasn't yet seen a version with this (or newer) welcome content.
        if (version_compare(last_version, FSEARCH_WELCOME_DIALOG_VERSION) < 0) {
            should_show = true;
        }
    }
    else {
        should_show = true;
    }

    if (should_show) {
        g_key_file_set_string(key_file, "State", "last_seen_version", PACKAGE_VERSION);

        g_autoptr(GError) error = NULL;
        if (!g_key_file_save_to_file(key_file, state_file, &error)) {
            g_warning("[app] Failed to write welcome state to INI: %s", error->message);
        }
    }

    return should_show;
}

static void
fsearch_welcome_dialog_show(GtkWindow *parent) {
    g_return_if_fail(parent != NULL);

    g_autoptr(GtkBuilder) builder = gtk_builder_new_from_resource("/io/github/cboxdoerfer/fsearch/ui/"
                                                                  "fsearch_welcome_dialog.ui");

    GtkWidget *dialog = GTK_WIDGET(gtk_builder_get_object(builder, "welcome_dialog"));

    if (!dialog) {
        g_warning("[app] Failed to load the welcome dialog from the UI resource.");
        return;
    }

    gtk_window_set_transient_for(GTK_WINDOW(dialog), parent);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);

    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

const char *
fsearch_application_get_option_search_in(FsearchApplication *self) {
    g_return_val_if_fail(FSEARCH_IS_APPLICATION(self), NULL);
    return self->option_search_in;
}

char *
fsearch_application_consume_option_search_in(FsearchApplication *self) {
    g_return_val_if_fail(FSEARCH_IS_APPLICATION(self), NULL);
    char *r = self->option_search_in;
    self->option_search_in = NULL;
    return r;
}

// 全局快捷键被按下时的回调：优先唤起/聚焦已有窗口，否则新开一个窗口。
// 通过 g_idle_add 延后到下一次主循环迭代再操作窗口，避免从 GDK 事件过滤器
// 内部直接调用 GTK 窗口 API 引发的重入问题。
static gboolean
on_global_hotkey_present_idle(gpointer data) {
    (void)data;
    FsearchApplication *self = FSEARCH_APPLICATION_DEFAULT;
    g_return_val_if_fail(self, G_SOURCE_REMOVE);

    FsearchApplicationWindow *window = get_first_application_window(self);
    if (window) {
        show_app_window(self, window, FALSE);
    }
    else {
        g_action_group_activate_action(G_ACTION_GROUP(self), "new_window", g_variant_new_boolean(FALSE));
    }
    return G_SOURCE_REMOVE;
}

static void
on_global_hotkey_activated(void) {
    g_idle_add((GSourceFunc)on_global_hotkey_present_idle, NULL);
}

// 根据当前配置应用集成设置（自启动、右键菜单、全局快捷键）
static void
apply_integration(FsearchApplication *self) {
    g_return_if_fail(self->config);
    fsearch_autostart_set_enabled(self->config->autostart);
    fsearch_context_menu_set_enabled(self->config->context_menu);
    fsearch_global_hotkey_set(self->config->global_hotkey);
}

static void
fsearch_application_activate(GApplication *app) {
    g_assert(FSEARCH_IS_APPLICATION(app));

    FsearchApplication *self = FSEARCH_APPLICATION(app);

    if (!self->new_window) {
        // If there's already a window make it visible
        FsearchApplicationWindow *window = get_first_application_window(FSEARCH_APPLICATION(app));
        if (window) {
            show_app_window(self, window, self->minimized);
            // 右键菜单带 --search-in 唤起已有窗口时，把范围下拉框设为该文件夹并重新搜索。
            // 用 consume 而非直接清空，与 fsearch_window.c 的 window_added 处保持同一套
            // "取走即置空"语义 —— 两个消费点互斥，谁先执行谁消费，避免范围被应用两次。
            char *opt_root = fsearch_application_consume_option_search_in(self);
            if (opt_root && *opt_root) {
                fsearch_application_window_set_scope(window, opt_root);
                g_free(opt_root);
            }
            return;
        }
    }

    g_action_group_activate_action(G_ACTION_GROUP(self), "new_window", g_variant_new_boolean(self->minimized));

    if (self->start_hidden) {
        // 后台启动：隐藏窗口，仅保留托盘图标与实时索引
        FsearchApplicationWindow *window = get_first_application_window(self);
        if (window) {
            gtk_widget_hide(GTK_WIDGET(window));
        }
    }
    else if (!self->option_search_in && should_show_welcome_dialog()) {
        FsearchApplicationWindow *window = get_first_application_window(self);
        if (window) {
            g_debug("[app] Triggering welcome dialog for version %s", PACKAGE_VERSION);
            fsearch_welcome_dialog_show(GTK_WINDOW(window));
        }
    }

    // 限定搜索根目录时（右键菜单启动），触发一次搜索以显示该文件夹内容
    FsearchApplicationWindow *win = get_first_application_window(self);
    if (win && self->option_search_in) {
        fsearch_application_window_perform_search(win);
        g_clear_pointer(&self->option_search_in, g_free);
    }

    self->new_window = false;
    self->minimized = false;
    self->start_hidden = false;
}

// 把命令行/右键菜单传入的"搜索根目录"规整为本地绝对路径。
//
// 三种输入都能正确处理：
//   1) 本地绝对路径                    —— 直接使用；
//   2) file:// URI                     —— 先按 URI 规则反转义，若因未转义的中文/空格导致
//                                         反转义失败，再直接剥掉 "file://" 前缀兜底
//                                         （dde-file-manager 5.x 的 %f 传的是 file:// URI，
//                                           但其中常含未做百分号转义的中文与空格）；
//   3) 文件夹快捷方式（.desktop 文件）   —— 解析其 URL= / Exec= 还原出所指向的源目录，
//                                         这正是"右键文件夹快捷方式 → 用 FSearch 搜索"的语义。
//
// 返回 NULL 表示无法得到有效目录（未替换的 %X 占位符、非目录、解析失败等），
// 此时调用方应退回"整个数据库"搜索而不是报错。
static char *
normalize_search_root(const char *raw) {
    if (!raw || !*raw) {
        return NULL;
    }
    // dde-file-manager 某些版本不替换占位符，直接把 %X 字面量传进来，必须忽略。
    // 真实路径不会含 %，故任何含 % 的输入都判定为未替换模板。
    if (strchr(raw, '%')) {
        return NULL;
    }

    char *local = NULL;
    if (g_str_has_prefix(raw, "file://")) {
        // 先按标准 URI 反转义；失败则直接截取前缀（兼容未转义的中文/空格路径）
        local = g_filename_from_uri(raw, NULL, NULL);
        if (!local) {
            g_autofree char *decoded = g_uri_unescape_string(raw, NULL);
            if (decoded) {
                const char *stripped = decoded + strlen("file://");
                // 去掉可能的 authority（file://host/path 形式）
                if (g_str_has_prefix(stripped, "/localhost/")) {
                    stripped += strlen("localhost");
                }
                local = g_strdup(stripped);
            }
            else {
                local = g_strdup(raw + strlen("file://"));
            }
        }
    }
    else {
        local = g_strdup(raw);
    }

    if (!local || !*local) {
        g_free(local);
        return NULL;
    }

    if (g_file_test(local, G_FILE_TEST_IS_DIR)) {
        // 【必须解析成真实路径】快捷方式可能是符号链接：g_file_test 对链接返回 IS_DIR，
        // 若直接把链接路径当搜索范围，与数据库里的真实路径前缀对不上，一条都搜不到
        //（真机实测：右键"文件夹快捷方式"→ 范围显示为快捷方式本身 → 搜不到东西）。
        // realpath 会解析整条符号链接链并规范化，得到真实目录。
        char *real = realpath(local, NULL);
        if (real) {
            g_free(local);
            local = real;
        }
        return local;
    }

    // 不是目录：尝试按"文件夹快捷方式(.desktop)"解析出目标目录
    char *resolved = fsearch_resolve_desktop_target_dir(local);
    g_free(local);
    return resolved;
}

static gint
fsearch_application_command_line(GApplication *app, GApplicationCommandLine *cmdline) {
    FsearchApplication *self = FSEARCH_APPLICATION(app);
    g_assert(FSEARCH_IS_APPLICATION(self));
    g_assert(G_IS_APPLICATION_COMMAND_LINE(cmdline));

    GVariantDict *dict = g_application_command_line_get_options_dict(cmdline);

    if (g_variant_dict_contains(dict, "new-window")) {
        self->new_window = true;
    }

    if (g_variant_dict_contains(dict, "minimized")) {
        self->minimized = true;
    }

    if (g_variant_dict_contains(dict, "hidden")) {
        self->start_hidden = true;
    }

    if (g_variant_dict_contains(dict, "preferences")) {
        g_action_group_activate_action(G_ACTION_GROUP(self), "preferences", g_variant_new_uint32(0));
        return 0;
    }

    if (g_variant_dict_contains(dict, "update-database")) {
        g_action_group_activate_action(G_ACTION_GROUP(self), "update_database", NULL);
        return 0;
    }

    const gchar *search_term = NULL;
    if (g_variant_dict_lookup(dict, "search", "&s", &search_term)) {
        g_clear_pointer(&self->option_search_term, g_free);
        self->option_search_term = g_strdup(search_term);
    }

    // --search-in：手工/脚本调用的选项（OEM 菜单已改用位置参数 Exec=… %u，见下方兜底）。
    //
    // 用 g_variant_dict_contains 而非 g_variant_dict_lookup 来判断"用户是否点了右键菜单"：
    // 前者只看键是否存在，后者还会因值为 NULL 而返回 FALSE，那样会漏判成"用户没传"，
    // 于是点错菜单项时会弹出一个全库搜索窗口。
    const gboolean search_in_requested = g_variant_dict_contains(dict, "search-in");
    if (search_in_requested) {
        const gchar *raw = NULL;
        if (g_variant_dict_lookup(dict, "search-in", "^&s", &raw) && raw) {
            g_autofree char *normalized = normalize_search_root(raw);
            if (normalized) {
                g_clear_pointer(&self->option_search_in, g_free);
                self->option_search_in = g_steal_pointer(&normalized);
            }
        }
    }
    // 兜底：OEM 菜单的 Exec 现在写的是【位置参数】形式（Exec=… %u，不带 --search-in），
    // 目标路径作为独立位置参数传入，从这里取。
    //
    // 为什么不再用 `--search-in %u`：若某个 dfm 版本没展开 %u，argv 会变成
    // ["fsearch", "--search-in"]，GOption 对缺参选项直接报错并 exit(1) ——
    // 表现为"点菜单完全没反应"（真机实测踩过）。而位置参数形式下，
    // %u 没展开时 argv 就是 ["fsearch"]，退化为正常打开窗口 —— 与 0.3.1 的
    // 实际表现一致（0.3.1 的 = 写法解析失败后也是照样开窗口，所以用户一直觉得能用）。
    //
    // 同时记录"是否存在位置参数"：若存在却解析不出目录（典型：右键了一个与应用无关的
    // .desktop 启动器），说明这是菜单点击而非正常启动，下方据此静默退出，
    // 保留 0.3.2 新增的菜单污染防护。
    gboolean positional_seen = FALSE;
    if (!self->option_search_in) {
        gint argc = 0;
        g_autofree char **argv = g_application_command_line_get_arguments(cmdline, &argc);
        for (gint i = 1; i < argc; i++) {
            if (g_str_has_prefix(argv[i], "--")) {
                continue;
            }
            // dfm 没展开字段码时会传来字面量（"%f"/"%p"/"%u" 等）。
            // 此时说明"用户点了菜单，但这个 dfm 版本不支持该字段码"——
            // 优雅退化为正常打开窗口（与 0.3.1 的实际体验一致），不算污染场景，
            // 不置 positional_seen（否则会走下面的静默退出，又变成"点了没反应"）。
            if (g_strcmp0(argv[i], "%f") == 0 || g_strcmp0(argv[i], "%F") == 0 ||
                g_strcmp0(argv[i], "%u") == 0 || g_strcmp0(argv[i], "%U") == 0 ||
                g_strcmp0(argv[i], "%p") == 0 || g_strcmp0(argv[i], "%P") == 0 ||
                g_strcmp0(argv[i], "%d") == 0 || g_strcmp0(argv[i], "%D") == 0) {
                continue;
            }
            positional_seen = TRUE;
            if (self->option_search_in) {
                continue;
            }
            g_autofree char *normalized = normalize_search_root(argv[i]);
            if (normalized) {
                self->option_search_in = g_steal_pointer(&normalized);
            }
        }
    }

    // 关键：显式带了 --search-in 却解析不出目标目录时，静默退出，绝不打开窗口。
    //
    // 原因：OEM 菜单里"文件夹快捷方式"用的是 SingleFile + MimeType=application/x-desktop，
    // dde-file-manager 会把该菜单项加到**所有** .desktop 文件的右键菜单上
    //（包括应用启动器、卸载器等无关条目）。若此时退化成"整个数据库"搜索，
    // 用户右键任意一个无关的 .desktop 都会莫名弹出一个全盘搜索窗口，非常突兀。
    // 正确行为是：只对能解析出源目录的文件夹快捷方式生效，其余静默忽略。
    //
    // 【重要】本判据依赖 `--search-in` 能进 GVariantDict，故选项类型【必须】是
    // G_OPTION_ARG_STRING，不要改成 G_OPTION_ARG_CALLBACK。
    //
    // 原因：GApplication 是单实例，跨进程时只转发 GVariantDict + argv
    // （gapplication.c 的 get_platform_data() 与 GApplicationCommandLine 的 arguments 属性）。
    // G_OPTION_ARG_CALLBACK 的值不会进 dict（add_packed_option 的守卫是 `if (!arg_data)`，
    // 而回调的 arg_data 是函数指针、非 NULL，会跳过打包），它只存在本进程的成员变量里，
    // 转发给主实例后就丢了。届时本保护会静默失效（判据恒为 FALSE），
    // 表现为右键任意一个无关的 .desktop 都弹出全库搜索窗口。
    // fsearch 是托盘常驻，"已运行"恰恰是常态，所以这个场景必须防住。
    //
    // 另注：G_OPTION_FLAG_OPTIONAL_ARG **只对 G_OPTION_ARG_CALLBACK 生效**
    // （goption.c: OPTIONAL_ARG 宏的第一个条件就是 arg == G_OPTION_ARG_CALLBACK），
    // 加在 G_OPTION_ARG_STRING 上会被**静默忽略**。因此不要指望用它兜住"缺参"：
    // 若 dfm 未展开字段码，argv 会变成 ["fsearch","--search-in"]，GOption 会报
    // "Missing argument for --search-in" 并让 g_application_run() 直接 exit(1)，
    // 根本走不到本段。该场景需要 EmptyArea 的 currentDir 为空串才触发
    // （dfm 5.x 的 emptyAreaActoins() 用 action->setData(currentDir) 传 QString），
    // 实践中最坏是 "/"，不会发生，故不做专门防御。
    //
    // 本段能兜住的是：值是字面量（未展开的 %f / %u 等，含 % → normalize_search_root 拒绝）。
    // 【必须放在静默退出判断之前】调试日志：记录右键菜单传入的 --search-in 原始值、
    // 最终解析结果与完整命令行。
    // 之前这个块写在静默退出之后，导致"点了没反应"这种最需要排查的场景反而留不下任何记录
    // （日志里看到的永远是上一次普通启动的旧值，极易误判）。
    // 排查"右键搜索无效/点了没反应"时看这个文件（正常使用时会覆盖，无副作用）。
    {
        g_autofree char *cachedir = g_build_filename(g_get_user_cache_dir(), "fsearch", NULL);
        g_mkdir_with_parents(cachedir, 0700);
        g_autofree char *logpath = g_build_filename(cachedir, "last-search-in.log", NULL);

        gint argc = 0;
        g_autofree char **argv = g_application_command_line_get_arguments(cmdline, &argc);
        g_autoptr(GString) argv_str = g_string_new(NULL);
        for (gint i = 0; i < argc; i++) {
            if (i) {
                g_string_append_c(argv_str, ' ');
            }
            g_string_append(argv_str, argv[i] ? argv[i] : "(null)");
        }

        g_autofree char *dbg =
            g_strdup_printf("search_in_requested=%s  positional_seen=%s  resolved_search_in=%s\nargv=%s\n",
                            search_in_requested ? "yes" : "no",
                            positional_seen ? "yes" : "no",
                            self->option_search_in ? self->option_search_in : "(null)",
                            argv_str->str);
        g_file_set_contents(logpath, dbg, -1, NULL);
    }

    if ((search_in_requested || positional_seen) && !self->option_search_in) {
        g_debug("[app] --search-in/位置参数未能解析出有效目录（右键目标不是文件夹/文件夹快捷方式），静默退出");
        return 0;
    }

    // 右键"用 FSearch 搜索"每次都打开一个新的独立窗口（类似 Everything），
    // 各窗口自带搜索范围下拉框，可并排搜索不同的文件夹与内容。
    if (self->option_search_in) {
        self->new_window = true;
    }

    g_application_activate(G_APPLICATION(self));
    self->new_window = false;
    self->minimized = false;
    self->start_hidden = false;

    return G_APPLICATION_CLASS(fsearch_application_parent_class)->command_line(app, cmdline);
}

typedef struct {
    GMainLoop *loop;
    bool update_called_on_primary;
} FsearchApplicationDatabaseWorker;

static void
on_action_group_changed(GDBusConnection *connection,
                        const gchar *sender_name,
                        const gchar *object_path,
                        const gchar *interface_name,
                        const gchar *signal_name,
                        GVariant *parameters,
                        gpointer user_data) {
    return;
}

static void
on_name_acquired(GDBusConnection *connection, const gchar *name, gpointer user_data) {
    FsearchApplicationDatabaseWorker *worker_ctx = user_data;

    g_autoptr(GDBusActionGroup) dbus_group = g_dbus_action_group_get(connection, fsearch_bus_name, fsearch_object_path);

    const guint signal_id = g_dbus_connection_signal_subscribe(connection,
                                                               fsearch_bus_name,
                                                               "org.gtk.Actions",
                                                               "Changed",
                                                               fsearch_object_path,
                                                               NULL,
                                                               G_DBUS_SIGNAL_FLAGS_NONE,
                                                               on_action_group_changed,
                                                               NULL,
                                                               NULL);

    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(connection,
                                                            fsearch_bus_name,
                                                            fsearch_object_path,
                                                            "org.gtk.Actions",
                                                            "DescribeAll",
                                                            NULL,
                                                            G_VARIANT_TYPE("(a{s(bgav)})"),
                                                            G_DBUS_CALL_FLAGS_NO_AUTO_START,
                                                            -1,
                                                            NULL,
                                                            NULL);
    g_dbus_connection_signal_unsubscribe(connection, signal_id);

    if (dbus_group && reply && worker_ctx) {
        g_debug("[app] trigger database update in primary instance");
        g_action_group_activate_action(G_ACTION_GROUP(dbus_group), "update_database", NULL);

        worker_ctx->update_called_on_primary = true;
    }
    if (worker_ctx) {
        g_clear_pointer(&worker_ctx->loop, g_main_loop_quit);
    }
}

static void
on_name_lost(GDBusConnection *connection, const gchar *name, gpointer user_data) {
    FsearchApplicationDatabaseWorker *worker_ctx = user_data;
    if (worker_ctx && worker_ctx->loop) {
        g_main_loop_quit(worker_ctx->loop);
    }
}

static int
database_scan_in_local_instance() {
    g_autoptr(GTimer) timer = g_timer_new();

    g_autofree FsearchConfig *config = calloc(1, sizeof(FsearchConfig));
    g_return_val_if_fail(config, EXIT_FAILURE);

    if (!config_load(config)) {
        return EXIT_FAILURE;
    }

    g_autofree char *db_file_path = g_build_filename(g_get_user_data_dir(), "fsearch", "fsearch.db", NULL);
    g_autoptr(GFile) db_file = g_file_new_for_path(db_file_path);
    g_autoptr(FsearchDatabase) db = fsearch_database_new(g_steal_pointer(&db_file), config->includes, config->excludes);
    FsearchResult result = fsearch_database_rescan_blocking(db);

    g_timer_stop(timer);
    const double seconds = g_timer_elapsed(timer, NULL);

    g_print("[fsearch] database update finished successfully in %.2f seconds\n", seconds);
    g_clear_pointer(&config, config_free);

    return result == FSEARCH_RESULT_SUCCESS ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int
fsearch_application_local_database_scan() {
    // First detect if the another instance of fsearch is already registered
    // If yes, trigger update there, so the UI is aware of the update and can display its progress
    FsearchApplicationDatabaseWorker worker_ctx = {};
    worker_ctx.loop = g_main_loop_new(NULL, FALSE);
    const guint owner_id = g_bus_own_name(G_BUS_TYPE_SESSION,
                                          fsearch_db_worker_bus_name,
                                          G_BUS_NAME_OWNER_FLAGS_NONE,
                                          NULL,
                                          on_name_acquired,
                                          on_name_lost,
                                          &worker_ctx,
                                          NULL);
    g_main_loop_run(worker_ctx.loop);
    g_bus_unown_name(owner_id);

    if (worker_ctx.update_called_on_primary) {
        // triggered update in primary instance, we're done here
        return 0;
    }
    else {
        // no primary instance found, perform update
        return database_scan_in_local_instance();
    }
}

static gint
fsearch_application_handle_local_options(GApplication *application, GVariantDict *options) {
    if (g_variant_dict_contains(options, "update-database")) {
        return fsearch_application_local_database_scan();
    }
    if (g_variant_dict_contains(options, "version")) {
        g_autoptr(GString) version = get_application_version();
        g_print("FSearch %s\n", version->str);
        return 0;
    }

    return -1;
}

static void
fsearch_application_add_option_entries(FsearchApplication *self) {
    static const GOptionEntry main_entries[] = {
        {"new-window", 0, 0, G_OPTION_ARG_NONE, NULL, N_("Open a new application window")},
        {"minimized", 0, 0, G_OPTION_ARG_NONE, NULL, N_("Minimize the application window")},
        {"hidden", 0, 0, G_OPTION_ARG_NONE, NULL, N_("Start hidden in the background (tray only)")},
        {"search-in", 0, 0, G_OPTION_ARG_STRING, NULL, N_("Limit search to the given folder"), "FOLDER"},
        {"preferences", 0, 0, G_OPTION_ARG_NONE, NULL, N_("Show the application preferences")},
        {"search", 's', 0, G_OPTION_ARG_STRING, NULL, N_("Set the search pattern"), "PATTERN"},
        {"update-database", 'u', 0, G_OPTION_ARG_NONE, NULL, N_("Update the database and exit")},
        {"version", 'v', 0, G_OPTION_ARG_NONE, NULL, N_("Print version information and exit")},
        {NULL}};

    g_assert(FSEARCH_IS_APPLICATION(self));

    g_application_add_main_option_entries(G_APPLICATION(self), main_entries);
}

static void
fsearch_application_win_added(GtkApplication *app, GtkWindow *win) {
    GTK_APPLICATION_CLASS(fsearch_application_parent_class)->window_added(app, win);
    fsearch_application_window_added(FSEARCH_APPLICATION_WINDOW(win), FSEARCH_APPLICATION(app));
}

static void
fsearch_application_class_init(FsearchApplicationClass *klass) {
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GApplicationClass *g_app_class = G_APPLICATION_CLASS(klass);
    GtkApplicationClass *gtk_app_class = GTK_APPLICATION_CLASS(klass);

    object_class->finalize = fsearch_application_finalize;

    g_app_class->activate = fsearch_application_activate;
    g_app_class->startup = fsearch_application_startup;
    g_app_class->shutdown = fsearch_application_shutdown;
    g_app_class->command_line = fsearch_application_command_line;
    g_app_class->handle_local_options = fsearch_application_handle_local_options;

    gtk_app_class->window_added = fsearch_application_win_added;
}

// Public functions

FsearchDatabaseState
fsearch_application_get_db_state(FsearchApplication *self) {
    g_assert(FSEARCH_IS_APPLICATION(self));
    return self->db_state;
}

uint32_t
fsearch_application_get_num_db_entries(FsearchApplication *self) {
    g_assert(FSEARCH_IS_APPLICATION(self));
    return self->num_files + self->num_folders;
}

FsearchDatabase *
fsearch_application_get_db(FsearchApplication *self) {
    g_assert(FSEARCH_IS_APPLICATION(self));
    return g_object_ref(self->db);
}

FsearchConfig *
fsearch_application_get_config(FsearchApplication *self) {
    g_assert(FSEARCH_IS_APPLICATION(self));
    return self->config;
}

char *
fsearch_application_get_database_file_path() {
    GString *file_path = g_string_new(g_get_user_data_dir());
    g_string_append_c(file_path, G_DIR_SEPARATOR);
    g_string_append(file_path, "fsearch");
    g_string_append_c(file_path, G_DIR_SEPARATOR);
    g_string_append(file_path, "fsearch.db");

    return g_string_free(file_path, FALSE);
}

char *
fsearch_application_get_database_dir() {
    GString *db_dir = g_string_new(g_get_user_data_dir());
    g_string_append_c(db_dir, G_DIR_SEPARATOR);
    g_string_append(db_dir, "fsearch");
    return g_string_free(db_dir, FALSE);
}

gboolean
fsearch_application_has_file_manager_on_bus(FsearchApplication *self) {
    g_assert(FSEARCH_IS_APPLICATION(self));
    return self->has_file_manager_on_bus;
}

FsearchApplication *
fsearch_application_new(void) {
    FsearchApplication *self = g_object_new(FSEARCH_APPLICATION_TYPE,
                                            "application-id",
                                            fsearch_bus_name,
                                            "flags",
                                            G_APPLICATION_HANDLES_COMMAND_LINE,
                                            NULL);
    fsearch_application_add_option_entries(self);
    return self;
}