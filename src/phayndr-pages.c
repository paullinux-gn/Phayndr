/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "phayndr-pages.h"
#include <fcntl.h>
#include <glib/gi18n.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* One worker per open preview keeps the document layout across page turns.
 * One foreground request and at most one speculative read are in flight. */
struct _PhayndrPages
{
    GFile *file;
    GCancellable *cancel;
    char *key;
    gboolean pdf;
    GMutex lock;
    GSubprocess *worker;
    GSocketConnection *connection;
    guint count;
    guint current;
    GtkPicture *picture;
    GtkScrolledWindow *scroll;
    GtkLabel *label;
    GtkWidget *prev;
    GtkWidget *next;
};

typedef struct
{
    char *key;
    guint index;
    guint count;
    GdkTexture *texture;
    gsize bytes;
} CachedPage;

static GQueue cache = G_QUEUE_INIT;
static GMutex cache_lock;
static gsize cache_size;

static GdkTexture *
lookup (PhayndrPages *pages, guint index)
{
    g_autoptr (GMutexLocker) guard = g_mutex_locker_new (&cache_lock);
    for (GList *l = cache.head; l; l = l->next)
    {
        CachedPage *entry = l->data;
        if (entry->index == index && g_str_equal (pages->key, entry->key))
        {
            g_queue_unlink (&cache, l);
            g_queue_push_head_link (&cache, l);
            if (!pages->count)
                pages->count = entry->count;
            return g_object_ref (entry->texture);
        }
    }
    return NULL;
}

static void
remember (PhayndrPages *pages, guint index, GdkTexture *texture, gsize bytes)
{
    g_autoptr (GMutexLocker) guard = g_mutex_locker_new (&cache_lock);
    CachedPage *entry = g_new0 (CachedPage, 1);
    entry->key = g_strdup (pages->key);
    entry->index = index;
    entry->count = pages->count;
    entry->texture = g_object_ref (texture);
    entry->bytes = bytes;
    cache_size += bytes;
    g_queue_push_head (&cache, entry);
    while (cache_size > 64 * 1024 * 1024 || cache.length > 32)
    {
        CachedPage *old = g_queue_pop_tail (&cache);
        cache_size -= old->bytes;
        g_object_unref (old->texture);
        g_free (old->key);
        g_free (old);
    }
}

PhayndrPages *
phayndr_pages_new (GFile *file, GFileInfo *info, gboolean pdf, GCancellable *cancel)
{
    PhayndrPages *pages = g_atomic_rc_box_new0 (PhayndrPages);
    pages->file = g_object_ref (file);
    pages->cancel = g_object_ref (cancel);
    pages->pdf = pdf;
    const char *etag = g_file_info_get_etag (info);
    if (etag)
        pages->key = g_strdup_printf ("%c:%s:%" G_GOFFSET_FORMAT ":%s", pdf ? 'p' : 'o',
                                      etag, g_file_info_get_size (info), g_file_peek_path (file));
    g_mutex_init (&pages->lock);
    return pages;
}

static void
stop_worker (PhayndrPages *pages)
{
    if (pages->worker)
        g_subprocess_force_exit (pages->worker);
    g_clear_object (&pages->worker);
    g_clear_object (&pages->connection);
}

static void
pages_free (gpointer data)
{
    PhayndrPages *pages = data;
    stop_worker (pages);
    g_mutex_clear (&pages->lock);
    g_object_unref (pages->cancel);
    g_object_unref (pages->file);
    g_free (pages->key);
}

void
phayndr_pages_unref (PhayndrPages *pages)
{
    g_atomic_rc_box_release_full (pages, pages_free);
}

static void
limit_worker (gpointer data)
{
    const struct rlimit memory = { 1536UL << 20, 1536UL << 20 };
    setrlimit (RLIMIT_AS, &memory);
}

