/*
   FSearch 增强版 —— 搜索结果历史打开次数统计

   记录每个搜索结果（按完整路径）被打开的次数，持久化到
   ~/.local/share/fsearch/open_counts.tsv。
   用于：
     - 结果列表"打开次数"列显示
     - 按历史打开次数排序（通过 FsearchDatabaseEntry 比较器的虚拟属性实现）
*/

#pragma once

#include <glib.h>
#include <stdint.h>

G_BEGIN_DECLS

// 加载记录文件（幂等；首次调用时才真正读盘）
void
fsearch_open_count_init(void);

// 立即落盘并释放内存（程序退出时调用）
void
fsearch_open_count_shutdown(void);

// 返回某路径的历史打开次数；未打开过返回 0
guint32
fsearch_open_count_get(const char *path);

// 记录一次打开：计数 +1，并延后（约 2 秒合并写入）持久化
void
fsearch_open_count_record(const char *path);

// 生成当前计数表的快照（path -> GUINT_TO_POINTER(count)），供后台排序线程只读使用。
// 调用方负责 g_hash_table_unref()。返回的表：key 为 g_strdup 的路径，value 为 GUINT_TO_POINTER 计数。
GHashTable *
fsearch_open_count_snapshot(void);

G_END_DECLS
