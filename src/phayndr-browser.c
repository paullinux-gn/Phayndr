/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "phayndr-browser.h"
#include "phayndr-document.h"
#include "phayndr-pages.h"
#include "nautilus-list-base-private.h"
#include "nautilus-view-item.h"
#include "nautilus-file.h"
#include "nautilus-files-view.h"
#include "nautilus-global-preferences.h"
#include "nautilus-image.h"
#include <webkit/webkit.h>
#include <glycin.h>
#include <glycin-gtk4.h>
#include <glib/gi18n.h>

static GFile *
item_location (GObject *object)
{
    if (GTK_IS_TREE_LIST_ROW (object))
    {
        g_autoptr (NautilusViewItem) item = gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (object));
        return item ? nautilus_file_get_location (nautilus_view_item_get_file (item)) : NULL;
    }
    if (G_IS_FILE_INFO (object))
        return G_FILE (g_object_ref (g_file_info_get_attribute_object (G_FILE_INFO (object), "standard::file")));
    return NULL;
}

static guint
selected_position (GtkSelectionModel *model)
{
    g_autoptr (GtkBitset) selected = gtk_selection_model_get_selection (model);
    return gtk_bitset_get_minimum (selected);
}

/* Never hold the preview widget alive while loading an earlier selection. */
typedef struct
{
    GWeakRef target;
    char *details;
    char *text;
    GdkTexture *texture;
    GIcon *icon;
    gboolean thumbnail;
    gboolean pdf;
    gboolean markup;
    gboolean html_file;
    char *office_html;
    PhayndrPages *pages;
} Preview;

static void
preview_free (Preview *preview)
{
    g_weak_ref_clear (&preview->target);
    g_free (preview->details);
    g_free (preview->text);
    g_free (preview->office_html);
    g_clear_pointer (&preview->pages, phayndr_pages_unref);
    g_clear_object (&preview->texture);
    g_clear_object (&preview->icon);
    g_free (preview);
}

/* Render only the first page, with a bounded long edge. Keep the system
 * thumbnail as a fallback when Poppler is unavailable or the PDF is locked. */
static GdkTexture *
render_pdf (GFile *file, GCancellable *cancel)
{
    g_autofree char *path = g_file_get_path (file);
    g_autoptr (GSubprocess) renderer = g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                        G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                                        NULL, "pdftoppm", "-singlefile", "-f", "1",
                                                        "-l", "1", "-scale-to", "2400", "-png", path, NULL);
    if (!renderer)
        return NULL;

    g_autoptr (GBytes) bytes = NULL;
    if (!g_subprocess_communicate (renderer, NULL, cancel, &bytes, NULL, NULL))
    {
        g_subprocess_force_exit (renderer);
        return NULL;
    }
    if (!g_subprocess_get_successful (renderer) || g_cancellable_is_cancelled (cancel))
        return NULL;
    return gdk_texture_new_from_bytes (bytes, NULL);
}

static void
read_preview (GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    GFile *file = source;
    Preview *preview = data;
    g_autoptr (GFileInfo) info = g_file_query_info (file, "standard::size,standard::content-type,standard::icon,standard::type,etag::value",
                                                   G_FILE_QUERY_INFO_NONE, cancel, NULL);
    if (!info || g_task_return_error_if_cancelled (task))
    {
        if (!info)
            g_task_return_boolean (task, FALSE);
        return;
    }

    const char *type = g_file_info_get_content_type (info);
    goffset size = g_file_info_get_size (info);
    gboolean regular = g_file_info_get_file_type (info) == G_FILE_TYPE_REGULAR;
    g_autofree char *description = type ? g_content_type_get_description (type) : NULL;
    g_autofree char *formatted = regular ? g_format_size (size) : NULL;
    preview->details = g_strjoin (" · ", description ? description : "", formatted, NULL);
    preview->thumbnail = regular && type && g_file_is_native (file) &&
                         (g_str_has_prefix (type, "video/") || g_str_equal (type, "application/pdf"));
    g_set_object (&preview->icon, g_file_info_get_icon (info));

    preview->pdf = preview->thumbnail && g_str_equal (type, "application/pdf");
    if (regular && type && g_file_is_native (file))
    {
        g_autofree char *name = g_file_get_basename (file);
        const char *ext = strrchr (name, '.');
        preview->html_file = g_str_equal (type, "text/html") || g_str_equal (type, "application/xhtml+xml") ||
                             (ext && (!g_ascii_strcasecmp (ext, ".html") || !g_ascii_strcasecmp (ext, ".htm")));
        gboolean office = ext && (g_ascii_strcasecmp (ext, ".docx") == 0 ||
                                  g_ascii_strcasecmp (ext, ".odt") == 0);
        if (preview->pdf || (office && size <= 96 * 1024 * 1024))
        {
            preview->pages = phayndr_pages_new (file, info, preview->pdf, cancel);
            preview->texture = phayndr_pages_first (preview->pages);
            if (preview->texture || g_cancellable_is_cancelled (cancel))
            {
                g_task_return_boolean (task, TRUE);
                return;
            }
            g_clear_pointer (&preview->pages, phayndr_pages_unref);
        }
        if (!preview->html_file)
            preview->office_html = phayndr_office_html (file, type, cancel);
        if (preview->html_file || preview->office_html)
        {
            g_task_return_boolean (task, TRUE);
            return;
        }
        preview->text = phayndr_document_markup (file, type, cancel);
    }
    if (preview->text)
        preview->markup = TRUE;
    else if (preview->pdf)
    {
        preview->texture = render_pdf (file, cancel);
    }
    else if (regular && type && g_file_is_native (file) && size <= 96 * 1024 * 1024 &&
        g_str_has_prefix (type, "image/"))
    {
        g_autoptr (GlyLoader) loader = gly_loader_new (file);
        g_autoptr (GlyImage) image = gly_loader_load (loader, NULL);
        if (image && !g_cancellable_is_cancelled (cancel) &&
            (guint64) gly_image_get_width (image) * gly_image_get_height (image) <= 64000000)
        {
            g_autoptr (GlyFrameRequest) request = gly_frame_request_new ();
            gly_frame_request_set_scale (request, 1600, 1600);
            g_autoptr (GlyFrame) frame = gly_image_get_specific_frame (image, request, NULL);
            if (frame)
                preview->texture = gly_gtk_frame_get_texture (frame);
        }
    }
    else if (regular && type && g_file_is_native (file) && g_content_type_is_a (type, "text/plain"))
    {
        g_autoptr (GFileInputStream) stream = g_file_read (file, cancel, NULL);
        g_autofree char *buffer = g_malloc (65536);
        gsize count;
        if (stream && g_input_stream_read_all (G_INPUT_STREAM (stream), buffer, 65536, &count, cancel, NULL))
            preview->text = g_utf8_make_valid (buffer, count);
    }
    g_task_return_boolean (task, TRUE);
}

