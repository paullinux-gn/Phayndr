/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Private page worker. Keep Poppler parsing and rendering out of GTK.
 * Input: local document on descriptor 3, zero-based little-endian page
 * numbers on stdin. Output: width, height, count (LE32), then Cairo ARGB32. */
#include <poppler.h>
#include <stdio.h>
#include <math.h>

int
main (void)
{
    PopplerDocument *doc = poppler_document_new_from_fd (3, NULL, NULL);
    if (!doc)
        return 1;
    int count = poppler_document_get_n_pages (doc);
    guint32 request;
    while (fread (&request, sizeof request, 1, stdin) == 1)
    {
        guint32 index = GUINT32_FROM_LE (request);
        if (count < 1 || index >= (guint32) count)
            return 1;
        PopplerPage *page = poppler_document_get_page (doc, index);
        if (!page)
            return 1;
        double w, h;
        poppler_page_get_size (page, &w, &h);
        if (!(w > 0 && h > 0 && isfinite (w) && isfinite (h)))
            return 1;
        double scale = MIN (3.0, 2400.0 / MAX (w, h));
        guint32 width = MAX (1, (int) (w * scale + 0.5));
        guint32 height = MAX (1, (int) (h * scale + 0.5));
        cairo_surface_t *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width, height);
        cairo_t *cr = cairo_create (surface);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_paint (cr);
        cairo_scale (cr, scale, scale);
        poppler_page_render (page, cr);
        if (cairo_status (cr) != CAIRO_STATUS_SUCCESS)
            return 1;
        cairo_destroy (cr);
        g_object_unref (page);
        cairo_surface_flush (surface);
        guint32 header[] = { GUINT32_TO_LE (width), GUINT32_TO_LE (height), GUINT32_TO_LE (count) };
        if (fwrite (header, sizeof header, 1, stdout) != 1 ||
            fwrite (cairo_image_surface_get_data (surface), width * height * 4, 1, stdout) != 1 ||
            fflush (stdout) != 0)
            return 1;
        cairo_surface_destroy (surface);
    }
    g_object_unref (doc);
    return 0;
}
