#include <glib.h>

#include <nautilus-file.h>
#include <nautilus-file-utilities.h>
#include <nautilus-metadata.h>
#include <nautilus-view-info.h>

static const char *TEST_FILE = "file:///etc/passwd";
static const char *KEY_BOOL = NAUTILUS_METADATA_KEY_ICON_VIEW_SORT_REVERSED;
static const char *KEY_STR = NAUTILUS_METADATA_KEY_ICON_VIEW_SORT_BY;

static void
test_file_metadata_bool_set_true (void)
{
    g_autoptr (NautilusFile) file = nautilus_file_get_by_uri (TEST_FILE);
    nautilus_file_set_boolean_metadata (file, KEY_BOOL, TRUE);
    g_assert_true (nautilus_file_get_boolean_metadata (file, KEY_BOOL, FALSE));
}

static void
test_file_metadata_bool_set_false (void)
{
    g_autoptr (NautilusFile) file = nautilus_file_get_by_uri (TEST_FILE);
    nautilus_file_set_boolean_metadata (file, KEY_BOOL, FALSE);
    g_assert_false (nautilus_file_get_boolean_metadata (file, KEY_BOOL, TRUE));
}

static void
test_file_metadata_str_set (void)
{
    g_autoptr (NautilusFile) file = nautilus_file_get_by_uri (TEST_FILE);

    nautilus_file_set_metadata (file, KEY_STR, NAUTILUS_METADATA_STRING, "value");

    g_assert_cmpstr (nautilus_file_get_metadata (file, KEY_STR), ==, "value");
}

static void
test_folder_view_modes (void)
{
    g_autoptr (NautilusFile) pictures = nautilus_file_get_by_uri ("file:///tmp/phayndr-test-pictures");
    g_autoptr (NautilusFile) documents = nautilus_file_get_by_uri ("file:///tmp/phayndr-test-documents");

    /* Existing metadata must work before a folder is changed in this session. */
    nautilus_file_set_metadata (pictures, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE,
                                NAUTILUS_METADATA_STRING, "grid");
    g_assert_cmpstr (phayndr_folder_get_view_mode (pictures), ==, "grid");

    phayndr_folder_set_view_mode (documents, "tree");
    /* Legacy flat-list metadata resolves to the unified expandable List View. */
    nautilus_file_set_metadata (pictures, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE,
                                NAUTILUS_METADATA_STRING, "list");
    g_assert_cmpstr (phayndr_folder_get_view_mode (pictures), ==, "tree");
    phayndr_folder_set_view_mode (pictures, "list");
    g_assert_cmpstr (phayndr_folder_get_view_mode (pictures), ==, "tree");
    g_assert_cmpstr (nautilus_file_get_metadata (pictures, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE),
                     ==, "tree");
    g_assert_cmpstr (phayndr_folder_get_view_mode (documents), ==, "tree");

    phayndr_folder_set_view_mode (pictures, "grid");
    g_assert_cmpstr (nautilus_file_get_metadata (pictures, NAUTILUS_METADATA_KEY_PHAYNDR_VIEW_MODE),
                     ==, "grid");
    g_assert_cmpstr (phayndr_folder_get_view_mode (documents), ==, "tree");

    phayndr_folder_set_view_mode (pictures, "gallery");
    phayndr_folder_set_view_mode (documents, "columns");
    g_assert_cmpuint (phayndr_view_id_for_mode (phayndr_folder_get_view_mode (pictures)), ==, NAUTILUS_VIEW_GALLERY_ID);
    g_assert_cmpuint (phayndr_view_id_for_mode (phayndr_folder_get_view_mode (documents)), ==, NAUTILUS_VIEW_COLUMNS_ID);
    g_assert_cmpuint (phayndr_view_id_for_mode (NULL), ==, NAUTILUS_VIEW_INVALID_ID);
    g_assert_cmpuint (phayndr_view_id_for_mode ("tree"), ==, NAUTILUS_VIEW_LIST_ID);
}

static void
test_folder_zoom_levels (void)
{
    g_autoptr (NautilusFile) pictures = nautilus_file_get_by_uri ("file:///tmp/phayndr-zoom-pictures");
    g_autoptr (NautilusFile) documents = nautilus_file_get_by_uri ("file:///tmp/phayndr-zoom-documents");
    const char *grid_key = NAUTILUS_METADATA_KEY_PHAYNDR_GRID_ZOOM;
    const char *list_key = NAUTILUS_METADATA_KEY_PHAYNDR_LIST_ZOOM;
    const char *column_key = NAUTILUS_METADATA_KEY_PHAYNDR_COLUMN_ZOOM;

    nautilus_file_set_metadata (pictures, grid_key, NAUTILUS_METADATA_STRING, "0");
    g_assert_cmpint (phayndr_folder_get_zoom_level (pictures, grid_key, 0, 4, 2), ==, 0);

    phayndr_folder_set_zoom_level (pictures, grid_key, 4);
    phayndr_folder_set_zoom_level (pictures, list_key, 0);
    phayndr_folder_set_zoom_level (pictures, column_key, -1);
    g_assert_cmpint (phayndr_folder_get_zoom_level (pictures, column_key, -1, 2, 1), ==, -1);
    g_assert_cmpint (phayndr_folder_get_zoom_level (pictures, grid_key, 0, 4, 2), ==, 4);
    g_assert_cmpint (phayndr_folder_get_zoom_level (pictures, list_key, 0, 2, 1), ==, 0);
    g_assert_cmpint (phayndr_folder_get_zoom_level (documents, grid_key, 0, 4, 2), ==, 2);

    nautilus_file_set_metadata (documents, grid_key, NAUTILUS_METADATA_STRING, "100");
    nautilus_file_set_metadata (documents, list_key, NAUTILUS_METADATA_STRING, "invalid");
    g_assert_cmpint (phayndr_folder_get_zoom_level (documents, grid_key, 0, 4, 2), ==, 2);
    g_assert_cmpint (phayndr_folder_get_zoom_level (documents, list_key, 0, 2, 1), ==, 1);
}

int
main (int   argc,
      char *argv[])
{
    g_test_init (&argc, &argv, NULL);
    g_test_set_nonfatal_assertions ();
    nautilus_ensure_extension_points ();

    g_test_add_func ("/file-metadata-set-bool/true",
                     test_file_metadata_bool_set_true);
    g_test_add_func ("/file-metadata-set-bool/false",
                     test_file_metadata_bool_set_false);
    g_test_add_func ("/file-metadata-str-set/default",
                     test_file_metadata_str_set);

    g_test_add_func ("/folder-view-metadata/independent-folders", test_folder_view_modes);

    g_test_add_func ("/folder-view-metadata/zoom-levels", test_folder_zoom_levels);

    return g_test_run ();
}