static void
size_pdf (GtkAdjustment *width, GtkPicture *picture)
{
    GdkPaintable *page = gtk_picture_get_paintable (picture);
    double ratio = gdk_paintable_get_intrinsic_aspect_ratio (page);
    double available = gtk_adjustment_get_page_size (width);
    if (ratio > 0 && available > 0)
        gtk_widget_set_size_request (GTK_WIDGET (picture), -1, MIN (available / ratio, 16000));
}

static void
toggle_pdf_fit (GtkToggleButton *button, GtkScrolledWindow *scroll)
{
    gboolean full = gtk_toggle_button_get_active (button);
    GtkWidget *viewport = gtk_scrolled_window_get_child (scroll);
    GtkWidget *picture = gtk_viewport_get_child (GTK_VIEWPORT (viewport));
    gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER, full ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request (picture, -1, -1);
    if (!full)
        size_pdf (gtk_scrolled_window_get_hadjustment (scroll), GTK_PICTURE (picture));
    gtk_button_set_label (GTK_BUTTON (button), full ? _("Fit Width") : _("Fit Page"));
}

/* GtkViewport updates its adjustments during allocation. Change the child
 * request afterwards so GTK schedules a fresh layout for the taller page. */
static gboolean
resize_pdf (gpointer data)
{
    GtkScrolledWindow *scroll = data;
    GtkPolicyType policy;
    gtk_scrolled_window_get_policy (scroll, NULL, &policy);
    GtkWidget *viewport = gtk_scrolled_window_get_child (scroll);
    if (viewport && policy == GTK_POLICY_AUTOMATIC)
        size_pdf (gtk_scrolled_window_get_hadjustment (scroll),
                  GTK_PICTURE (gtk_viewport_get_child (GTK_VIEWPORT (viewport))));
    return G_SOURCE_REMOVE;
}

static void
page_changed (GtkPicture *picture, GParamSpec *spec, GtkScrolledWindow *scroll)
{
    resize_pdf (scroll);
}

static void
pdf_width_changed (GtkAdjustment *width, GParamSpec *spec, GtkScrolledWindow *scroll)
{
    g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, resize_pdf, g_object_ref (scroll), g_object_unref);
}

/* A preview is a read-only document. Only the initial load is allowed. */
static gboolean
preview_policy (WebKitWebView *view, WebKitPolicyDecision *decision,
                WebKitPolicyDecisionType type, gpointer data)
{
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE)
        return FALSE;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION &&
        !g_object_get_data (G_OBJECT (view), "preview-loaded"))
    {
        g_object_set_data (G_OBJECT (view), "preview-loaded", GINT_TO_POINTER (1));
        return FALSE;
    }
    webkit_policy_decision_ignore (decision);
    return TRUE;
}

static GtkWidget *
document_view (GFile *file, Preview *preview)
{
    g_autoptr (WebKitSettings) settings = webkit_settings_new ();
    webkit_settings_set_enable_javascript (settings, FALSE);
    webkit_settings_set_enable_javascript_markup (settings, FALSE);
    webkit_settings_set_enable_html5_local_storage (settings, FALSE);
    webkit_settings_set_enable_media (settings, FALSE);
    g_autoptr (WebKitNetworkSession) session = webkit_network_session_new_ephemeral ();
    const char *policy = preview->html_file
        ? "default-src 'none'; img-src data: file:; style-src 'unsafe-inline' file:; font-src data: file:; form-action 'none'; base-uri 'none'"
        : "default-src 'none'; img-src data:; style-src 'unsafe-inline'; form-action 'none'; base-uri 'none'";
    WebKitWebView *view = g_object_new (WEBKIT_TYPE_WEB_VIEW,
                                       "settings", settings,
                                       "network-session", session,
                                       "default-content-security-policy", policy, NULL);
    g_signal_connect (view, "decide-policy", G_CALLBACK (preview_policy), NULL);
    if (preview->html_file)
    {
        g_autofree char *uri = g_file_get_uri (file);
        webkit_web_view_load_uri (view, uri);
    }
    else
        webkit_web_view_load_html (view, preview->office_html, NULL);
    return GTK_WIDGET (view);
}

