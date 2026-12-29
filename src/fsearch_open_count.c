#define G_LOG_DOMAIN "fsearch-open-count"

#include "fsearch_open_count.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

// 打开次数记录表：key = 完整路径（char*），value = GUINT_TO_POINTER(count)，count >= 1
static GHashTable *counts = NULL;
static GMutex counts_lock;
static gboolean counts_loaded = FALSE;
static gboolean counts_dirty = FALSE;
static guint save_timeout_id = 0;

static char *
get_counts_file_path(void) {
    return g_build_filename(g_get_user_data_dir(), "fsearch", "open_counts.tsv", NULL);
}

// 行格式：<count>\t<escaped-path>\n
// 路径中的反斜杠/制表符/换行转义为 \\ \t \n，保证任意 Linux 文件名都能正确往返
static char *
escape_path(const char *path) {
    GString *out = g_string_sized_new(strlen(path) + 16);
    for (const char *p = path; *p; p++) {
        switch (*p) {
        case '\\':
            g_string_append(out, "\\\\");
            break;
        case '\t':
            g_string_append(out, "\\t");
            break;
        case '\n':
            g_string_append(out, "\\n");
            break;
        case '\r':
            g_string_append(out, "\\r");
            break;
        default:
            g_string_append_c(out, *p);
            break;
        }
    }
    return g_string_free(out, FALSE);
}

static char *
unescape_path(const char *escaped) {
    GString *out = g_string_sized_new(strlen(escaped) + 8);
    for (const char *p = escaped; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
            case 't':
                g_string_append_c(out, '\t');
                break;
            case 'n':
                g_string_append_c(out, '\n');
                break;
            case 'r':
                g_string_append_c(out, '\r');
                break;
            case '\\':
                g_string_append_c(out, '\\');
                break;
            default:
                g_string_append_c(out, '\\');
                g_string_append_c(out, *p);
                break;
            }
        }
        else {
            g_string_append_c(out, *p);
        }
    }
    return g_string_free(out, FALSE);
}

static void
ensure_loaded_locked(void) {
    if (counts_loaded) {
        return;
    }
    counts_loaded = TRUE;
    if (!counts) {
        counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }

    g_autofree char *path = get_counts_file_path();
    g_autofree char *contents = NULL;
    gsize length = 0;
    if (!g_file_get_contents(path, &contents, &length, NULL)) {
        return;
    }

    g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
    for (guint i = 0; lines && lines[i]; i++) {
        char *line = lines[i];
        if (!line || !*line) {
            continue;
        }
        char *tab = strchr(line, '\t');
        if (!tab) {
            continue;
        }
        *tab = '\0';
        const char *count_str = line;
        const char *escaped_path = tab + 1;
        if (!*escaped_path) {
            continue;
        }
        guint64 count = g_ascii_strtoull(count_str, NULL, 10);
        if (count == 0) {
            continue;
        }
        if (count > G_MAXUINT32) {
            count = G_MAXUINT32;
        }
        g_autofree char *decoded = unescape_path(escaped_path);
        g_hash_table_replace(counts, g_strdup(decoded), GUINT_TO_POINTER((guint)count));
    }
}

// 调用方必须已持有 counts_lock
static void
save_locked(void) {
    if (!counts_dirty) {
        return;
    }
    if (!counts) {
        counts_dirty = FALSE;
        return;
    }

    g_autofree char *path = get_counts_file_path();
    g_autofree char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);

    GString *out = g_string_sized_new(4096);
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, counts);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        const char *p = k;
        guint count = GPOINTER_TO_UINT(v);
        if (!p || !*p || count == 0) {
            continue;
        }
        g_autofree char *escaped = escape_path(p);
        g_string_append_printf(out, "%u\t%s\n", count, escaped);
    }

    g_autoptr(GError) error = NULL;
    if (g_file_set_contents(path, out->str, (gssize)out->len, &error)) {
        counts_dirty = FALSE;
    }
    else if (error) {
        g_warning("[open_count] save failed: %s", error->message);
    }
    g_string_free(out, TRUE);
}

static gboolean
on_save_timeout(gpointer user_data) {
    (void)user_data;
    g_mutex_lock(&counts_lock);
    if (save_timeout_id != 0) {
        save_timeout_id = 0;
    }
    save_locked();
    g_mutex_unlock(&counts_lock);
    return G_SOURCE_REMOVE;
}

void
fsearch_open_count_init(void) {
    // 记录文件的加载延后到首次读取/写入，避免启动阶段做无谓的磁盘读取
    g_mutex_lock(&counts_lock);
    if (!counts) {
        counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    g_mutex_unlock(&counts_lock);
}

void
fsearch_open_count_shutdown(void) {
    g_mutex_lock(&counts_lock);
    if (save_timeout_id != 0) {
        g_source_remove(save_timeout_id);
        save_timeout_id = 0;
    }
    save_locked();
    g_clear_pointer(&counts, g_hash_table_unref);
    counts_loaded = FALSE;
    counts_dirty = FALSE;
    g_mutex_unlock(&counts_lock);
}

guint32
fsearch_open_count_get(const char *path) {
    if (!path || !*path) {
        return 0;
    }
    g_mutex_lock(&counts_lock);
    ensure_loaded_locked();
    gpointer value = g_hash_table_lookup(counts, path);
    guint32 count = value ? (guint32)GPOINTER_TO_UINT(value) : 0;
    g_mutex_unlock(&counts_lock);
    return count;
}

void
fsearch_open_count_record(const char *path) {
    if (!path || !*path) {
        return;
    }
    g_mutex_lock(&counts_lock);
    ensure_loaded_locked();
    gpointer value = g_hash_table_lookup(counts, path);
    guint old_count = value ? GPOINTER_TO_UINT(value) : 0;
    guint new_count = old_count < G_MAXUINT32 ? old_count + 1 : old_count;
    g_hash_table_replace(counts, g_strdup(path), GUINT_TO_POINTER(new_count));
    counts_dirty = TRUE;
    if (save_timeout_id == 0) {
        save_timeout_id = g_timeout_add_seconds(2, on_save_timeout, NULL);
    }
    g_mutex_unlock(&counts_lock);
}

GHashTable *
fsearch_open_count_snapshot(void) {
    GHashTable *snapshot = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_mutex_lock(&counts_lock);
    ensure_loaded_locked();
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, counts);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        if (k && v) {
            g_hash_table_insert(snapshot, g_strdup((const char *)k), v);
        }
    }
    g_mutex_unlock(&counts_lock);
    return snapshot;
}