static gboolean
start_worker (PhayndrPages *pages)
{
    g_autofree char *exe = g_file_read_link ("/proc/self/exe", NULL);
    if (!exe)
        return FALSE;
    g_autofree char *dir = g_path_get_dirname (exe);
    g_autofree char *path = g_build_filename (dir, pages->pdf ? "phayndr-pdf" : "phayndr-office", NULL);
    int pair[2];
    if (!g_file_test (path, G_FILE_TEST_IS_EXECUTABLE) ||
        socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
        return FALSE;
    g_autoptr (GSubprocessLauncher) launch = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_STDERR_SILENCE);
    g_subprocess_launcher_take_stdin_fd (launch, pair[1]);
    g_autoptr (GSocket) socket = g_socket_new_from_fd (pair[0], NULL);
    if (!socket)
    {
        close (pair[0]);
        return FALSE;
    }
    int output = fcntl (pair[1], F_DUPFD_CLOEXEC, 4);
    if (output < 0)
        return FALSE;
    g_subprocess_launcher_take_stdout_fd (launch, output);
    int fd = open (g_file_peek_path (pages->file), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return FALSE;
    g_subprocess_launcher_take_fd (launch, fd, 3);
    struct stat status;
    if (fstat (fd, &status) != 0 || !S_ISREG (status.st_mode))
        return FALSE;
    g_subprocess_launcher_set_child_setup (launch, limit_worker, NULL, NULL);
    pages->worker = g_subprocess_launcher_spawn (launch, NULL, path, NULL);
    if (!pages->worker)
        return FALSE;
    g_socket_set_timeout (socket, 20);
    pages->connection = g_socket_connection_factory_create_connection (socket);
    return TRUE;
}

static GdkTexture *
read_page (PhayndrPages *pages, guint index)
{
    g_autoptr (GMutexLocker) guard = g_mutex_locker_new (&pages->lock);
    if (g_cancellable_is_cancelled (pages->cancel))
        return NULL;
    GdkTexture *hit = pages->key ? lookup (pages, index) : NULL;
    if (hit)
        return hit;
    if (!pages->connection && !start_worker (pages))
        return NULL;

    GIOStream *stream = G_IO_STREAM (pages->connection);
    GInputStream *input = g_io_stream_get_input_stream (stream);
    GOutputStream *output = g_io_stream_get_output_stream (stream);
    guint32 request = GUINT32_TO_LE (index), header[3];
    gsize got;
    g_autofree guint8 *pixels = NULL;
    g_autoptr (GBytes) bytes = NULL;
    if (!g_output_stream_write_all (output, &request, sizeof request, NULL, pages->cancel, NULL) ||
        !g_input_stream_read_all (input, header, sizeof header, &got, pages->cancel, NULL) || got != sizeof header)
        goto failed;
    guint width = GUINT32_FROM_LE (header[0]);
    guint height = GUINT32_FROM_LE (header[1]);
    guint count = GUINT32_FROM_LE (header[2]);
    if (!width || !height || width > 2401 || height > 2401 || count <= index ||
        (pages->count && count != pages->count))
        goto failed;
    gsize size = width * height * 4;
    pixels = g_malloc (size);
    if (!g_input_stream_read_all (input, pixels, size, &got, pages->cancel, NULL) || got != size)
        goto failed;
    bytes = g_bytes_new_take (g_steal_pointer (&pixels), size);
    GdkTexture *texture = gdk_memory_texture_new (width, height,
                                                 pages->pdf ? GDK_MEMORY_DEFAULT : GDK_MEMORY_R8G8B8A8_PREMULTIPLIED,
                                                 bytes, width * 4);
    if (!pages->count)
        pages->count = count;
    if (pages->key)
        remember (pages, index, texture, size);
    if (count == 1)
        stop_worker (pages);
    return texture;

failed:
    stop_worker (pages);
    return NULL;
}

GdkTexture *
phayndr_pages_first (PhayndrPages *pages)
{
    return read_page (pages, 0);
}

static void
load_page (GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    PhayndrPages *pages = data;
    guint index = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (task), "index"));
    GdkTexture *texture = read_page (pages, index);
    g_task_return_pointer (task, texture, texture ? g_object_unref : NULL);
}