static void
preview_ready (GObject *source, GAsyncResult *result, gpointer data)
{
    Preview *preview = g_task_get_task_data (G_TASK (result));
    g_autoptr (GtkBox) box = g_weak_ref_get (&preview->target);
    if (!box || !g_task_propagate_boolean (G_TASK (result), NULL))
        return;

    GtkWidget *content;
    if (preview->html_file || preview->office_html)
        content = document_view (G_FILE (source), preview);
    else if (preview->texture)
    {
        content = gtk_picture_new_for_paintable (GDK_PAINTABLE (preview->texture));
        gtk_picture_set_content_fit (GTK_PICTURE (content), GTK_CONTENT_FIT_CONTAIN);
        if ((preview->pdf || preview->pages) && gtk_widget_get_ancestor (GTK_WIDGET (box), ADW_TYPE_DIALOG))
        {
            GtkWidget *scroll = gtk_scrolled_window_new ();
            GtkScrolledWindow *window = GTK_SCROLLED_WINDOW (scroll);
            gtk_scrolled_window_set_policy (window, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
            gtk_scrolled_window_set_child (window, content);
            g_signal_connect_object (gtk_scrolled_window_get_hadjustment (window), "notify::page-size",
                                     G_CALLBACK (pdf_width_changed), scroll, 0);
            g_signal_connect_object (content, "notify::paintable", G_CALLBACK (page_changed), scroll, 0);
            GtkWidget *button = gtk_toggle_button_new_with_label (_("Fit Page"));
            gtk_widget_set_halign (button, GTK_ALIGN_CENTER);
            g_signal_connect_object (button, "toggled", G_CALLBACK (toggle_pdf_fit), scroll, 0);
            if (preview->pages)
                button = phayndr_pages_controls (preview->pages, GTK_PICTURE (content), window, button);
            gtk_box_append (box, button);
            content = scroll;
        }
    }
    else if (preview->thumbnail)
    {
        NautilusImage *image = nautilus_image_new ();
        nautilus_image_set_size (image, 192);
        nautilus_image_set_source (image, G_FILE (source));
        content = GTK_WIDGET (image);
    }
    else if (preview->text)
    {
        content = gtk_scrolled_window_new ();
        GtkWidget *text = gtk_text_view_new ();
        gtk_text_view_set_editable (GTK_TEXT_VIEW (text), FALSE);
        gtk_text_view_set_monospace (GTK_TEXT_VIEW (text), !preview->markup);
        gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (text), GTK_WRAP_WORD_CHAR);
        GtkTextBuffer *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (text));
        if (preview->markup)
        {
            GtkTextIter start;
            gtk_text_view_set_left_margin (GTK_TEXT_VIEW (text), 24);
            gtk_text_view_set_right_margin (GTK_TEXT_VIEW (text), 24);
            gtk_text_view_set_top_margin (GTK_TEXT_VIEW (text), 16);
            gtk_text_view_set_pixels_below_lines (GTK_TEXT_VIEW (text), 8);
            gtk_text_buffer_get_start_iter (buffer, &start);
            gtk_text_buffer_insert_markup (buffer, &start, preview->text, -1);
        }
        else
            gtk_text_buffer_set_text (buffer, preview->text, -1);
        gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (content), text);
    }
    else
    {
        content = preview->icon ? gtk_image_new_from_gicon (preview->icon)
                                : gtk_image_new_from_icon_name ("text-x-generic");
        gtk_image_set_pixel_size (GTK_IMAGE (content), 96);
    }
    gtk_widget_set_vexpand (content, TRUE);
    gtk_box_prepend (box, content);
    GtkWidget *details = gtk_label_new (preview->details);
    gtk_label_set_ellipsize (GTK_LABEL (details), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class (details, "dim-label");
    gtk_box_append (box, details);
}

static void
cancel_preview (gpointer data)
{
    g_cancellable_cancel (data);
    g_object_unref (data);
}

static GtkWidget *
preview_new (GFile *file)
{
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top (box, 12);
    gtk_widget_set_margin_bottom (box, 12);
    gtk_widget_set_margin_start (box, 12);
    gtk_widget_set_margin_end (box, 12);
    gtk_widget_set_vexpand (box, TRUE);
    gtk_widget_set_hexpand (box, TRUE);
    g_autofree char *name = g_file_get_basename (file);
    g_autofree char *display = g_filename_display_name (name);
    GtkWidget *label = gtk_label_new (display);
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class (label, "heading");
    gtk_box_append (GTK_BOX (box), label);

    Preview *preview = g_new0 (Preview, 1);
    g_weak_ref_init (&preview->target, box);
    GCancellable *cancel = g_cancellable_new ();
    g_object_set_data_full (G_OBJECT (box), "cancel", cancel, cancel_preview);
    g_autoptr (GTask) task = g_task_new (file, cancel, preview_ready, NULL);
    g_task_set_task_data (task, preview, (GDestroyNotify) preview_free);
    g_task_run_in_thread (task, read_preview);
    return box;
}

static void
refresh_preview (GtkSelectionModel *model, guint position, guint count, AdwBin *bin)
{
    guint index = selected_position (model);
    if (index == GTK_INVALID_LIST_POSITION)
        index = 0;
    g_autoptr (GObject) item = g_list_model_get_item (G_LIST_MODEL (model), index);
    g_autoptr (GFile) file = item_location (item);
    adw_bin_set_child (bin, file ? preview_new (file) : NULL);
}

static void
items_changed (GListModel *model, guint pos, guint removed, guint added, AdwBin *bin)
{
    if (pos == 0)
        refresh_preview (GTK_SELECTION_MODEL (model), 0, 0, bin);
}

static gboolean
look_key (GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state,
          GtkSelectionModel *model)
{
    AdwDialog *dialog = ADW_DIALOG (gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (keys)));
    if (key == GDK_KEY_space || key == GDK_KEY_Escape)
        return adw_dialog_close (dialog);
    if (key != GDK_KEY_Left && key != GDK_KEY_Right)
        return FALSE;
    guint pos = selected_position (model);
    if (pos == GTK_INVALID_LIST_POSITION)
        pos = 0;
    if (key == GDK_KEY_Left && pos > 0)
        pos--;
    else if (key == GDK_KEY_Right && pos + 1 < g_list_model_get_n_items (G_LIST_MODEL (model)))
        pos++;
    if (pos < g_list_model_get_n_items (G_LIST_MODEL (model)))
        gtk_selection_model_select_item (model, pos, TRUE);
    return TRUE;
}

GtkSelectionModel *
phayndr_focused_column (GtkWidget *parent)
{
    GtkRoot *root = gtk_widget_get_root (parent);
    GtkWidget *focus = root ? gtk_root_get_focus (root) : NULL;
    GtkWidget *list = focus ? gtk_widget_get_ancestor (focus, GTK_TYPE_LIST_VIEW) : NULL;
    if (list && gtk_widget_is_ancestor (list, parent) && g_object_get_data (G_OBJECT (list), "miller"))
        return gtk_list_view_get_model (GTK_LIST_VIEW (list));
    return NULL;
}

GFile *
phayndr_column_selection (GtkSelectionModel *model)
{
    guint index = selected_position (model);
    if (index == GTK_INVALID_LIST_POSITION)
        return NULL;
    g_autoptr (GObject) item = g_list_model_get_item (G_LIST_MODEL (model), index);
    return item_location (item);
}

