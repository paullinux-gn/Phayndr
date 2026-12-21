/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <phayndr-pages.h>
#include <cairo-pdf.h>
#include <glib/gstdio.h>

static void
write_pdf (const char *path, double width)
{
    cairo_surface_t *surface = cairo_pdf_surface_create (path, width, 144);
    cairo_t *cr = cairo_create (surface);
    cairo_set_source_rgb (cr, 1, 0, 0);
    cairo_paint (cr);
    cairo_show_page (cr);
    cairo_set_source_rgb (cr, 0, 0, 1);
    cairo_paint (cr);
    cairo_show_page (cr);
    cairo_destroy (cr);
    cairo_surface_finish (surface);
    g_assert_cmpint (cairo_surface_status (surface), ==, CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy (surface);
}

static GdkTexture *
first (GFile *file, GCancellable *cancel)
{
    g_autoptr (GFileInfo) info = g_file_query_info (file, "etag::value,standard::size", 0, NULL, NULL);
    g_assert_nonnull (info);
    PhayndrPages *pages = phayndr_pages_new (file, info, TRUE, cancel);
    GdkTexture *texture = phayndr_pages_first (pages);
    phayndr_pages_unref (pages);
    return texture;
}

static void
test_cached_page (void)
{
    g_autofree char *dir = g_dir_make_tmp ("phayndr-pages-XXXXXX", NULL);
    g_autofree char *path = g_build_filename (dir, "preview.pdf", NULL);
    g_autoptr (GFile) file = g_file_new_for_path (path);
    g_autoptr (GCancellable) cancel = g_cancellable_new ();
    write_pdf (path, 72);
    g_autoptr (GdkTexture) original = first (file, cancel);
    g_assert_nonnull (original);
    g_assert_cmpint (gdk_texture_get_width (original), ==, 216);
    g_autoptr (GdkTexture) cached = first (file, cancel);
    g_assert_true (cached == original);
    write_pdf (path, 108);
    g_autoptr (GdkTexture) changed = first (file, cancel);
    g_assert_nonnull (changed);
    g_assert_cmpint (gdk_texture_get_width (changed), ==, 324);
    g_cancellable_cancel (cancel);
    g_assert_null (first (file, cancel));
    g_remove (path);
    g_rmdir (dir);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);
    g_test_add_func ("/pages/cache-and-cancellation", test_cached_page);
    return g_test_run ();
}