static void
queue_page (PhayndrPages *pages, guint index, GAsyncReadyCallback callback)
{
    g_autoptr (GTask) task = g_task_new (NULL, pages->cancel, callback, NULL);
    g_task_set_task_data (task, g_atomic_rc_box_acquire (pages), (GDestroyNotify) phayndr_pages_unref);
    g_object_set_data (G_OBJECT (task), "index", GUINT_TO_POINTER (index));
    if (!callback)
        g_task_set_priority (task, G_PRIORITY_LOW);
    g_task_run_in_thread (task, load_page);
}

static void
update_controls (PhayndrPages *pages)
{
    g_autofree char *position = g_strdup_printf ("%u / %u", pages->current + 1, pages->count);
    gtk_label_set_text (pages->label, position);
    gtk_widget_set_sensitive (pages->prev, pages->current > 0);
    gtk_widget_set_sensitive (pages->next, pages->current + 1 < pages->count);
}

static void
page_ready (GObject *source, GAsyncResult *result, gpointer data)
{
    GTask *task = G_TASK (result);
    PhayndrPages *pages = g_task_get_task_data (task);
    g_autoptr (GdkTexture) texture = g_task_propagate_pointer (task, NULL);
    if (g_cancellable_is_cancelled (pages->cancel))
        return;

    guint index = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (task), "index"));
    if (!texture)
    {
        update_controls (pages);
        gtk_label_set_text (pages->label, _("Page unavailable"));
        return;
    }
    int direction = index > pages->current ? 1 : -1;
    pages->current = index;
    gtk_picture_set_paintable (pages->picture, GDK_PAINTABLE (texture));
    gtk_adjustment_set_value (gtk_scrolled_window_get_vadjustment (pages->scroll), 0);
    update_controls (pages);
    if ((direction > 0 && index + 1 < pages->count) || (direction < 0 && index > 0))
        queue_page (pages, index + direction, NULL);
}

static void
turn_page (GtkWidget *button, PhayndrPages *pages)
{
    guint index = pages->current + (button == pages->next ? 1 : -1);
    if (index >= pages->count)
        return;
    gtk_widget_set_sensitive (pages->prev, FALSE);
    gtk_widget_set_sensitive (pages->next, FALSE);
    queue_page (pages, index, page_ready);
}

static void
release_controls (gpointer data)
{
    PhayndrPages *pages = data;
    g_cancellable_cancel (pages->cancel);
    phayndr_pages_unref (pages);
}

GtkWidget *
phayndr_pages_controls (PhayndrPages *pages, GtkPicture *picture,
                        GtkScrolledWindow *scroll, GtkWidget *fit)
{
    if (pages->count < 2)
        return fit;

    GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign (bar, GTK_ALIGN_CENTER);
    g_object_set_data_full (G_OBJECT (bar), "pages", g_atomic_rc_box_acquire (pages), release_controls);
    pages->picture = picture;
    pages->scroll = scroll;
    pages->label = GTK_LABEL (gtk_label_new (NULL));
    pages->prev = gtk_button_new_from_icon_name ("go-previous-symbolic");
    pages->next = gtk_button_new_from_icon_name ("go-next-symbolic");
    gtk_widget_set_tooltip_text (pages->prev, _("Previous Page"));
    gtk_widget_set_tooltip_text (pages->next, _("Next Page"));
    gtk_box_append (GTK_BOX (bar), pages->prev);
    gtk_box_append (GTK_BOX (bar), GTK_WIDGET (pages->label));
    gtk_box_append (GTK_BOX (bar), pages->next);
    gtk_box_append (GTK_BOX (bar), fit);
    g_signal_connect (pages->prev, "clicked", G_CALLBACK (turn_page), pages);
    g_signal_connect (pages->next, "clicked", G_CALLBACK (turn_page), pages);
    update_controls (pages);
    queue_page (pages, 1, NULL);
    return bar;
}