void
phayndr_quick_look (GtkWidget *parent, GtkSelectionModel *model)
{
    GtkSelectionModel *column = phayndr_focused_column (parent);
    if (column)
        model = column;

    AdwDialog *dialog = adw_dialog_new ();
    adw_dialog_set_title (dialog, _("Quick Look"));
    adw_dialog_set_content_width (dialog, 820);
    adw_dialog_set_content_height (dialog, 600);
    GtkWidget *toolbar = adw_toolbar_view_new ();
    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());
    GtkWidget *bin = adw_bin_new ();
    adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), bin);
    adw_dialog_set_child (dialog, toolbar);
    g_signal_connect_object (model, "selection-changed", G_CALLBACK (refresh_preview), bin, 0);
    refresh_preview (model, 0, 0, ADW_BIN (bin));
    GtkEventController *keys = gtk_event_controller_key_new ();
    gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
    g_object_set_data_full (G_OBJECT (dialog), "model", g_object_ref (model), g_object_unref);
    g_signal_connect (keys, "key-pressed", G_CALLBACK (look_key), model);
    gtk_widget_add_controller (GTK_WIDGET (dialog), keys);
    adw_dialog_present (dialog, parent);
}

static void
bind_entry (GtkSignalListItemFactory *factory, GtkListItem *row, NautilusListBase *base)
{
    GObject *item = gtk_list_item_get_item (row);
    g_autoptr (NautilusViewItem) entry = NULL;
    g_autoptr (GFileInfo) queried = NULL;
    GFileInfo *info;
    if (GTK_IS_TREE_LIST_ROW (item))
    {
        entry = gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (item));
        if (!entry)
            return;
        NautilusFile *file = nautilus_view_item_get_file (entry);
        const char *display_name = nautilus_file_get_display_name (file);
        gboolean folder = nautilus_file_is_directory (file);
        g_autoptr (GIcon) root_icon = g_themed_icon_new (folder ? "folder" : "text-x-generic");
        queried = g_file_info_new ();
        g_file_info_set_display_name (queried, display_name);
        g_file_info_set_file_type (queried, folder ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR);
        g_file_info_set_icon (queried, root_icon);
        info = queried;
    }
    else
        info = G_FILE_INFO (item);
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *name = gtk_label_new (g_file_info_get_display_name (info));
    gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign (GTK_LABEL (name), 0);
    gtk_widget_set_hexpand (name, TRUE);
    gtk_widget_set_margin_start (box, 6);
    gtk_widget_set_margin_end (box, 6);
    GIcon *icon = g_file_info_get_icon (info);
    if (icon)
    {
        GtkWidget *image = gtk_image_new_from_gicon (icon);
        gtk_widget_add_css_class (image, "phayndr-miller-icon");
        gtk_widget_set_valign (image, GTK_ALIGN_CENTER);
        g_object_bind_property (base, "icon-size", image, "pixel-size", G_BINDING_SYNC_CREATE);
        gtk_box_append (GTK_BOX (box), image);
    }
    gtk_box_append (GTK_BOX (box), name);
    if (g_file_info_get_file_type (info) == G_FILE_TYPE_DIRECTORY)
        gtk_box_append (GTK_BOX (box), gtk_image_new_from_icon_name ("go-next-symbolic"));
    g_object_set_data (G_OBJECT (box), "miller-row", row);
    gtk_list_item_set_child (row, box);
}

static void
open_entry (GtkListView *list, guint position, gpointer data)
{
    g_autoptr (GObject) info = g_list_model_get_item (G_LIST_MODEL (gtk_list_view_get_model (list)), position);
    g_autoptr (GFile) file = item_location (G_OBJECT (info));
    GtkWidget *view = gtk_widget_get_ancestor (GTK_WIDGET (list), NAUTILUS_TYPE_FILES_VIEW);
    if (file && view)
    {
        g_autoptr (NautilusFile) entry = nautilus_file_get (file);
        nautilus_files_view_activate_file (NAUTILUS_FILES_VIEW (view), entry, 0);
    }
}

static int
compare_entries (gconstpointer a, gconstpointer b, gpointer data)
{
    GFileInfo *left = (GFileInfo *) a;
    GFileInfo *right = (GFileInfo *) b;
    gboolean dir_a = g_file_info_get_file_type (left) == G_FILE_TYPE_DIRECTORY;
    gboolean dir_b = g_file_info_get_file_type (right) == G_FILE_TYPE_DIRECTORY;
    if (dir_a != dir_b)
        return dir_b - dir_a;
    return g_utf8_collate (g_file_info_get_display_name (left), g_file_info_get_display_name (right));
}

static gboolean
visible_entry (gpointer item, gpointer data)
{
    return !g_file_info_get_is_hidden (item) ||
           g_settings_get_boolean (gtk_filechooser_preferences, NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES);
}

static void update_columns (GtkSelectionModel *model, guint pos, guint count, GtkWidget *column);

static void
hidden_changed (GSettings *settings, const char *key, GtkFilter *filter)
{
    gtk_filter_changed (filter, GTK_FILTER_CHANGE_DIFFERENT);
}

static void
column_pressed (GtkGestureClick *gesture, int presses, double x, double y, GFile *directory)
{
    GtkWidget *list = gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (gesture));
    GtkWidget *view = gtk_widget_get_ancestor (list, NAUTILUS_TYPE_FILES_VIEW);
    GtkWidget *hit = gtk_widget_pick (list, x, y, GTK_PICK_DEFAULT);
    GtkSelectionModel *model = gtk_list_view_get_model (GTK_LIST_VIEW (list));
    graphene_point_t point;
    g_autoptr (GFile) target = NULL;
    g_autoptr (NautilusFileList) previous = NULL;

    if (!view || !gtk_widget_compute_point (list, view, &GRAPHENE_POINT_INIT (x, y), &point))
        return;

    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    while (hit && gtk_widget_get_parent (hit) != list)
        hit = gtk_widget_get_parent (hit);

    GtkWidget *box = hit ? gtk_widget_get_first_child (hit) : NULL;
    GtkListItem *row = box ? g_object_get_data (G_OBJECT (box), "miller-row") : NULL;
    if (row && gtk_list_item_get_item (row))
    {
        target = item_location (gtk_list_item_get_item (row));
        gtk_widget_grab_focus (hit);
        if (!gtk_selection_model_is_selected (model, gtk_list_item_get_position (row)))
        {
            previous = phayndr_column_selected_files (model);
            gtk_selection_model_select_item (model, gtk_list_item_get_position (row), TRUE);
        }
    }
    else
    {
        gtk_selection_model_unselect_all (model);
    }
    if (!directory)
        directory = nautilus_files_view_get_location (NAUTILUS_FILES_VIEW (view));
    if (!target && !directory)
        return;
    nautilus_files_view_popup_column (NAUTILUS_FILES_VIEW (view), target ? target : directory,
                                      target == NULL, &point, model, previous);
}

static void
column_blank_pressed (GtkGestureClick *gesture, int presses, double x, double y, gpointer data)
{
    GtkWidget *list = gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (gesture));
    GtkWidget *hit = gtk_widget_pick (list, x, y, GTK_PICK_DEFAULT);
    while (hit && hit != list)
    {
        if (g_object_get_data (G_OBJECT (hit), "miller-row"))
            return;
        hit = gtk_widget_get_parent (hit);
    }
    gtk_selection_model_unselect_all (gtk_list_view_get_model (GTK_LIST_VIEW (list)));
    gtk_widget_grab_focus (list);
    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
}

static void
column_enable_blank_selection (GtkWidget *list)
{
    GtkGesture *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
    g_signal_connect (click, "pressed", G_CALLBACK (column_blank_pressed), NULL);
    gtk_widget_add_controller (list, GTK_EVENT_CONTROLLER (click));
}

GList *
phayndr_column_selected_files (GtkSelectionModel *model)
{
    g_autoptr (GtkBitset) selected = gtk_selection_model_get_selection (model);
    GtkBitsetIter iter;
    guint pos;
    GList *files = NULL;
    for (gtk_bitset_iter_init_last (&iter, selected, &pos);
         gtk_bitset_iter_is_valid (&iter);
         gtk_bitset_iter_previous (&iter, &pos))
    {
        g_autoptr (GObject) item = g_list_model_get_item (G_LIST_MODEL (model), pos);
        g_autoptr (GFile) file = item_location (item);
        if (file)
            files = g_list_prepend (files, nautilus_file_get (file));
    }
    return files;
}

static GtkWidget *
directory_column (GFile *file, NautilusListBase *base)
{
    GtkDirectoryList *dir = gtk_directory_list_new ("standard::name,standard::display-name,standard::type,standard::icon,standard::is-hidden", file);
    GtkCustomFilter *filter = gtk_custom_filter_new (visible_entry, NULL, NULL);
    g_signal_connect_object (gtk_filechooser_preferences, "changed::" NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES,
                             G_CALLBACK (hidden_changed), filter, 0);
    GtkFilterListModel *filtered = gtk_filter_list_model_new (G_LIST_MODEL (dir), GTK_FILTER (filter));
    GtkCustomSorter *sorter = gtk_custom_sorter_new (compare_entries, NULL, NULL);
    GtkSortListModel *sorted = gtk_sort_list_model_new (G_LIST_MODEL (filtered), GTK_SORTER (sorter));
    GtkMultiSelection *selection = gtk_multi_selection_new (G_LIST_MODEL (sorted));
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();
    g_signal_connect_object (factory, "bind", G_CALLBACK (bind_entry), base, 0);
    GtkWidget *list = gtk_list_view_new (GTK_SELECTION_MODEL (selection), factory);
    gtk_widget_add_css_class (list, "phayndr-miller-list");
    column_enable_blank_selection (list);
    GtkGesture *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
    g_signal_connect_object (click, "pressed", G_CALLBACK (column_pressed), file, 0);
    gtk_widget_add_controller (list, GTK_EVENT_CONTROLLER (click));
    g_object_set_data (G_OBJECT (list), "miller", GINT_TO_POINTER (1));
    g_signal_connect (list, "activate", G_CALLBACK (open_entry), NULL);
    GtkWidget *column = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (column), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (column), list);
    g_signal_connect_object (selection, "selection-changed", G_CALLBACK (update_columns), column, 0);
    g_object_set_data_full (G_OBJECT (column), "miller-uri", g_file_get_uri (file), g_free);
    g_object_set_data_full (G_OBJECT (column), "miller-directory", g_object_ref (dir), g_object_unref);
    g_object_set_data_full (G_OBJECT (column), "miller-fit-model", g_object_ref (selection), g_object_unref);
    return column;
}

static void
miller_save_width (GtkWidget *column, int width)
{
    const char *key = g_object_get_data (G_OBJECT (column), "miller-width-key");
    if (!key)
        return;
    g_autoptr (GVariant) widths = g_settings_get_value (nautilus_preferences, "miller-column-widths");
    GVariantBuilder builder;
    GVariantIter iter;
    const char *old_key;
    gint32 old_width;
    g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{si}"));
    g_variant_iter_init (&iter, widths);
    while (g_variant_iter_next (&iter, "{&si}", &old_key, &old_width))
    {
        if (g_strcmp0 (old_key, key) != 0)
            g_variant_builder_add (&builder, "{si}", old_key, old_width);
    }
    g_variant_builder_add (&builder, "{si}", key, width);
    g_settings_set_value (nautilus_preferences, "miller-column-widths", g_variant_builder_end (&builder));
}

static void
miller_resize_end (GtkGestureDrag *drag, double dx, double dy, GtkWidget *column)
{
    int width;
    gtk_widget_get_size_request (column, &width, NULL);
    miller_save_width (column, width);
}

typedef struct {
    gint64 start;
    double from;
    double target;
} MillerReveal;

static gboolean
miller_reveal_tick (GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    MillerReveal *animation = data;
    GtkWidget *box = gtk_widget_get_parent (widget);
    GtkWidget *handle = gtk_widget_get_next_sibling (widget);
    GtkWidget *scroll = box ? gtk_widget_get_ancestor (box, GTK_TYPE_SCROLLED_WINDOW) : NULL;
    if (!scroll || !handle || gtk_widget_get_next_sibling (handle))
        goto done;
    GtkAdjustment *adjustment = gtk_scrolled_window_get_hadjustment (GTK_SCROLLED_WINDOW (scroll));
    double target = MAX (gtk_adjustment_get_lower (adjustment),
                         gtk_adjustment_get_upper (adjustment) - gtk_adjustment_get_page_size (adjustment));
    gint64 now = gdk_frame_clock_get_frame_time (clock);
    if (!animation->start || animation->target != target)
    {
        animation->start = now;
        animation->from = gtk_adjustment_get_value (adjustment);
        animation->target = target;
    }
    gboolean enabled = TRUE;
    g_object_get (gtk_widget_get_settings (widget), "gtk-enable-animations", &enabled, NULL);
    double t = enabled ? CLAMP ((now - animation->start) / 140000.0, 0.0, 1.0) : 1.0;
    double remaining = 1.0 - t;
    gtk_adjustment_set_value (adjustment, animation->from +
                              (target - animation->from) * (1.0 - remaining * remaining * remaining));
    if (t < 1.0)
        return G_SOURCE_CONTINUE;
done:
    g_object_set_data (G_OBJECT (widget), "miller-reveal-active", NULL);
    return G_SOURCE_REMOVE;
}

static void
miller_request_reveal (GtkWidget *column)
{
    if (!g_object_get_data (G_OBJECT (column), "miller-reveal-active"))
    {
        g_object_set_data (G_OBJECT (column), "miller-reveal-active", GINT_TO_POINTER (1));
        gtk_widget_add_tick_callback (column, miller_reveal_tick,
                                      g_new0 (MillerReveal, 1), g_free);
    }
}

static GHashTable *
miller_width_cache (GtkWidget *box)
{
    GHashTable *cache = g_object_get_data (G_OBJECT (box), "miller-width-cache");
    if (!cache)
    {
        cache = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
        g_object_set_data_full (G_OBJECT (box), "miller-width-cache", cache,
                                (GDestroyNotify) g_hash_table_unref);
    }
    return cache;
}

/* Measure in bounded main-loop batches: Pango and GTK stay on the UI thread. */
typedef struct {
    guint position;
    int width;
    gboolean dirty;
    PangoLayout *layout;
} MillerFitState;

static void
miller_fit_state_free (gpointer data)
{
    MillerFitState *state = data;
    g_clear_object (&state->layout);
    g_free (state);
}

static void
miller_schedule_fit (GtkWidget *column);

static void
miller_fit_column (GtkWidget *column)
{
    GListModel *model = g_object_get_data (G_OBJECT (column), "miller-fit-model");
    if (!model)
        return;
    MillerFitState *state = g_object_get_data (G_OBJECT (column), "miller-fit-state");
    if (!state)
    {
        state = g_new0 (MillerFitState, 1);
        state->dirty = TRUE;
        g_object_set_data_full (G_OBJECT (column), "miller-fit-state", state, miller_fit_state_free);
    }
    if (state->dirty)
    {
        state->position = 0;
        state->width = 160;
        g_clear_object (&state->layout);
        state->layout = gtk_widget_create_pango_layout (column, NULL);
        state->dirty = FALSE;
    }
    guint count = g_list_model_get_n_items (model);
    gint64 deadline = g_get_monotonic_time () + 3000;
    while (state->position < count && state->width < 1600)
    {
        g_autoptr (GObject) item = g_list_model_get_item (model, state->position++);
        const char *name = NULL;
        g_autoptr (NautilusViewItem) entry = NULL;
        if (GTK_IS_TREE_LIST_ROW (item))
        {
            entry = gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (item));
            if (entry)
                name = nautilus_file_get_display_name (nautilus_view_item_get_file (entry));
        }
        else if (G_IS_FILE_INFO (item))
            name = g_file_info_get_display_name (G_FILE_INFO (item));
        if (name)
        {
            int text_width;
            pango_layout_set_text (state->layout, name, -1);
            pango_layout_get_pixel_size (state->layout, &text_width, NULL);
            state->width = MAX (state->width, text_width + 96);
        }
        if (g_get_monotonic_time () >= deadline)
            break;
    }
    GtkDirectoryList *loading_directory = g_object_get_data (G_OBJECT (column), "miller-directory");
    gboolean complete = state->position >= count || state->width >= 1600;
    gboolean settled = complete && (!loading_directory || !gtk_directory_list_is_loading (loading_directory));
    int width = CLAMP (state->width, 160, 1600);
    GtkWidget *box = gtk_widget_get_parent (column);
    GtkWidget *scroll = box ? gtk_widget_get_ancestor (box, GTK_TYPE_SCROLLED_WINDOW) : NULL;
    if (scroll && gtk_widget_get_width (scroll) > 167)
        width = MIN (width, gtk_widget_get_width (scroll) - 7);
    int current_width;
    gtk_widget_get_size_request (column, &current_width, NULL);
    if ((settled || width > current_width) && current_width != width)
    {
        gtk_widget_set_size_request (column, width, -1);
        miller_request_reveal (column);
    }
    GtkDirectoryList *directory = g_object_get_data (G_OBJECT (column), "miller-directory");
    const char *uri = g_object_get_data (G_OBJECT (column), "miller-uri");
    if (complete && box && uri && directory && !gtk_directory_list_is_loading (directory))
    {
        GHashTable *cache = miller_width_cache (box);
        if (g_hash_table_size (cache) >= 512)
            g_hash_table_remove_all (cache);
        g_hash_table_replace (cache, g_strdup (uri), GINT_TO_POINTER (CLAMP (state->width, 160, 1600)));
    }
    if (!complete)
        miller_schedule_fit (column);
}

static void
miller_fit (GtkGestureClick *click, int presses, double x, double y, GtkWidget *column)
{
    if (presses != 2)
        return;
    gtk_gesture_set_state (GTK_GESTURE (click), GTK_EVENT_SEQUENCE_CLAIMED);
    MillerFitState *state = g_object_get_data (G_OBJECT (column), "miller-fit-state");
    if (state)
        state->dirty = TRUE;
    miller_fit_column (column);
}

static gboolean
miller_fit_idle (gpointer data)
{
    GtkWidget *column = data;
    g_object_set_data (G_OBJECT (column), "miller-fit-pending", NULL);
    if (gtk_widget_get_parent (column))
        miller_fit_column (column);
    return G_SOURCE_REMOVE;
}

static void
miller_schedule_fit (GtkWidget *column)
{
    if (g_object_get_data (G_OBJECT (column), "miller-fit-pending"))
        return;
    g_object_set_data (G_OBJECT (column), "miller-fit-pending", GINT_TO_POINTER (1));
    g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, miller_fit_idle, g_object_ref (column), g_object_unref);
}

static void
miller_loading_changed (GtkDirectoryList *directory, GParamSpec *spec, GtkWidget *column)
{
    if (!gtk_directory_list_is_loading (directory))
        miller_fit_column (column);
}

static void
miller_model_changed (GListModel *model, guint position, guint removed, guint added, GtkWidget *column)
{
    MillerFitState *state = g_object_get_data (G_OBJECT (column), "miller-fit-state");
    if (state && (removed || position < state->position))
        state->dirty = TRUE;
    miller_schedule_fit (column);
}

/* Keep the handle outside the column so it never intercepts file selection. */
static void
miller_resize_begin (GtkGestureDrag *drag, double x, double y, GtkWidget *column)
{
    double surface_x = 0, surface_y = 0;
    GdkEvent *event = gtk_event_controller_get_current_event (GTK_EVENT_CONTROLLER (drag));
    if (event)
        gdk_event_get_position (event, &surface_x, &surface_y);
    g_object_set_data (G_OBJECT (drag), "initial-x", GINT_TO_POINTER ((int) surface_x));
    g_object_set_data (G_OBJECT (drag), "initial-width",
                       GINT_TO_POINTER (gtk_widget_get_width (column)));

}

static void
miller_resize_update (GtkGestureDrag *drag, double dx, double dy, GtkWidget *column)
{
    double x = 0, y = 0;
    GdkEvent *event = gtk_event_controller_get_current_event (GTK_EVENT_CONTROLLER (drag));
    if (!event || !gdk_event_get_position (event, &x, &y))
        return;
    int initial = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (drag), "initial-width"));
    int start = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (drag), "initial-x"));
    int direction = gtk_widget_get_direction (column) == GTK_TEXT_DIR_RTL ? -1 : 1;
    gtk_widget_set_size_request (column, CLAMP (initial + direction * ((int) x - start), 160, 1600), -1);
}

static void
miller_append_column (GtkWidget *box, GtkWidget *column, int width)
{
    GtkWidget *handle = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *line = gtk_separator_new (GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_size_request (handle, 7, -1);
    gtk_widget_set_halign (line, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand (line, FALSE);
    gtk_widget_set_hexpand (handle, FALSE);
    gtk_widget_set_halign (handle, GTK_ALIGN_FILL);
    gtk_widget_set_valign (line, GTK_ALIGN_FILL);
    gtk_widget_set_size_request (line, 1, -1);
    gtk_box_append (GTK_BOX (handle), line);
    gtk_widget_set_cursor_from_name (handle, "col-resize");
    GtkGesture *drag = gtk_gesture_drag_new ();
    g_signal_connect_object (drag, "drag-begin", G_CALLBACK (miller_resize_begin), column, 0);
    g_signal_connect_object (drag, "drag-update", G_CALLBACK (miller_resize_update), column, 0);
    g_signal_connect_object (drag, "drag-end", G_CALLBACK (miller_resize_end), column, 0);
    gtk_widget_add_controller (handle, GTK_EVENT_CONTROLLER (drag));
    GtkGesture *click = gtk_gesture_click_new ();
    g_signal_connect_object (click, "pressed", G_CALLBACK (miller_fit), column, 0);
    gtk_widget_add_controller (handle, GTK_EVENT_CONTROLLER (click));
    /* Let the click controller recognize double clicks independently. */
    gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
    guint depth = 0;
    for (GtkWidget *child = gtk_widget_get_first_child (box); child; child = gtk_widget_get_next_sibling (child))
        depth++;
    char *key = g_strdup_printf ("%u-%s", depth / 2, width == 290 ? "preview" : "folder");
    g_object_set_data_full (G_OBJECT (column), "miller-width-key", key, g_free);
    g_autoptr (GVariant) widths = g_settings_get_value (nautilus_preferences, "miller-column-widths");
    int saved;
    if (!g_object_get_data (G_OBJECT (column), "miller-fit-model") &&
        g_variant_lookup (widths, key, "i", &saved))
        width = CLAMP (saved, 160, 1600);
    const char *uri = g_object_get_data (G_OBJECT (column), "miller-uri");
    if (uri)
    {
        int cached = GPOINTER_TO_INT (g_hash_table_lookup (miller_width_cache (box), uri));
        if (cached)
            width = cached;
    }
    gtk_widget_set_size_request (column, width, -1);
    gtk_widget_set_hexpand (column, FALSE);
    gtk_widget_set_halign (column, GTK_ALIGN_FILL);
    gtk_box_append (GTK_BOX (box), column);
    gtk_box_append (GTK_BOX (box), handle);
    miller_request_reveal (column);
    GListModel *fit_model = g_object_get_data (G_OBJECT (column), "miller-fit-model");
    if (fit_model)
    {
        g_signal_connect_object (fit_model, "items-changed", G_CALLBACK (miller_model_changed), column, 0);
        GtkDirectoryList *directory = g_object_get_data (G_OBJECT (column), "miller-directory");
        if (directory)
            g_signal_connect_object (directory, "notify::loading", G_CALLBACK (miller_loading_changed), column, 0);
        miller_fit_column (column);
    }
}

static void
update_columns (GtkSelectionModel *model, guint pos, guint count, GtkWidget *column)
{
    GtkWidget *box = gtk_widget_get_parent (column);
    if (!GTK_IS_BOX (box))
        return;
    GtkWidget *next;
    GtkWidget *handle = gtk_widget_get_next_sibling (column);
    if (!handle)
        return;
    while ((next = gtk_widget_get_next_sibling (handle)))
        gtk_box_remove (GTK_BOX (box), next);

    g_autoptr (GtkBitset) selected = gtk_selection_model_get_selection (model);
    if (gtk_bitset_get_size (selected) != 1)
        return;
    guint index = gtk_bitset_get_minimum (selected);
    g_autoptr (GObject) item = g_list_model_get_item (G_LIST_MODEL (model), index);
    g_autoptr (GFile) file = item_location (item);
    if (!file)
        return;
    gboolean folder;
    if (GTK_IS_TREE_LIST_ROW (item))
    {
        g_autoptr (NautilusViewItem) entry = gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (item));
        folder = nautilus_file_is_directory (nautilus_view_item_get_file (entry));
    }
    else
        folder = g_file_info_get_file_type (G_FILE_INFO (item)) == G_FILE_TYPE_DIRECTORY;

    NautilusListBase *base = g_object_get_data (G_OBJECT (box), "miller-base");
    next = folder ? directory_column (file, base) : preview_new (file);
    miller_append_column (box, next, folder ? 250 : 290);
}

static gboolean
column_key (GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkWidget *box)
{
    if ((key != GDK_KEY_Left && key != GDK_KEY_Right) ||
        (state & gtk_accelerator_get_default_mod_mask ()))
        return FALSE;
    GtkWidget *column = gtk_widget_get_focus_child (box);
    if (!column)
        return FALSE;
    GtkWidget *divider = key == GDK_KEY_Left ? gtk_widget_get_prev_sibling (column)
                                            : gtk_widget_get_next_sibling (column);
    if (!divider)
        return FALSE;
    GtkWidget *target = key == GDK_KEY_Left ? gtk_widget_get_prev_sibling (divider)
                                           : gtk_widget_get_next_sibling (divider);
    if (GTK_IS_SCROLLED_WINDOW (target))
    {
        GtkWidget *list = gtk_scrolled_window_get_child (GTK_SCROLLED_WINDOW (target));
        if (!GTK_IS_LIST_VIEW (list))
            return FALSE;
        GtkSelectionModel *model = gtk_list_view_get_model (GTK_LIST_VIEW (list));
        if (selected_position (model) == GTK_INVALID_LIST_POSITION && g_list_model_get_n_items (G_LIST_MODEL (model)))
            gtk_selection_model_select_item (model, 0, TRUE);
        return gtk_widget_grab_focus (list);
    }
    return NAUTILUS_IS_LIST_BASE (target) && gtk_widget_grab_focus (target);
}

static void
reveal_last (GtkAdjustment *adjustment, GParamSpec *spec, gpointer data)
{
    GtkWidget *box = data;
    GtkWidget *handle = gtk_widget_get_last_child (box);
    GtkWidget *column = handle ? gtk_widget_get_prev_sibling (handle) : NULL;
    if (column)
        miller_request_reveal (column);
}

GtkWidget *
phayndr_browser_new (NautilusListBase *base, GtkSelectionModel *model, gboolean gallery)
{
    GtkWidget *root = GTK_WIDGET (base);
    if (gallery)
    {
        GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW (nautilus_list_base_get_scrolled_window (base));
        GtkWidget *grid = gtk_scrolled_window_get_child (scroll);
        gtk_orientable_set_orientation (GTK_ORIENTABLE (grid), GTK_ORIENTATION_HORIZONTAL);
        gtk_grid_view_set_min_columns (GTK_GRID_VIEW (grid), 1);
        gtk_grid_view_set_max_columns (GTK_GRID_VIEW (grid), 1);
        gtk_scrolled_window_set_policy (scroll, GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
        GtkWidget *bin = adw_bin_new ();
        gtk_widget_add_css_class (box, "phayndr-gallery");
        gtk_widget_add_css_class (root, "phayndr-filmstrip");
        gtk_widget_set_vexpand (bin, TRUE);
        gtk_widget_set_vexpand (root, FALSE);
        gtk_widget_set_size_request (root, -1, 150);
        gtk_box_append (GTK_BOX (box), bin);
        gtk_box_append (GTK_BOX (box), gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append (GTK_BOX (box), root);
        g_signal_connect_object (model, "selection-changed", G_CALLBACK (refresh_preview), bin, 0);
        g_signal_connect_object (model, "items-changed", G_CALLBACK (items_changed), bin, 0);
        refresh_preview (model, 0, 0, ADW_BIN (bin));
        return box;
    }

    g_object_set_data (G_OBJECT (root), "miller", GINT_TO_POINTER (1));
    GtkWidget *scroll = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign (box, GTK_ALIGN_START);
    gtk_widget_set_hexpand (box, FALSE);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), box);
    GtkEventController *keys = gtk_event_controller_key_new ();
    gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
    g_signal_connect (keys, "key-pressed", G_CALLBACK (column_key), box);
    gtk_widget_add_controller (box, keys);
    GtkWidget *wrapper = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_visible (root, FALSE);
    gtk_box_append (GTK_BOX (wrapper), root);
    gtk_widget_set_vexpand (scroll, TRUE);
    gtk_box_append (GTK_BOX (wrapper), scroll);
    g_object_set_data (G_OBJECT (box), "miller-base", base);
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();
    g_signal_connect_object (factory, "bind", G_CALLBACK (bind_entry), base, 0);
    GtkWidget *list = gtk_list_view_new (g_object_ref (model), factory);
    gtk_widget_add_css_class (list, "phayndr-miller-list");
    column_enable_blank_selection (list);
    g_object_set_data (G_OBJECT (list), "miller", GINT_TO_POINTER (1));
    g_signal_connect (list, "activate", G_CALLBACK (open_entry), NULL);
    GtkGesture *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
    g_signal_connect (click, "pressed", G_CALLBACK (column_pressed), NULL);
    gtk_widget_add_controller (list, GTK_EVENT_CONTROLLER (click));
    GtkWidget *first = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (first), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (first), list);
    g_object_set_data_full (G_OBJECT (first), "miller-fit-model", g_object_ref (model), g_object_unref);
    miller_append_column (box, first, 260);
    GtkAdjustment *adjustment = gtk_scrolled_window_get_hadjustment (GTK_SCROLLED_WINDOW (scroll));
    g_signal_connect_object (adjustment, "notify::upper", G_CALLBACK (reveal_last), box, 0);
    g_signal_connect_object (adjustment, "notify::page-size", G_CALLBACK (reveal_last), box, 0);
    g_signal_connect_object (model, "selection-changed", G_CALLBACK (update_columns), first, 0);
    update_columns (model, 0, 0, first);
    return wrapper;
}

void
phayndr_column_change_context_selection (GtkSelectionModel *model, NautilusFile *target,
                                         GList *previous, gboolean add)
{
    g_autoptr (GFile) target_location = nautilus_file_get_location (target);
    g_autoptr (GtkBitset) selected = gtk_bitset_new_empty ();
    for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (model)); i++)
    {
        g_autoptr (GObject) item = g_list_model_get_item (G_LIST_MODEL (model), i);
        g_autoptr (GFile) location = item_location (item);
        if (!location)
            continue;
        if (g_file_equal (location, target_location))
        {
            if (!add)
            {
                gtk_selection_model_unselect_item (model, i);
                return;
            }
            gtk_bitset_add (selected, i);
        }
        else if (add)
        {
            g_autoptr (NautilusFile) file = nautilus_file_get (location);
            if (g_list_find (previous, file))
                gtk_bitset_add (selected, i);
        }
    }
    if (add)
        gtk_selection_model_set_selection (model, selected, selected);
}
